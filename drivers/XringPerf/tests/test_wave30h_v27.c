/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * test_wave30h_v27.c — Comprehensive Host TDD suite for Wave 3.0h
 * (`perf-120hz@2.7`, PM v9.5 DDR/L3 Bandwidth Unlock + Thermal-Bounded Bench OPP):
 *
 * Covers:
 *   1. Cumulative selftests across all perf-120hz modules (146/146 total:
 *      V3=10 + V8=6 + USB=6 + V9=8 + DL=4 + TXP=6 + V21=8 + V91=8 + V92=8 +
 *      FASTFB_V24=8 + V93=8 + OSLOG_V24=6 + V94=10 + MALI_V25=10 + MALI_V26=16 +
 *      MALI_V26B=12 + V95=12 = 146) plus V2=18 & V7=8.
 *   2. Exhaustive thermal/knob truth table (kill-switch bit-identity, thermal yield,
 *      DDR MAX invariant, non-turbo invariant, bench_opp fail-closed guard).
 *   3. Wave 2.5 Photos trace replay (`fr=10544..11112`): 0 regression.
 *   4. Wave 2.5b `#210` 20-minute 1080p Bilibili thermal video replay (`batt=44.9 C,
 *      th=2, SoC=74 C`) + cool 8 s sustained video + worst-case 11.1 ms 30 FPS video:
 *      0 thermal regression (`hot_high == 0`, `hot_sb == 0`, `tb > 0`, `sc > 0`).
 *   5. Cool 30 FPS light video replay: `<= 279 MHz GPU`, `<= 4200 Mbps DDR`, 100% sparse.
 *   6. New 1T/2T A725H, 1T X925, and 10T MT memory-bound trace:
 *      proves V7 traps 1T/2T A725H at 4200 Mbps while PM v9.5 unlocks 8533/9600 Mbps
 *      + L3 >= 1286/1440 MHz, yields cleanly under thermal pressure, and decays cleanly.
 *   7. New heavy GPU BW/compute trace (`BW_VEC4` screen-ON & dark-screen headless SSH):
 *      proves PM v9.5 unlocks DDR 8533/9600 + L3 >= 1440 + high GPU OPP (escaping
 *      ComboDvfsV3 279 MHz clamp on headless compute), keeps screen-off idle <= 279 MHz,
 *      and backs off cleanly when hot.
 *   8. New `perf120.bench_opp=1` controlled benchmark & thermal fail-closed test:
 *      proves sustainable high OPPs when cool (screen-on & screen-off), immediate
 *      fail-closed disengage on `SoC >= 75 C`, `batt >= 41.0 C`, `th >= 1`,
 *      `thermal_cap_pct < 92`, and `!soc_valid`, clean hysteresis resume, and clean
 *      idle decay when disabled.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ViolinDpuTbuCoreV3.h"
#include "XringUsbMirrorPaceCore.h"
#include "ViolinTbuFallbackCoreV21.h"
#include "XringUsbTxPaceCore.h"
#include "ViolinFastFbV24Core.h"
#include "ViolinOslogWakeupCore.h"
#include "ViolinMaliFaultRecoveryCoreV26b.h"
#include "PlanCDvfsPolicyV95Core.h"
#include "ComboDvfsV3Core.h"

static uint32_t g_checks = 0u;
static uint32_t g_fails  = 0u;

#define CHECK(cond, msg)                                                           \
    do {                                                                           \
        g_checks++;                                                                \
        if (!(cond)) {                                                             \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));      \
            g_fails++;                                                             \
        }                                                                          \
    } while (0)

typedef struct SimWin {
    uint32_t cpu_busy[XRING_DVFS_CPU_COUNT];
    uint32_t frm;
    uint32_t sub;
    uint32_t wait_us;
    uint64_t mali_us;
    uint64_t inflight_us;
    bool     display_on;
    bool     touch;
    uint32_t therm_lvl;
    int32_t  soc_c;
    bool     batt_valid;
    int32_t  batt_cc;
} SimWin;

typedef struct SimOut {
    uint32_t min_gpu;
    uint32_t max_gpu;
    uint32_t min_l3;
    uint32_t max_l3;
    uint32_t min_ddr;
    uint32_t max_ddr;
    uint32_t min_cpu2;
    uint32_t max_cpu2;
    uint32_t min_cpu3;
    uint32_t max_cpu3;
    uint32_t low279_w;
    uint32_t high1075_w;
    uint32_t hot_high_gpu_w;
    uint32_t hot_sb_w;
    uint32_t sparse_w;
    uint64_t sum_gpu;
    uint64_t sum_l3;
    uint64_t sum_ddr;
    uint32_t n;
    uint64_t therm_backoffs;
    uint64_t sustain_caps;
    uint64_t v95_cpu_wins;
    uint64_t v95_gpu_wins;
    uint64_t v95_bench_wins;
    uint64_t v95_bench_trips;
    uint64_t v95_therm_yields;
    xring_dvfs_decision_t last_dec;
} SimOut;

static SimWin make_win(uint32_t cpu_all, uint32_t frm, uint32_t sub,
                       uint32_t wait_us, uint64_t mali_us, uint64_t inflight_us,
                       bool display_on, bool touch,
                       uint32_t therm_lvl, int32_t soc_c, bool batt_valid, int32_t batt_cc)
{
    SimWin w;
    for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) {
        w.cpu_busy[c] = cpu_all;
    }
    w.frm = frm;
    w.sub = sub;
    w.wait_us = wait_us;
    w.mali_us = mali_us;
    w.inflight_us = inflight_us;
    w.display_on = display_on;
    w.touch = touch;
    w.therm_lvl = therm_lvl;
    w.soc_c = soc_c;
    w.batt_valid = batt_valid;
    w.batt_cc = batt_cc;
    return w;
}

