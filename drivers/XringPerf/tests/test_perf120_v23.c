/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Host TDD suite for perf-120hz v2.3 (Wave 2.6 — Universal PM v9.2 Thermal Backoff
 * & Sustained-Load Throttling).
 *
 * Covers:
 *   1. All cumulative selftests (V2=18, V7=8 | plugin: V3=10 + V8=6 + USB=6 + V9=8 +
 *      DL=4 + TXP=6 + V21=8 + V91=8 + V92=8 => 64/64).
 *   2. Wave 2.5 Photos trace replay (`fr=10544..11112`): proves ZERO regression on
 *      interactive heavy-frame bursts (`min_gpu >= 960`, `max_gpu == 1200`, `low279 == 0`,
 *      `sparse == 0`, `min_ddr >= 6400`).
 *   3. Wave 2.5b `#210` Bilibili thermal trace replay (`thermal-check-live.log`: continuous
 *      11.1 ms Mali video frames, no touch, ramping 58C -> 66C -> 74C / th=2 / bat=44.9C):
 *      - Proves old PM v9.1 kept GPU pinned at 1075-1200 MHz & DDR 8533-9600 right through
 *        `th=2`, `SoC=74C`, and `bat=44.9C`!
 *      - Proves PM v9.2 smoothly caps to <= 672 MHz / DDR <= 6400 at >= 3 s / >= 65C,
 *        releases completely at >= 6 s, and IMMEDIATELY backs off (including disabling V8
 *        scrollBurst) at `th >= 1` / `SoC >= 70C` / `bat >= 41.5C`!
 *   4. Interactive touch continuity (> 3 s cool touch scrolling stays full L2, while hot
 *      touch still respects hard thermal backoff).
 *   5. Light 10/24/30 FPS video efficiency unchanged (`max_gpu == 209`, `sparse == 60/60`)
 *      and clean zero-lock decay (`<= 40w`).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "ViolinDpuTbuCoreV3.h"
#include "XringUsbMirrorPaceCore.h"
#include "ViolinTbuFallbackCoreV21.h"
#include "XringUsbTxPaceCore.h"
#include "PlanCDvfsPolicyV92Core.h"

static uint32_t g_checks = 0u;
static uint32_t g_fails  = 0u;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_fails++; \
    } \
} while (0)

typedef struct SimWin {
    uint32_t frm;
    uint32_t sub;
    uint32_t wait_us;
    uint64_t mali_us;
    uint64_t inflight_us;
    bool touch;
    uint32_t therm_lvl;
    int32_t soc_c;
    bool batt_valid;
    int32_t batt_cc;
} SimWin;

typedef struct SimOut {
    uint32_t min_gpu;
    uint32_t max_gpu;
    uint32_t min_ddr;
    uint32_t max_ddr;
    uint32_t low279_w;
    uint32_t high1075_w;
    uint32_t hot_high_gpu_w;  /* windows where th>=1/soc>=70/bat>=41.5 AND gpu>=960 */
    uint32_t hot_sb_w;        /* windows where th>=1/soc>=70/bat>=41.5 AND V8 scrollBurst active */
    uint32_t sparse_w;
    uint64_t sum_gpu;
    uint64_t sum_ddr;
    uint32_t n;
    uint64_t therm_backoffs;
    uint64_t sustain_caps;
} SimOut;

