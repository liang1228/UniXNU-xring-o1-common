/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host TDD suite for XringLowBatGuardCore.h (XNU Pre-UVLO Low-Battery Guard).
 * Tests QEMU bypass, runtime knob disable/restore, sensor sanity rejection
 * (zero false shutdowns on corrupt/0/<2000mV reads), tethered 5V PC-USB drain,
 * 10s warning dim stage, 15s critical PSCI_SYSTEM_OFF stage, recovery hysteresis,
 * and freestanding diag formatter.
 */
#include "XringLowBatGuardCore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_tests_run = 0;
static int g_tests_failed = 0;

#define CHECK(cond, msg)                                                           \
    do {                                                                           \
        g_tests_run++;                                                             \
        if (!(cond)) {                                                             \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));      \
            g_tests_failed++;                                                      \
        }                                                                          \
    } while (0)

static void test_qemu_and_knob_gates(void)
{
    xring_lowbat_fsm_t fsm;
    xring_lowbat_sample_t s;
    xring_lowbat_action_t act;

    /* 1. QEMU bypass: NEVER dims or shuts down even at 2600 mV / 0% */
    xring_lowbat_fsm_init(&fsm);
    memset(&s, 0, sizeof(s));
    s.dt_ms = 20000U;
    s.qemu_mode = true;
    s.guard_enabled = true;
    s.batt_ready = true;
    s.fg_mask = 0x3U;
    s.vbat_mv = 2600U;
    s.soc_pct = 0U;
    s.ibat_ma = -1200;
    s.charging = false;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_QEMU_SKIP, "QEMU bypass stage");
    CHECK(!act.apply_dim && !act.trigger_shutdown, "QEMU zero dim/shutdown");

    /* 2. Live warning dim -> runtime knob disable restores backlight & clears timers */
    xring_lowbat_fsm_init(&fsm);
    s.qemu_mode = false;
    s.vbat_mv = 3320U;
    s.soc_pct = 4U;
    s.dt_ms = 10000U;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_WARNING && act.apply_dim, "warning dim entered at 10s");

    s.guard_enabled = false;
    s.dt_ms = 1000U;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_DISABLED && act.restore_backlight && !act.trigger_shutdown,
          "knob=0 disables guard and restores backlight");
    CHECK(fsm.warn_ms == 0U && fsm.crit_ms == 0U, "knob=0 resets timers");
}

static void test_sensor_sanity_never_false_shutdown(void)
{
    xring_lowbat_fsm_t fsm;
    xring_lowbat_sample_t s;
    xring_lowbat_action_t act;

    xring_lowbat_fsm_init(&fsm);
    memset(&s, 0, sizeof(s));
    s.dt_ms = 30000U;
    s.guard_enabled = true;
    s.batt_ready = true;
    s.fg_mask = 0x3U;
    s.ibat_ma = -500;
    s.charging = false;

    /* vbat == 0 */
    s.vbat_mv = 0U;
    s.soc_pct = 0U;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_SENSOR_INVALID && !act.trigger_shutdown && !act.apply_dim, "vbat=0 rejected");

    /* vbat == 1999 (< 2000 mV corrupt floor) */
    s.vbat_mv = 1999U;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_SENSOR_INVALID && !act.trigger_shutdown, "vbat=1999 rejected");

    /* vbat == 5201 (> 5200 mV corrupt ceiling) */
    s.vbat_mv = 5201U;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_SENSOR_INVALID && !act.trigger_shutdown, "vbat=5201 rejected");

    /* fg_mask == 0 */
    s.vbat_mv = 3000U;
    s.fg_mask = 0U;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_SENSOR_INVALID && !act.trigger_shutdown, "fg_mask=0 rejected");

    /* batt_ready == false */
    s.fg_mask = 0x1U;
    s.batt_ready = false;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_SENSOR_INVALID && !act.trigger_shutdown, "!batt_ready rejected");

    /* soc > 100 */
    s.batt_ready = true;
    s.soc_pct = 101U;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_SENSOR_INVALID && !act.trigger_shutdown, "soc>100 rejected");
    CHECK(fsm.invalid_samples == 6U && fsm.crit_ms == 0U && fsm.warn_ms == 0U, "all 6 corrupt samples ignored");
}