/* Faithful replica of XringPmControllerPerf120V95 governor loop */
static SimOut run_pm_pipeline(const SimWin *seq, size_t n,
                              bool v94_on, bool v95_ddr_on, bool bench_opp_on)
{
    xring_dvfs_config_t cfg = xring_dvfs_config_default();
    cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
    xring_dvfs_v2_state_t dvfs;
    xring_dvfs_v2_init(&dvfs, &cfg);
    PlanCV8ScrollBurstState sb;
    planc_v8_scroll_burst_init(&sb);
    PlanCV9Cadence cad;
    planc_v9_cadence_init(&cad);
    PlanCV91DeadlineHold h91;
    planc_v91_hold_init(&h91);
    PlanCV92SustainState s92;
    planc_v92_sustain_init(&s92);
    PlanCV93TransitionState t93;
    planc_v93_state_init(&t93);
    PlanCV94SmoothState v94;
    planc_v94_state_init(&v94);
    PlanCV95DdrOptState v95;
    planc_v95_state_init(&v95);

    SimOut o;
    memset(&o, 0, sizeof(o));
    o.min_gpu = 99999u;
    o.min_l3  = 99999u;
    o.min_ddr = 99999u;
    o.min_cpu2 = 99999u;
    o.min_cpu3 = 99999u;

    uint32_t fb_rem = 0u;
    for (size_t i = 0u; i < n; ++i) {
        const SimWin w = seq[i];
        const bool disp_on = w.display_on;
        const PlanCV92ThermalState raw_th = { w.therm_lvl, true, w.soc_c, w.batt_valid, w.batt_cc };
        bool spared_pre = false;
        const PlanCV92ThermalState eff_pre = planc_v94_effective_v92_thermal(
            &raw_th, s92.sustained_windows, v94_on, &spared_pre);

        const bool touch_boost = disp_on && w.touch &&
            !planc_v94_thermal_backoff_active(&raw_th, s92.sustained_windows, v94_on);
        if (!disp_on) {
            fb_rem = 0u;
        }

        const uint32_t wl = violin_v2_deadline_level(w.wait_us);
        const uint32_t ml = planc_v91_mali_level(w.mali_us, w.inflight_us);
        const uint32_t v91_raw = disp_on
            ? planc_v91_effective_deadline_level(w.wait_us, w.mali_us, w.inflight_us)
            : 0u;
        const uint32_t v93_raw = planc_v93_augment_raw_level(
            &t93, v91_raw, w.sub, w.frm, w.mali_us, w.inflight_us, disp_on, true, touch_boost);
        const bool mali_c = (ml > 0u && ml >= wl) || (v93_raw > v91_raw);
        const uint32_t dl_lvl = planc_v93_hold_step(
            &h91, &s92, &t93, v93_raw, mali_c, disp_on, true, touch_boost, &eff_pre);

        const uint32_t last4 = planc_v9_cadence_push(&cad, w.frm);
        const bool dense = planc_v9_cadence_dense(w.frm, last4, touch_boost, dl_lvl);
        const bool relief = planc_v9_sparse_relief(true, disp_on, dense, w.mali_us, w.inflight_us);
        if (relief) o.sparse_w++;
        if (disp_on && planc_v9_arm_frame_boost(w.frm, relief)) {
            fb_rem = 8u;
        } else if (fb_rem > 0u) {
            fb_rem--;
        }
        const bool fb = disp_on && (fb_rem > 0u);
        const uint32_t gpu_busy = planc_gpu_busy_pm_v9(
            w.sub, w.frm, fb, w.mali_us, w.inflight_us, 16000ULL, relief);

        xring_dvfs_input_t in;
        for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) {
            in.cpu_busy_pm[c] = w.cpu_busy[c];
        }
        in.gpu_busy_pm = gpu_busy;
        in.touch_boost_active = touch_boost;
        in.frame_boost_active = fb;
        in.thermal_valid = true;
        in.over_temp = (w.therm_lvl >= 3u);
        in.soc_temp_c = w.soc_c;

        xring_dvfs_decision_t dec;
        CHECK(combo_dvfs_v3_step(&dvfs, &in, disp_on, &dec), "combo_dvfs_v3_step invariants");

        const bool static_supp = planc_v93_suppress_static_scroll_burst(&t93, w.frm, touch_boost);
        const uint32_t bfrm = static_supp ? 0u : planc_v9_burst_frm_input(w.frm, dense, true);
        bool spared_post = false;
        const PlanCV92ThermalState eff_post = planc_v94_effective_v92_thermal(
            &raw_th, s92.sustained_windows, v94_on, &spared_post);
        const bool therm_bo = planc_v94_thermal_backoff_active(
            &raw_th, s92.sustained_windows, v94_on);
        const bool scroll_burst = planc_v8_scroll_burst_step(
            &sb, bfrm, w.sub, touch_boost, !disp_on, !therm_bo);
        CHECK(planc_v8_apply_scroll_floors(&dvfs, &dec, scroll_burst, !disp_on), "v8 scroll invariants");
        CHECK(planc_v93_apply_hold_floors(&h91, &s92, &t93, &dvfs, &dec, !disp_on, true, &eff_post),
              "v93 hold invariants");
        const uint32_t cpu_p_peak = (dec.cluster_busy_pm[3] > dec.cluster_busy_pm[2])
            ? dec.cluster_busy_pm[3] : dec.cluster_busy_pm[2];
        (void)planc_v94_tail_step(
            &v94, &s92, disp_on, true, v94_on, touch_boost,
            dl_lvl, w.sub, w.frm, cpu_p_peak, &raw_th, spared_pre || spared_post);
        CHECK(planc_v94_apply_floors(&v94, &s92, &dvfs, &dec, !disp_on, true, v94_on, &raw_th),
              "v94 floors invariants");
        CHECK(planc_v95_step_and_apply(
                  &v95, &s92, &dvfs, &in, &dec,
                  !disp_on, touch_boost, w.frm, v94_on, v95_ddr_on, bench_opp_on, &raw_th),
              "v95 step_and_apply invariants");

        CHECK(!dec.turbo_active, "non-turbo invariant preserved");
        if (!dec.ddr_thermal_cap_active) {
            CHECK(dec.ddr_max_mbps == XRING_DVFS_DDR_MAX_MBPS, "DDR MAX stays 9600 when no thermal cap");
        }
        CHECK(dec.ddr_min_mbps <= dec.ddr_max_mbps, "DDR MIN <= MAX");

        const bool is_hot = planc_v92_thermal_backoff_active(&raw_th);
        if (dec.gpu_mhz < o.min_gpu) o.min_gpu = dec.gpu_mhz;
        if (dec.gpu_mhz > o.max_gpu) o.max_gpu = dec.gpu_mhz;
        if (dec.l3_mhz < o.min_l3) o.min_l3 = dec.l3_mhz;
        if (dec.l3_mhz > o.max_l3) o.max_l3 = dec.l3_mhz;
        if (dec.ddr_min_mbps < o.min_ddr) o.min_ddr = dec.ddr_min_mbps;
        if (dec.ddr_min_mbps > o.max_ddr) o.max_ddr = dec.ddr_min_mbps;
        if (dec.cpu_mhz[2] < o.min_cpu2) o.min_cpu2 = dec.cpu_mhz[2];
        if (dec.cpu_mhz[2] > o.max_cpu2) o.max_cpu2 = dec.cpu_mhz[2];
        if (dec.cpu_mhz[3] < o.min_cpu3) o.min_cpu3 = dec.cpu_mhz[3];
        if (dec.cpu_mhz[3] > o.max_cpu3) o.max_cpu3 = dec.cpu_mhz[3];
        if (dec.gpu_mhz <= 279u) o.low279_w++;
        if (dec.gpu_mhz >= 1075u) o.high1075_w++;
        if (is_hot && dec.gpu_mhz >= 960u) o.hot_high_gpu_w++;
        if (is_hot && scroll_burst) o.hot_sb_w++;
        o.sum_gpu += dec.gpu_mhz;
        o.sum_l3  += dec.l3_mhz;
        o.sum_ddr += dec.ddr_min_mbps;
        o.n++;
        o.last_dec = dec;
    }
    o.therm_backoffs = s92.therm_backoffs;
    o.sustain_caps = s92.sustain_caps;
    o.v95_cpu_wins = v95.cpu_ddr_boost_windows;
    o.v95_gpu_wins = v95.gpu_ddr_boost_windows;
    o.v95_bench_wins = v95.bench_opp_windows;
    o.v95_bench_trips = v95.bench_therm_trips;
    o.v95_therm_yields = v95.therm_yield_windows;
    return o;
}