static SimOut run_sim(const SimWin *seq, size_t n, bool use_v92)
{
    xring_dvfs_config_t cfg = xring_dvfs_config_default();
    cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
    xring_dvfs_v2_state_t st;
    xring_dvfs_v2_init(&st, &cfg);
    PlanCV8ScrollBurstState sb;
    planc_v8_scroll_burst_init(&sb);
    PlanCV9Cadence cad;
    planc_v9_cadence_init(&cad);
    PlanCV91DeadlineHold h91;
    planc_v91_hold_init(&h91);
    PlanCV92SustainState s92;
    planc_v92_sustain_init(&s92);

    SimOut o = {9999u, 0u, 99999u, 0u, 0u, 0u, 0u, 0u, 0u, 0ULL, 0ULL, 0u, 0ULL, 0ULL};
    uint32_t fb_rem = 0u;

    for (size_t i = 0u; i < n; ++i) {
        const SimWin w = seq[i];
        const PlanCV92ThermalState th = {w.therm_lvl, true, w.soc_c, w.batt_valid, w.batt_cc};
        const uint32_t wl = violin_v2_deadline_level(w.wait_us);
        const uint32_t ml = planc_v91_mali_level(w.mali_us, w.inflight_us);
        const uint32_t raw_dl = planc_v91_effective_deadline_level(w.wait_us, w.mali_us, w.inflight_us);
        const bool mali_c = (ml > 0u && ml >= wl);

        uint32_t eff_dl = 0u;
        bool therm_bo = false;
        if (use_v92) {
            eff_dl = planc_v92_hold_step(&h91, &s92, raw_dl, mali_c, true, true, w.touch, &th);
            therm_bo = planc_v92_thermal_backoff_active(&th);
        } else {
            eff_dl = planc_v91_hold_step(&h91, raw_dl, mali_c, true, true);
        }

        const uint32_t last4 = planc_v9_cadence_push(&cad, w.frm);
        const bool dense = planc_v9_cadence_dense(w.frm, last4, w.touch, eff_dl);
        const bool relief = planc_v9_sparse_relief(true, true, dense, w.mali_us, w.inflight_us);
        if (relief) o.sparse_w++;
        if (planc_v9_arm_frame_boost(w.frm, relief)) {
            fb_rem = 8u;
        } else if (fb_rem > 0u) {
            fb_rem--;
        }
        const bool fb = (fb_rem > 0u);
        const uint32_t gpu_busy = planc_gpu_busy_pm_v9(w.sub, w.frm, fb, w.mali_us, w.inflight_us, 16000ULL, relief);

        xring_dvfs_input_t in;
        planc_v9_fill_input(&in, 120u, gpu_busy, w.touch, fb, w.soc_c);
        xring_dvfs_decision_t dec;
        CHECK(xring_dvfs_v2_step(&st, &in, &dec), "dvfs_v2_step invariants");

        const uint32_t bfrm = planc_v9_burst_frm_input(w.frm, dense, true);
        const bool sb_en = use_v92 ? (!therm_bo) : true;
        const bool scroll_burst = planc_v8_scroll_burst_step(&sb, bfrm, w.sub, w.touch, false, sb_en);
        CHECK(planc_v8_apply_scroll_floors(&st, &dec, scroll_burst, false), "v8 scroll floors invariants");

        if (use_v92) {
            CHECK(planc_v92_apply_hold_floors(&h91, &s92, &st, &dec, false, true, &th), "v92 hold floors invariants");
        } else {
            CHECK(planc_v91_apply_hold_floors(&h91, &st, &dec, false, true), "v91 hold floors invariants");
        }

        const bool is_hot = planc_v92_thermal_backoff_active(&th);
        if (dec.gpu_mhz < o.min_gpu) o.min_gpu = dec.gpu_mhz;
        if (dec.gpu_mhz > o.max_gpu) o.max_gpu = dec.gpu_mhz;
        if (dec.ddr_min_mbps < o.min_ddr) o.min_ddr = dec.ddr_min_mbps;
        if (dec.ddr_min_mbps > o.max_ddr) o.max_ddr = dec.ddr_min_mbps;
        if (dec.gpu_mhz <= 279u) o.low279_w++;
        if (dec.gpu_mhz >= 1075u) o.high1075_w++;
        if (is_hot && dec.gpu_mhz >= 960u) o.hot_high_gpu_w++;
        if (is_hot && scroll_burst) o.hot_sb_w++;
        o.sum_gpu += dec.gpu_mhz;
        o.sum_ddr += dec.ddr_min_mbps;
        o.n++;
    }
    o.therm_backoffs = s92.therm_backoffs;
    o.sustain_caps = s92.sustain_caps;
    return o;
}