static void test_warning_critical_and_tethered_drain(void)
{
    xring_lowbat_fsm_t fsm;
    xring_lowbat_sample_t s;
    xring_lowbat_action_t act;

    /* Tethered on 5V PC USB (ext_conn=true) while heavy screen drains battery (ibat=-950 mA, charging=false) */
    xring_lowbat_fsm_init(&fsm);
    memset(&s, 0, sizeof(s));
    s.dt_ms = 1000U;
    s.guard_enabled = true;
    s.batt_ready = true;
    s.fg_mask = 0x3U;
    s.ext_conn = true;
    s.charging = false;
    s.ibat_ma = -950;
    s.vbat_mv = 3350U;
    s.soc_pct = 4U;

    /* 9 seconds sustained: not warning yet */
    for (int i = 0; i < 9; ++i) {
        xring_lowbat_fsm_step(&fsm, &s, &act);
        CHECK(act.stage == XLBG_STAGE_OK && !act.apply_dim && !act.trigger_shutdown, "9s < 10s warning debounce");
    }
    /* 10th second: warning triggers + dim backlight */
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_WARNING && act.apply_dim && !act.trigger_shutdown, "10s warning triggers dim");
    CHECK(act.dim_max_reg == XLBG_WARN_BACKLIGHT_MAX_REG, "dim target reg 307 (~15%)");

    /* Voltage continues falling to 3200 mV (still well above 2523 mV hard UVLO) */
    s.vbat_mv = 3200U;
    s.soc_pct = 2U;
    for (int i = 0; i < 14; ++i) {
        xring_lowbat_fsm_step(&fsm, &s, &act);
        CHECK(!act.trigger_shutdown, "14s < 15s critical debounce");
    }
    /* 15th second: graceful PSCI_SYSTEM_OFF BEFORE 2523 mV UVLO! */
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_CRITICAL_SHUTDOWN && act.trigger_shutdown, "15s <=3200mV triggers graceful PSCI_SYSTEM_OFF");

    /* Also test (soc <= 1% && vbat <= 3300 mV) critical path vs (soc == 1% && vbat == 3350 mV) */
    xring_lowbat_fsm_init(&fsm);
    s.dt_ms = 15000U;
    s.vbat_mv = 3350U;
    s.soc_pct = 1U;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_WARNING && !act.trigger_shutdown, "soc=1% with 3350mV warns but does not shutdown");

    s.vbat_mv = 3300U;
    s.soc_pct = 1U;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_CRITICAL_SHUTDOWN && act.trigger_shutdown, "soc<=1% && vbat<=3300mV sustained 15s triggers shutdown");
}

static void test_recovery_and_diag_format(void)
{
    xring_lowbat_fsm_t fsm;
    xring_lowbat_sample_t s;
    xring_lowbat_action_t act;

    /* Trigger warning dim, then plug into fast charger -> immediate recovery & backlight restore */
    xring_lowbat_fsm_init(&fsm);
    memset(&s, 0, sizeof(s));
    s.dt_ms = 10000U;
    s.guard_enabled = true;
    s.batt_ready = true;
    s.fg_mask = 0x3U;
    s.vbat_mv = 3340U;
    s.soc_pct = 3U;
    s.ibat_ma = -600;
    s.charging = false;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_WARNING && act.apply_dim, "entered warning");

    s.dt_ms = 1000U;
    s.charging = true;
    s.ibat_ma = 1800;
    xring_lowbat_fsm_step(&fsm, &s, &act);
    CHECK(act.stage == XLBG_STAGE_OK && act.restore_backlight, "charging restores backlight & clears warning");
    CHECK(fsm.warn_ms == 0U && fsm.crit_ms == 0U && !fsm.dimmed, "timers and dim state cleared");

    /* Diag formatter */
    xring_lowbat_diag_snapshot_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.guard_enabled = 1U;
    snap.qemu = 0U;
    snap.selftest_ok = 1U;
    snap.stage = (uint32_t)XLBG_STAGE_WARNING;
    snap.vbat_mv = 3310U;
    snap.soc_pct = 3U;
    snap.ibat_ma = -720;
    snap.warn_ms = 12000U;
    snap.crit_ms = 4000U;
    snap.dimmed = 1U;
    snap.invalid_samples = 2U;

    char buf[256];
    size_t n = xring_lowbat_format_diag_line(buf, sizeof(buf), &snap);
    CHECK(n > 20U && n < sizeof(buf), "diag formatted non-empty");
    CHECK(strstr(buf, "[XRING_LOWBAT]") != NULL, "diag prefix");
    CHECK(strstr(buf, "vbat=3310") != NULL, "diag vbat");
    CHECK(strstr(buf, "ibat=-720") != NULL, "diag negative ibat");
    CHECK(strstr(buf, "dimmed=1") != NULL, "diag dimmed");

    /* Truncation safety */
    char small[16];
    size_t n2 = xring_lowbat_format_diag_line(small, sizeof(small), &snap);
    CHECK(n2 == 15U && small[15] == '\0', "diag truncation safe");

    /* Built-in selftest */
    uint32_t passed = 0U;
    int rc = xring_lowbat_core_selftest(&passed);
    CHECK(rc == 0 && passed == XLBG_SELFTEST_COUNT, "xring_lowbat_core_selftest 10/10 PASS");
    CHECK(XLBG_PSCI_SYSTEM_OFF_FID == 0x84000008ULL, "PSCI_SYSTEM_OFF FID exact");
    CHECK(xring_lowbat_ktz_reg_is_forbidden(0x08U) && !xring_lowbat_ktz_reg_is_forbidden(0x04U), "KTZ 0x08 forbidden");
}

int main(void)
{
    test_qemu_and_knob_gates();
    test_sensor_sanity_never_false_shutdown();
    test_warning_critical_and_tethered_drain();
    test_recovery_and_diag_format();

    if (g_tests_failed != 0) {
        fprintf(stderr, "FAIL: test_xring_lowbat_core (%d/%d failed)\n", g_tests_failed, g_tests_run);
        return 1;
    }
    printf("PASS: test_xring_lowbat_core (%d/%d checks, selftest=%u/%u)\n",
           g_tests_run, g_tests_run, XLBG_SELFTEST_COUNT, XLBG_SELFTEST_COUNT);
    return 0;
}