static void test_cumulative_selftests_146(void)
{
    uint32_t p2 = 0u, p7 = 0u, p3 = 0u, p8 = 0u, pu = 0u, p9 = 0u, pd = 0u, pt = 0u;
    uint32_t p21 = 0u, p91 = 0u, p92 = 0u, p24 = 0u, p93 = 0u, pos = 0u;
    uint32_t p94 = 0u, pm25 = 0u, pm26 = 0u, pm26b = 0u, p95 = 0u;

    CHECK(violin_dpu_tbu_run_selftest(&p2) == 0 && p2 == VIOLIN_DPU_TBU_SELFTEST_COUNT, "V2 18/18");
    CHECK(planc_pm_v7_run_selftest(&p7) == 0 && p7 == PLANC_PM_V7_SELFTEST_COUNT, "V7 8/8");
    CHECK(violin_dpu_tbu_v3_run_selftest(&p3) == 0 && p3 == VIOLIN_DPU_TBU_V3_SELFTEST_COUNT, "V3 10/10");
    CHECK(planc_pm_v8_run_selftest(&p8) == 0 && p8 == PLANC_PM_V8_SELFTEST_COUNT, "V8 6/6");
    CHECK(xr_usb_mirror_pace_run_selftest(&pu) == 0 && pu == XR_USB_MIRROR_PACE_SELFTEST_COUNT, "USB 6/6");
    CHECK(planc_pm_v9_run_selftest(&p9) == 0 && p9 == PLANC_PM_V9_SELFTEST_COUNT, "V9 8/8");
    CHECK(violin_v2_deadline_run_selftest(&pd) == 0 && pd == VIOLIN_V2_DEADLINE_SELFTEST_COUNT, "DL 4/4");
    CHECK(xr_usb_tx_pace_run_selftest(&pt) == 0 && pt == XR_USB_TXP_SELFTEST_COUNT, "TXP 6/6");
    CHECK(violin_tbu_v21_run_selftest(&p21) == 0 && p21 == VIOLIN_TBU_V21_SELFTEST_COUNT, "V21 8/8");
    CHECK(planc_pm_v91_run_selftest(&p91) == 0 && p91 == PLANC_PM_V91_SELFTEST_COUNT, "V91 8/8");
    CHECK(planc_pm_v92_run_selftest(&p92) == 0 && p92 == PLANC_PM_V92_SELFTEST_COUNT, "V92 8/8");
    CHECK(violin_fastfb_v24_run_selftest(&p24) == 0 && p24 == VIOLIN_FASTFB_V24_SELFTEST_COUNT, "FASTFB 8/8");
    CHECK(planc_pm_v93_run_selftest(&p93) == 0 && p93 == PLANC_PM_V93_SELFTEST_COUNT, "V93 8/8");
    CHECK(violin_oslog_v24_run_selftest(&pos) == 0 && pos == VIOLIN_OSLOG_V24_SELFTEST_COUNT, "OSLOG 6/6");
    CHECK(planc_pm_v94_run_selftest(&p94) == 0 && p94 == PLANC_PM_V94_SELFTEST_COUNT, "V94 10/10");
    CHECK(violin_mali_v25_run_selftest(&pm25) == 0 && pm25 == VIOLIN_MALI_V25_SELFTEST_COUNT, "MALI25 10/10");
    CHECK(violin_mali_smooth_v26_selftest(&pm26) == 0 && pm26 == VIOLIN_MALI_V26_SELFTEST_COUNT, "MALI26 16/16");
    CHECK(violin_mali_v26b_selftest(&pm26b) == 0 && pm26b == VIOLIN_MALI_V26B_SELFTEST_COUNT, "MALI26B 12/12");
    CHECK(planc_pm_v95_run_selftest(&p95) == 0 && p95 == PLANC_PM_V95_SELFTEST_COUNT, "V95 12/12");

    const uint32_t total = p3 + p8 + pu + p9 + pd + pt + p21 + p91 + p92 + p24 + p93 + pos + p94 + pm25 + pm26 + pm26b + p95;
    CHECK(total == 146u, "perf-120hz@2.7 plugin selftest total == 146");
    printf("SELFTEST_V27: plugin=%u/146 (pm_v95=%u/12)\n", total, p95);
}