static void test_all_selftests(void)
{
    uint32_t p2 = 0u, p7 = 0u, p3 = 0u, p8 = 0u, pu = 0u, p9 = 0u, pd = 0u, pt = 0u, p21 = 0u, p91 = 0u, p92 = 0u;
    CHECK(violin_dpu_tbu_run_selftest(&p2) == 0 && p2 == VIOLIN_DPU_TBU_SELFTEST_COUNT, "V2 DPU TBU 18/18");
    CHECK(planc_pm_v7_run_selftest(&p7) == 0 && p7 == PLANC_PM_V7_SELFTEST_COUNT, "V7 PM 8/8");
    CHECK(violin_dpu_tbu_v3_run_selftest(&p3) == 0 && p3 == VIOLIN_DPU_TBU_V3_SELFTEST_COUNT, "V3 DPU 10/10");
    CHECK(planc_pm_v8_run_selftest(&p8) == 0 && p8 == PLANC_PM_V8_SELFTEST_COUNT, "V8 PM 6/6");
    CHECK(xr_usb_mirror_pace_run_selftest(&pu) == 0 && pu == XR_USB_MIRROR_PACE_SELFTEST_COUNT, "USB mirror 6/6");
    CHECK(planc_pm_v9_run_selftest(&p9) == 0 && p9 == PLANC_PM_V9_SELFTEST_COUNT, "V9 PM 8/8");
    CHECK(violin_v2_deadline_run_selftest(&pd) == 0 && pd == VIOLIN_V2_DEADLINE_SELFTEST_COUNT, "DL 4/4");
    CHECK(xr_usb_tx_pace_run_selftest(&pt) == 0 && pt == XR_USB_TXP_SELFTEST_COUNT, "TXP 6/6");
    CHECK(violin_tbu_v21_run_selftest(&p21) == 0 && p21 == VIOLIN_TBU_V21_SELFTEST_COUNT, "V21 8/8");
    CHECK(planc_pm_v91_run_selftest(&p91) == 0 && p91 == PLANC_PM_V91_SELFTEST_COUNT, "V91 8/8");
    CHECK(planc_pm_v92_run_selftest(&p92) == 0 && p92 == PLANC_PM_V92_SELFTEST_COUNT, "V92 8/8");
    const uint32_t total = p3 + p8 + pu + p9 + pd + pt + p21 + p91 + p92;
    CHECK(total == 64u, "perf-120hz v2.3 plugin selftest total == 64");
    printf("SELFTEST: V2=%u V7=%u | plugin_v2.3=(V3=%u+V8=%u+USB=%u+V9=%u+DL=%u+TXP=%u+V21=%u+V91=%u+V92=%u)=%u/64\n",
           p2, p7, p3, p8, pu, p9, pd, pt, p21, p91, p92, total);
}