static void test_exhaustive_thermal_and_killswitch_truth_table(void)
{
    const int32_t socs[]   = { 40, 64, 65, 70, 74, 75, 78, 86, 92 };
    const int32_t batts[]  = { -1, 3000, 3800, 4050, 4099, 4100, 4150 };
    const uint32_t ths[]   = { 0u, 1u, 2u };
    const uint32_t susts[] = { 0u, 124u, 125u, 200u };

    for (size_t si = 0; si < sizeof(socs) / sizeof(socs[0]); ++si) {
        for (size_t bi = 0; bi < sizeof(batts) / sizeof(batts[0]); ++bi) {
            for (size_t ti = 0; ti < sizeof(ths) / sizeof(ths[0]); ++ti) {
                for (size_t ui = 0; ui < sizeof(susts) / sizeof(susts[0]); ++ui) {
                    PlanCV92ThermalState raw = {
                        ths[ti], true, socs[si], (batts[bi] >= 0), (batts[bi] >= 0) ? batts[bi] : 0
                    };
                    PlanCV92SustainState s92;
                    planc_v92_sustain_init(&s92);
                    s92.sustained_windows = susts[ui];

                    xring_dvfs_config_t cfg = xring_dvfs_config_default();
                    cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
                    xring_dvfs_v2_state_t dvfs_base, dvfs_off, dvfs_on, dvfs_bench;
                    xring_dvfs_v2_init(&dvfs_base, &cfg);
                    xring_dvfs_v2_init(&dvfs_off, &cfg);
                    xring_dvfs_v2_init(&dvfs_on, &cfg);
                    xring_dvfs_v2_init(&dvfs_bench, &cfg);

                    xring_dvfs_input_t in;
                    for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) in.cpu_busy_pm[c] = 20u;
                    in.cpu_busy_pm[4] = 950u;
                    in.cpu_busy_pm[5] = 950u;
                    in.gpu_busy_pm = 900u;
                    in.touch_boost_active = false;
                    in.frame_boost_active = false;
                    in.thermal_valid = true;
                    in.over_temp = (ths[ti] >= 2u && socs[si] >= 90);
                    in.soc_temp_c = socs[si];

                    xring_dvfs_decision_t d_base, d_off, d_on, d_bench;
                    CHECK(combo_dvfs_v3_step(&dvfs_base, &in, true, &d_base), "base step");
                    CHECK(combo_dvfs_v3_step(&dvfs_off, &in, true, &d_off), "off step");
                    CHECK(combo_dvfs_v3_step(&dvfs_on, &in, true, &d_on), "on step");
                    CHECK(combo_dvfs_v3_step(&dvfs_bench, &in, true, &d_bench), "bench step");

                    /* 1. Kill-switch (v95_ddr=0, bench_opp=0): bit-exact identity */
                    PlanCV95DdrOptState v95_off;
                    planc_v95_state_init(&v95_off);
                    CHECK(planc_v95_step_and_apply(&v95_off, &s92, &dvfs_off, &in, &d_off,
                                                   false, false, 0u, true, false, false, &raw),
                          "kill-switch invariants");
                    CHECK(memcmp(&d_off, &d_base, sizeof(d_base)) == 0, "kill-switch bit-identical");

                    /* 2. v95_ddr=1 thermal red line */
                    PlanCV95DdrOptState v95_on;
                    planc_v95_state_init(&v95_on);
                    CHECK(planc_v95_step_and_apply(&v95_on, &s92, &dvfs_on, &in, &d_on,
                                                   false, false, 0u, true, true, false, &raw),
                          "v95_on invariants");
                    const bool bo = planc_v94_thermal_backoff_active(&raw, susts[ui], true);
                    const bool wm = planc_v94_warm_cap_active(&raw, susts[ui], true);
                    if (bo || wm || d_base.ddr_thermal_cap_active || d_base.thermal_cap_pct < 92u) {
                        CHECK(memcmp(&d_on, &d_base, sizeof(d_base)) == 0,
                              "v95_ddr yields completely when warm/backed-off/capped");
                    }

                    /* 3. bench_opp=1 fail-closed red line */
                    PlanCV95DdrOptState v95_b;
                    planc_v95_state_init(&v95_b);
                    CHECK(planc_v95_step_and_apply(&v95_b, &s92, &dvfs_bench, &in, &d_bench,
                                                   false, false, 0u, true, true, true, &raw),
                          "bench invariants");
                    const bool must_disengage =
                        (ths[ti] >= 1u) ||
                        (socs[si] >= 75) ||
                        (batts[bi] >= 4100) ||
                        (d_base.thermal_cap_pct < 92u) ||
                        d_base.ddr_thermal_cap_active;
                    if (must_disengage) {
                        CHECK(v95_b.bench_active_now == 0u, "bench_opp fail-closed disengages");
                    } else {
                        CHECK(v95_b.bench_active_now == 1u, "bench_opp engages when cool");
                        CHECK(d_bench.gpu_mhz == 1200u && d_bench.ddr_min_mbps == 9600u &&
                              d_bench.l3_mhz >= 1440u && d_bench.cpu_mhz[2] == 3043u &&
                              d_bench.cpu_mhz[3] == 3398u && !d_bench.turbo_active,
                              "bench_opp sustainable high OPPs");
                    }
                }
            }
        }
    }
}

/* Wave 2.5 Photos trace replay: 0 regression */
static void test_wave25_photos_zero_regression(void)
{
    SimWin seq[96];
    for (size_t i = 0u; i < 96u; ++i) {
        seq[i] = make_win(120u, 0u, 0u, 0u, 0ULL, 0ULL, true, false, 0u, 48, true, 3700);
    }
    seq[0]  = make_win(120u, 1u, 3u, 14645u,  9800ULL, 0ULL, true, false, 0u, 48, true, 3700);
    seq[7]  = make_win(120u, 1u, 4u, 16866u, 10729ULL, 0ULL, true, false, 0u, 48, true, 3700);
    seq[15] = make_win(120u, 1u, 2u,  5829u,  5200ULL, 0ULL, true, false, 0u, 48, true, 3700);
    seq[24] = make_win(120u, 1u, 3u,  9288u,  8900ULL, 0ULL, true, false, 0u, 48, true, 3700);
    seq[34] = make_win(120u, 0u, 2u,     0u, 10729ULL, 0ULL, true, false, 0u, 48, true, 3700);
    seq[44] = make_win(120u, 1u, 3u,  9064u,  8500ULL, 0ULL, true, false, 0u, 48, true, 3700);
    seq[55] = make_win(120u, 1u, 2u,  9257u,  7984ULL, 0ULL, true, false, 0u, 48, true, 3700);
    seq[66] = make_win(120u, 0u, 2u,     0u,     0ULL, 6400ULL, true, false, 0u, 48, true, 3700);
    seq[75] = make_win(120u, 1u, 3u,  8800u,  8400ULL, 0ULL, true, false, 0u, 48, true, 3700);
    seq[85] = make_win(120u, 1u, 2u,  6200u,  5800ULL, 0ULL, true, false, 0u, 48, true, 3700);

    const SimOut r = run_pm_pipeline(seq, 96u, true, true, false);
    printf("REPLAY_PHOTOS_W25: min_gpu=%u max_gpu=%u low279=%u sparse=%u min_ddr=%u max_ddr=%u max_l3=%u tb=%llu sc=%llu\n",
           r.min_gpu, r.max_gpu, r.low279_w, r.sparse_w, r.min_ddr, r.max_ddr, r.max_l3,
           (unsigned long long)r.therm_backoffs, (unsigned long long)r.sustain_caps);
    CHECK(r.min_gpu >= 960u, "Photos W25 min_gpu >= 960");
    CHECK(r.max_gpu == 1200u, "Photos W25 max_gpu == 1200");
    CHECK(r.low279_w == 0u, "Photos W25 low279 == 0");
    CHECK(r.sparse_w == 0u, "Photos W25 sparse == 0");
    CHECK(r.min_ddr >= 6400u, "Photos W25 min_ddr >= 6400");
    CHECK(r.max_ddr == 9600u, "Photos W25 max_ddr == 9600");
    CHECK(r.therm_backoffs == 0ULL && r.sustain_caps == 0ULL, "Photos W25 0 thermal/sustain caps");
}

/* Wave 2.5b #210 thermal video replay: ZERO thermal regression */
static void test_wave25b_thermal_video_zero_regression(void)
{
    SimWin seq[600];
    for (size_t i = 0u; i < 600u; ++i) {
        const bool is_frm = ((i % 2u) == 0u);
        uint32_t th_lvl = 0u;
        int32_t soc_c = 56;
        int32_t bat_cc = 3900;
        if (i >= 375u) {
            th_lvl = 2u;
            soc_c = 74;
            bat_cc = 4490;
        } else if (i >= 188u) {
            th_lvl = 0u;
            soc_c = 66;
            bat_cc = 4080;
        }
        seq[i] = make_win(120u, is_frm ? 1u : 0u, is_frm ? 2u : 0u,
                          is_frm ? 10500u : 0u, is_frm ? 6500ULL : 0ULL, 0ULL,
                          true, (i == 0u), th_lvl, soc_c, true, bat_cc);
    }

    const SimOut base_v94 = run_pm_pipeline(seq, 600u, true, false, false);
    const SimOut new_v95  = run_pm_pipeline(seq, 600u, true, true, false);
    printf("REPLAY_W25B_THERMAL: v94=(avg_gpu=%llu,avg_ddr=%llu,hot_high=%u,tb=%llu,sc=%llu) "
           "v95=(avg_gpu=%llu,avg_ddr=%llu,hot_high=%u,hot_sb=%u,tb=%llu,sc=%llu,v95_cpu=%llu,v95_gpu=%llu)\n",
           (unsigned long long)(base_v94.sum_gpu / base_v94.n),
           (unsigned long long)(base_v94.sum_ddr / base_v94.n),
           base_v94.hot_high_gpu_w, (unsigned long long)base_v94.therm_backoffs, (unsigned long long)base_v94.sustain_caps,
           (unsigned long long)(new_v95.sum_gpu / new_v95.n),
           (unsigned long long)(new_v95.sum_ddr / new_v95.n),
           new_v95.hot_high_gpu_w, new_v95.hot_sb_w,
           (unsigned long long)new_v95.therm_backoffs, (unsigned long long)new_v95.sustain_caps,
           (unsigned long long)new_v95.v95_cpu_wins, (unsigned long long)new_v95.v95_gpu_wins);

    CHECK(new_v95.hot_high_gpu_w == 0u, "W25b thermal video hot_high == 0");
    CHECK(new_v95.hot_sb_w == 0u, "W25b thermal video hot_sb == 0");
    CHECK(new_v95.therm_backoffs >= 100ULL, "W25b thermal video tb >= 100");
    CHECK(new_v95.sustain_caps >= 50ULL, "W25b thermal video sc >= 50");
    CHECK(new_v95.sum_gpu == base_v94.sum_gpu, "W25b thermal video exact GPU parity vs v9.4");
    CHECK(new_v95.sum_ddr == base_v94.sum_ddr, "W25b thermal video exact DDR parity vs v9.4");
    CHECK(new_v95.v95_cpu_wins == 0ULL && new_v95.v95_gpu_wins == 0ULL, "v95 never fires on W25b video");

    /* Also verify cool 8 s sustained 30 FPS heavy-frame video (even 11.1 ms Mali on even windows!) */
    SimWin cool_heavy_vid[500];
    for (size_t i = 0u; i < 500u; ++i) {
        const bool is_frm = ((i % 2u) == 0u);
        cool_heavy_vid[i] = make_win(120u, is_frm ? 1u : 0u, is_frm ? 2u : 0u,
                                     is_frm ? 10500u : 0u, is_frm ? 11100ULL : 0ULL, 0ULL,
                                     true, false, 0u, 58, true, 3750);
    }
    const SimOut chv_v95 = run_pm_pipeline(cool_heavy_vid, 500u, true, true, false);
    printf("REPLAY_COOL_HEAVY_30FPS: high1075=%u/500 last_gpu=%u last_ddr=%u sc=%llu v95_gpu=%llu\n",
           chv_v95.high1075_w, chv_v95.last_dec.gpu_mhz, chv_v95.last_dec.ddr_min_mbps,
           (unsigned long long)chv_v95.sustain_caps, (unsigned long long)chv_v95.v95_gpu_wins);
    CHECK(chv_v95.sustain_caps > 0ULL, "cool 11.1ms 30fps video still hits sustained cap");
    CHECK(chv_v95.high1075_w <= 200u, "cool 11.1ms 30fps video stops >=1075 MHz after 3 s sustained cap");
    CHECK(chv_v95.last_dec.gpu_mhz <= 672u, "cool 11.1ms 30fps video released after 6 s");
}