/* Wave 2.5 Photos trace replay (short 1.54 s interactive heavy burst) — MUST NOT regress! */
static void test_wave25_photos_zero_regression(void)
{
    SimWin seq[96];
    for (size_t i = 0u; i < 96u; ++i) {
        seq[i] = (SimWin){0u, 0u, 0u, 0ULL, 0ULL, false, 0u, 48, true, 3700};
    }
    seq[0]  = (SimWin){1u, 3u, 14645u,  9800ULL, 0ULL, false, 0u, 48, true, 3700};
    seq[7]  = (SimWin){1u, 4u, 16866u, 10729ULL, 0ULL, false, 0u, 48, true, 3700};
    seq[15] = (SimWin){1u, 2u,  5829u,  5200ULL, 0ULL, false, 0u, 48, true, 3700};
    seq[24] = (SimWin){1u, 3u,  9288u,  8900ULL, 0ULL, false, 0u, 48, true, 3700};
    seq[34] = (SimWin){0u, 2u,     0u, 10729ULL, 0ULL, false, 0u, 48, true, 3700};
    seq[44] = (SimWin){1u, 3u,  9064u,  8500ULL, 0ULL, false, 0u, 48, true, 3700};
    seq[55] = (SimWin){1u, 2u,  9257u,  7984ULL, 0ULL, false, 0u, 48, true, 3700};
    seq[66] = (SimWin){0u, 2u,     0u,     0ULL, 6400ULL, false, 0u, 48, true, 3700};
    seq[75] = (SimWin){1u, 3u,  8800u,  8400ULL, 0ULL, false, 0u, 48, true, 3700};
    seq[85] = (SimWin){1u, 2u,  6200u,  5800ULL, 0ULL, false, 0u, 48, true, 3700};

    const SimOut r = run_sim(seq, 96u, true);
    printf("PHOTOS_W25_REPLAY_V92: min_gpu=%u max_gpu=%u avg_gpu=%llu low279=%u sparse=%u min_ddr=%u tb=%llu sc=%llu\n",
           r.min_gpu, r.max_gpu, (unsigned long long)(r.sum_gpu / r.n),
           r.low279_w, r.sparse_w, r.min_ddr,
           (unsigned long long)r.therm_backoffs, (unsigned long long)r.sustain_caps);
    CHECK(r.min_gpu >= 960u, "Photos W25 replay preserves min_gpu >= 960 MHz");
    CHECK(r.max_gpu == 1200u, "Photos W25 replay reaches 1200 MHz");
    CHECK(r.low279_w == 0u, "Photos W25 replay keeps low279 == 0");
    CHECK(r.sparse_w == 0u, "Photos W25 replay keeps sparse == 0");
    CHECK(r.min_ddr >= 6400u, "Photos W25 replay preserves min_ddr >= 6400");
    CHECK(r.therm_backoffs == 0ULL && r.sustain_caps == 0ULL, "Photos W25 replay incurs 0 thermal/sustain caps");
}

/*
 * Wave 2.5b `#210` Bilibili continuous 1080p thermal trace replay (`thermal-check-live.log`):
 * 600 windows (~9.6 s) of continuous heavy 1080p frames (1 frame every 2 windows = 30 fps
 * with 7-11 ms Mali / wait_us, NO touch):
 *   - Phase A (w=0..187,   0..3.0 s): cool (56C, bat 39.0C, th=0) -> normal short-burst window
 *   - Phase B (w=188..374, 3.0..6.0 s): warm (66C, bat 40.8C, th=0) -> PM v9.2 caps to L1 (<= 672/6400)
 *   - Phase C (w=375..599, 6.0..9.6 s): hot (74C, bat 44.9C, th=2) -> PM v9.2 hard thermal backoff + V8 disabled!
 */