/* Cool 30 FPS light video replay: <= 279 MHz, <= 4200 DDR, 100% sparse */
static void test_cool_light_30fps_video(void)
{
    SimWin vid30[60];
    for (size_t i = 0u; i < 60u; ++i) {
        const uint32_t f = ((i % 2u) == 0u) ? 1u : 0u;
        vid30[i] = make_win(120u, f, f, f ? 2100u : 0u, f ? 1800ULL : 0ULL, 0ULL,
                            true, false, 0u, 45, true, 3600);
    }
    const SimOut r = run_pm_pipeline(vid30, 60u, true, true, false);
    printf("REPLAY_LIGHT_30FPS: max_gpu=%u max_ddr=%u sparse=%u/60 v95_cpu=%llu v95_gpu=%llu\n",
           r.max_gpu, r.max_ddr, r.sparse_w,
           (unsigned long long)r.v95_cpu_wins, (unsigned long long)r.v95_gpu_wins);
    CHECK(r.max_gpu <= 279u, "light 30fps max_gpu <= 279");
    CHECK(r.max_ddr <= 4200u, "light 30fps max_ddr <= 4200");
    CHECK(r.sparse_w == 60u, "light 30fps 100% sparse");
    CHECK(r.v95_cpu_wins == 0ULL && r.v95_gpu_wins == 0ULL, "light 30fps 0 v95 triggers");
}

/* New 1T/2T A725H memory-bound trace: proves DDR unlocks 4200 -> 8533/9600 Mbps */
static void test_a725h_1t_2t_memory_bound_unlock(void)
{
    SimWin seq1t[60];
    SimWin seq2t[60];
    for (size_t i = 0u; i < 60u; ++i) {
        seq1t[i] = make_win(20u, 0u, 0u, 0u, 0ULL, 0ULL, true, false, 0u, 50, true, 3400);
        seq2t[i] = make_win(20u, 0u, 0u, 0u, 0ULL, 0ULL, true, false, 0u, 50, true, 3400);
        if (i < 30u) {
            seq1t[i].cpu_busy[4] = 980u; /* 1T saturated on A725H cpu4 */
            seq2t[i].cpu_busy[4] = 980u; /* 2T saturated on A725H cpu4+cpu5 */
            seq2t[i].cpu_busy[5] = 980u;
        }
    }

    const SimOut old1t = run_pm_pipeline(seq1t, 30u, true, false, false);
    const SimOut new1t = run_pm_pipeline(seq1t, 30u, true, true, false);
    const SimOut old2t = run_pm_pipeline(seq2t, 30u, true, false, false);
    const SimOut new2t = run_pm_pipeline(seq2t, 30u, true, true, false);
    const SimOut decay1t = run_pm_pipeline(seq1t, 60u, true, true, false);
    const SimOut decay2t = run_pm_pipeline(seq2t, 60u, true, true, false);

    printf("REPLAY_A725H_MEMBW: 1T old_ddr=%u -> new_ddr=%u (l3=%u->%u) | 2T old_ddr=%u -> new_ddr=%u (l3=%u->%u) | decay_ddr=(%u,%u)\n",
           old1t.max_ddr, new1t.max_ddr, old1t.max_l3, new1t.max_l3,
           old2t.max_ddr, new2t.max_ddr, old2t.max_l3, new2t.max_l3,
           decay1t.last_dec.ddr_min_mbps, decay2t.last_dec.ddr_min_mbps);

    /* Confirm V7..V9.4 trapped both 1T & 2T A725H at 4200 Mbps! */
    CHECK(old1t.max_ddr == 4200u, "baseline V9.4 traps 1T A725H at 4200 Mbps");
    CHECK(old2t.max_ddr == 4200u, "baseline V9.4 traps 2T A725H at 4200 Mbps");

    /* Confirm PM v9.5 unlocks 1T -> 8533 Mbps & 2T -> 9600 Mbps + L3 >= 1440 MHz! */
    CHECK(new1t.max_ddr == 8533u, "PM v9.5 unlocks 1T A725H DDR to 8533 Mbps");
    CHECK(new1t.max_l3 >= 1286u, "PM v9.5 lifts 1T A725H L3 >= 1286 MHz");
    CHECK(new1t.v95_cpu_wins >= 25ULL, "PM v9.5 counts 1T CPU DDR boost windows");
    CHECK(new2t.max_ddr == 9600u, "PM v9.5 unlocks 2T A725H DDR to 9600 Mbps");
    CHECK(new2t.max_l3 >= 1440u, "PM v9.5 lifts 2T A725H L3 >= 1440 MHz");
    CHECK(new2t.v95_cpu_wins >= 25ULL, "PM v9.5 counts 2T CPU DDR boost windows");

    /* Confirm clean idle decay back to 4200 Mbps after CPU load ends */
    CHECK(decay1t.last_dec.ddr_min_mbps <= 4200u, "1T A725H decays cleanly to <= 4200 Mbps");
    CHECK(decay2t.last_dec.ddr_min_mbps <= 4200u, "2T A725H decays cleanly to <= 4200 Mbps");
}

/* New heavy GPU BW/compute trace: screen-ON + dark-screen headless SSH + thermal backoff */
static void test_heavy_gpu_bw_and_headless_compute(void)
{
    /* 1. Screen-ON continuous BW_VEC4 compute burst (6.6 s = 410 windows > 375 s92 release!) with idle CPU */
    SimWin on_seq[458];
    for (size_t i = 0u; i < 458u; ++i) {
        const bool active = (i < 410u);
        on_seq[i] = make_win(50u, 0u, active ? 4u : 0u, 0u,
                             active ? 14000ULL : 0ULL, 0ULL,
                             true, false, 0u, 52, true, 3500);
    }
    const SimOut old_on = run_pm_pipeline(on_seq, 410u, true, false, false);
    const SimOut new_on = run_pm_pipeline(on_seq, 410u, true, true, false);
    const SimOut dec_on = run_pm_pipeline(on_seq, 458u, true, true, false);
    printf("REPLAY_GPU_BW_ON: old=(gpu=%u,l3=%u,ddr=%u) new=(gpu=%u,l3=%u,ddr=%u,w=%llu) decay=(gpu=%u,ddr=%u)\n",
           old_on.last_dec.gpu_mhz, old_on.last_dec.l3_mhz, old_on.last_dec.ddr_min_mbps,
           new_on.last_dec.gpu_mhz, new_on.last_dec.l3_mhz, new_on.last_dec.ddr_min_mbps,
           (unsigned long long)new_on.v95_gpu_wins,
           dec_on.last_dec.gpu_mhz, dec_on.last_dec.ddr_min_mbps);

    CHECK(old_on.last_dec.l3_mhz <= 334u, "baseline V9.4 starved L3 (<=334 MHz) on GPU-only compute after 6 s");
    CHECK(new_on.last_dec.gpu_mhz == 1200u, "PM v9.5 keeps GPU 1200 MHz on cool BW_VEC4");
    CHECK(new_on.last_dec.l3_mhz >= 1440u, "PM v9.5 lifts L3 >= 1440 MHz on cool BW_VEC4");
    CHECK(new_on.last_dec.ddr_min_mbps == 9600u, "PM v9.5 lifts DDR to 9600 Mbps on cool BW_VEC4");
    CHECK(new_on.v95_gpu_wins >= 400ULL, "PM v9.5 records GPU DDR/L3 boost windows across 6.6 s cool burst");
    CHECK(dec_on.last_dec.gpu_mhz <= 279u && dec_on.last_dec.ddr_min_mbps <= 4200u,
          "GPU BW compute decays cleanly back to idle");

    /* 2. Dark-screen headless SSH GPU microbench (display_on = false) */
    SimWin off_seq[120];
    for (size_t i = 0u; i < 120u; ++i) {
        const bool active = (i < 80u);
        off_seq[i] = make_win(50u, 0u, active ? 4u : 0u, 0u,
                              active ? 14000ULL : 0ULL, 0ULL,
                              false, false, 0u, 52, true, 3500);
    }
    const SimOut old_off = run_pm_pipeline(off_seq, 80u, true, false, false);
    const SimOut new_off = run_pm_pipeline(off_seq, 80u, true, true, false);
    const SimOut idle_off = run_pm_pipeline(off_seq, 120u, true, true, false);
    printf("REPLAY_GPU_HEADLESS_OFF: old=(gpu=%u,ddr=%u) new=(gpu=%u,l3=%u,ddr=%u) idle_off=(gpu=%u,ddr=%u)\n",
           old_off.max_gpu, old_off.max_ddr,
           new_off.last_dec.gpu_mhz, new_off.last_dec.l3_mhz, new_off.last_dec.ddr_min_mbps,
           idle_off.last_dec.gpu_mhz, idle_off.last_dec.ddr_min_mbps);

    CHECK(old_off.max_gpu == 279u && old_off.max_ddr == 4200u,
          "baseline ComboDvfsV3 traps headless SSH GPU microbench at 279 MHz / 4200 DDR");
    CHECK(new_off.last_dec.gpu_mhz == 1200u && new_off.last_dec.l3_mhz >= 1440u &&
          new_off.last_dec.ddr_min_mbps == 9600u,
          "PM v9.5 unlocks headless SSH GPU microbench to 1200 MHz / L3 1440 / DDR 9600");
    CHECK(idle_off.last_dec.gpu_mhz <= 279u && idle_off.last_dec.ddr_min_mbps == 4200u,
          "screen-off idle stays strictly <= 279 MHz / 4200 DDR");

    /* 3. Headless GPU compute thermal ramp: backs off cleanly once hot (SoC>=70/75 or batt>=41.5 or th>=1) */
    SimWin hot_seq[220];
    for (size_t i = 0u; i < 220u; ++i) {
        const bool hot = (i >= 140u);
        hot_seq[i] = make_win(50u, 0u, 4u, 0u, 14000ULL, 0ULL,
                              false, false, hot ? 1u : 0u, hot ? 76 : 52, true, hot ? 4150 : 3500);
    }
    const SimOut hot_r = run_pm_pipeline(hot_seq, 220u, true, true, false);
    printf("REPLAY_GPU_HEADLESS_HOT: last=(gpu=%u,ddr=%u) therm_yields=%llu\n",
           hot_r.last_dec.gpu_mhz, hot_r.last_dec.ddr_min_mbps,
           (unsigned long long)hot_r.v95_therm_yields);
    CHECK(hot_r.last_dec.gpu_mhz <= 279u && hot_r.last_dec.ddr_min_mbps <= 4200u,
          "headless GPU compute backs off cleanly to cool floor when hot");
    CHECK(hot_r.v95_therm_yields >= 80ULL, "headless GPU hot ramp records therm yields");
}