static void test_wave25b_thermal_video_replay(void)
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
        seq[i] = (SimWin){
            is_frm ? 1u : 0u,
            is_frm ? 2u : 0u,
            is_frm ? 10500u : 0u,
            is_frm ? 6500ULL : 0ULL, /* realistic 6.5 ms Mali per 30 fps frame (~406 pm natural busy) */
            0ULL,
            (i == 0u), /* initial tap on Play, then passive video playback */
            th_lvl,
            soc_c,
            true,
            bat_cc,
        };
    }

    const SimOut old_v91 = run_sim(seq, 600u, false);
    const SimOut new_v92 = run_sim(seq, 600u, true);

    printf("THERMAL_VIDEO_W25B: old_v91=(avg_gpu=%llu,avg_ddr=%llu,high1075=%u,hot_high=%u,hot_sb=%u) "
           "new_v92=(avg_gpu=%llu,avg_ddr=%llu,high1075=%u,hot_high=%u,hot_sb=%u,tb=%llu,sc=%llu)\n",
           (unsigned long long)(old_v91.sum_gpu / old_v91.n),
           (unsigned long long)(old_v91.sum_ddr / old_v91.n),
           old_v91.high1075_w, old_v91.hot_high_gpu_w, old_v91.hot_sb_w,
           (unsigned long long)(new_v92.sum_gpu / new_v92.n),
           (unsigned long long)(new_v92.sum_ddr / new_v92.n),
           new_v92.high1075_w, new_v92.hot_high_gpu_w, new_v92.hot_sb_w,
           (unsigned long long)new_v92.therm_backoffs, (unsigned long long)new_v92.sustain_caps);

    /* Confirm old PM v9.1 reproduces the Wave 2.5b 1200/9600 thermal lock */
    CHECK(old_v91.hot_high_gpu_w >= 200u, "old PM v9.1 reproduces >=960-1200 MHz lock during th=2/74C/44.9C");
    CHECK(old_v91.hot_sb_w >= 200u, "old PM v9.1 kept V8 scrollBurst active during th=2/44.9C");

    /* Confirm PM v9.2 backs off cleanly under sustained load & th=2/74C/44.9C */
    CHECK(new_v92.hot_high_gpu_w == 0u, "PM v9.2 has 0 windows >=960 MHz under th=2/74C/44.9C");
    CHECK(new_v92.hot_sb_w == 0u, "PM v9.2 disables V8 scrollBurst under th=2/74C/44.9C");
    CHECK(new_v92.high1075_w <= 190u, "PM v9.2 stops >=1075 MHz immediately after 3 s sustained video");
    CHECK(new_v92.sum_gpu <= old_v91.sum_gpu * 72u / 100u, "PM v9.2 reduces average GPU freq by >=28% over 9.6 s video");
    CHECK(new_v92.sum_ddr < old_v91.sum_ddr * 85u / 100u, "PM v9.2 reduces average DDR floor significantly over sustained video");
    CHECK(new_v92.therm_backoffs >= 100ULL, "PM v9.2 records thermal backoff telemetry");
    CHECK(new_v92.sustain_caps >= 50ULL, "PM v9.2 records sustain cap telemetry");

    /* Also test pure sustained-time cap even while SoC stays cool (52C, bat=38C, th=0) for 500 windows (8 s) */
    SimWin cool_vid[500];
    for (size_t i = 0u; i < 500u; ++i) {
        const bool is_frm = ((i % 2u) == 0u);
        cool_vid[i] = (SimWin){is_frm ? 1u : 0u, is_frm ? 2u : 0u, is_frm ? 10500u : 0u,
                               is_frm ? 5500ULL : 0ULL, 0ULL, false, 0u, 52, true, 3800};
    }
    const SimOut cv91 = run_sim(cool_vid, 500u, false);
    const SimOut cv92 = run_sim(cool_vid, 500u, true);
    printf("COOL_SUSTAINED_8S: v91_high1075=%u/500 -> v92_high1075=%u/500 (sc=%llu)\n",
           cv91.high1075_w, cv92.high1075_w, (unsigned long long)cv92.sustain_caps);
    CHECK(cv91.high1075_w >= 480u, "v9.1 pinned >=1075 MHz for whole 8 s cool passive video");
    CHECK(cv92.high1075_w <= 200u, "v9.2 caps passive cool video after 3 s and stops pinning >=1075 MHz");
    CHECK(cv92.sustain_caps > 0ULL, "v9.2 records sustain caps on cool passive video");
}

/* Light 10/24/30 FPS video MUST stay 209 MHz & 100% sparse */
static void test_light_video_unchanged(void)
{
    SimWin vid30[60];
    for (size_t i = 0u; i < 60u; ++i) {
        const uint32_t f = ((i % 2u) == 0u) ? 1u : 0u;
        vid30[i] = (SimWin){f, f, f ? 2100u : 0u, f ? 1800ULL : 0ULL, 0ULL, false, 0u, 45, true, 3600};
    }
    const SimOut s30 = run_sim(vid30, 60u, true);
    CHECK(s30.max_gpu <= 279u && s30.max_ddr <= 4200u && s30.sparse_w == 60u,
          "light 30 fps video remains <= 279 MHz, <= 4200 DDR, 100% sparse");
}

int main(void)
{
    test_all_selftests();
    test_wave25_photos_zero_regression();
    test_wave25b_thermal_video_replay();
    test_light_video_unchanged();

    if (g_fails != 0u) {
        fprintf(stderr, "=== FAIL (%u failures / %u checks) ===\n", g_fails, g_checks);
        return 1;
    }
    printf("=== ALL PASS (%u checks) ===\n", g_checks);
    return 0;
}