/* New perf120.bench_opp=1 controlled benchmark & thermal fail-closed test */
static void test_bench_opp_thermal_fail_closed(void)
{
    xring_dvfs_config_t cfg = xring_dvfs_config_default();
    cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
    xring_dvfs_v2_state_t dvfs;
    xring_dvfs_v2_init(&dvfs, &cfg);
    PlanCV92SustainState s92;
    planc_v92_sustain_init(&s92);
    PlanCV95DdrOptState v95;
    planc_v95_state_init(&v95);

    xring_dvfs_input_t in;
    planc_v9_fill_input(&in, 20u, 0u, false, false, 48);

    /* 1. Cool screen-off bench_opp=1 engages sustainable non-turbo high OPPs */
    PlanCV92ThermalState cool = { 0u, true, 48, true, 3500 };
    xring_dvfs_decision_t dec;
    CHECK(combo_dvfs_v3_step(&dvfs, &in, false, &dec), "step cool off");
    CHECK(planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &cool),
          "bench_opp cool off");
    CHECK(v95.bench_active_now == 1u &&
          dec.cpu_mhz[0] == PLANC_V95_BENCH_CPU0_MHZ &&
          dec.cpu_mhz[1] == PLANC_V95_BENCH_CPU1_MHZ &&
          dec.cpu_mhz[2] == PLANC_V95_BENCH_CPU2_MHZ &&
          dec.cpu_mhz[3] == PLANC_V95_BENCH_CPU3_MHZ &&
          dec.l3_mhz == PLANC_V95_BENCH_L3_MHZ &&
          dec.gpu_mhz == PLANC_V95_BENCH_GPU_MHZ &&
          dec.ddr_min_mbps == PLANC_V95_BENCH_DDR_MBPS &&
          dec.ddr_max_mbps == XRING_DVFS_DDR_MAX_MBPS &&
          !dec.turbo_active,
          "bench_opp=1 votes high sustainable OPPs (non-turbo, DDR 9600, GPU 1200, L3 1594)");

    /* 2. SoC >= 75 C immediately disengages (fail-closed!) */
    PlanCV92ThermalState soc75 = { 0u, true, 75, true, 3500 };
    in.soc_temp_c = 75;
    CHECK(combo_dvfs_v3_step(&dvfs, &in, false, &dec), "step soc75");
    CHECK(planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &soc75),
          "bench_opp soc75");
    CHECK(v95.bench_active_now == 0u && v95.bench_therm_trips == 1ULL && dec.gpu_mhz <= 279u,
          "bench_opp immediately disengages at SoC=75 C");

    /* 3. Hysteresis: SoC=73 C stays latched off; SoC=72 C resumes cleanly */
    PlanCV92ThermalState soc73 = { 0u, true, 73, true, 3500 };
    in.soc_temp_c = 73;
    CHECK(combo_dvfs_v3_step(&dvfs, &in, false, &dec), "step soc73");
    CHECK(planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &soc73),
          "bench_opp soc73");
    CHECK(v95.bench_active_now == 0u, "bench_opp stays latched at SoC=73 C");

    PlanCV92ThermalState soc72 = { 0u, true, 72, true, 3500 };
    in.soc_temp_c = 72;
    CHECK(combo_dvfs_v3_step(&dvfs, &in, false, &dec), "step soc72");
    CHECK(planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &soc72),
          "bench_opp soc72");
    CHECK(v95.bench_active_now == 1u && dec.gpu_mhz == 1200u, "bench_opp resumes at SoC=72 C");

    /* 4. Battery >= 41.0 C (4100 cc) immediately disengages */
    PlanCV92ThermalState bat41 = { 0u, true, 52, true, 4100 };
    in.soc_temp_c = 52;
    CHECK(combo_dvfs_v3_step(&dvfs, &in, false, &dec), "step bat41");
    CHECK(planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &bat41),
          "bench_opp bat41");
    CHECK(v95.bench_active_now == 0u && v95.bench_therm_trips == 2ULL,
          "bench_opp immediately disengages at batt=41.0 C");

    /* Resume at batt=40.0 C (4000 cc) */
    PlanCV92ThermalState bat40 = { 0u, true, 52, true, 4000 };
    CHECK(combo_dvfs_v3_step(&dvfs, &in, false, &dec), "step bat40");
    CHECK(planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &bat40),
          "bench_opp bat40");
    CHECK(v95.bench_active_now == 1u, "bench_opp resumes at batt=40.0 C");

    /* 5. thermal_level >= 1 immediately disengages */
    PlanCV92ThermalState th1 = { 1u, true, 52, true, 3500 };
    CHECK(combo_dvfs_v3_step(&dvfs, &in, false, &dec), "step th1");
    CHECK(planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &th1),
          "bench_opp th1");
    CHECK(v95.bench_active_now == 0u && v95.bench_therm_trips == 3ULL,
          "bench_opp immediately disengages at th=1");

    /* 6. thermal_cap_pct < 92 (over_temp=true -> 75%) immediately disengages */
    in.over_temp = true;
    CHECK(combo_dvfs_v3_step(&dvfs, &in, false, &dec), "step cap75");
    CHECK(dec.thermal_cap_pct < 92u, "cap < 92");
    CHECK(planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &cool),
          "bench_opp cap75");
    CHECK(v95.bench_active_now == 0u, "bench_opp disengages when thermal_cap_pct < 92");

    /* 7. !soc_valid fail-closed */
    in.over_temp = false;
    PlanCV92ThermalState inv_soc = { 0u, false, 30, true, 3500 };
    CHECK(combo_dvfs_v3_step(&dvfs, &in, false, &dec), "step inv_soc");
    CHECK(planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &inv_soc),
          "bench_opp inv_soc");
    CHECK(v95.bench_active_now == 0u, "bench_opp fail-closed on !soc_valid");

    printf("BENCH_OPP_FAILCLOSED: trips=%llu wins=%llu (PASS)\n",
           (unsigned long long)v95.bench_therm_trips, (unsigned long long)v95.bench_opp_windows);
}

int main(void)
{
    test_cumulative_selftests_146();
    test_exhaustive_thermal_and_killswitch_truth_table();
    test_wave25_photos_zero_regression();
    test_wave25b_thermal_video_zero_regression();
    test_cool_light_30fps_video();
    test_a725h_1t_2t_memory_bound_unlock();
    test_heavy_gpu_bw_and_headless_compute();
    test_bench_opp_thermal_fail_closed();

    if (g_fails != 0u) {
        fprintf(stderr, "FAIL wave30h_v27_host_tdd failures=%u checks=%u\n", g_fails, g_checks);
        return 1;
    }
    printf("PASS wave30h_v27_host_tdd checks=%u\n", g_checks);
    return 0;
}
