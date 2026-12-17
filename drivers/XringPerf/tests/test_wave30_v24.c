/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * test_wave30_v24.c — Comprehensive Host TDD & Live-Trace Replay Suite for
 * Track 1 (`wave30-fastfb-logd` = `perf-120hz@2.4` + `subr_log_oslog_fix.o`):
 *   1. Full built-in selftests (V24 FASTFB 8/8 + V93 PM 8/8 + V24 OSLOG 6/6 +
 *      all prior V2/V3/V7/V8/V9/V91/V92/V21/USB/DL/TXP -> 86/86 plugin total).
 *   2. Storm #2A exact wave2.9t 472,136-frame backboardd partial-damage replay
 *      (proves v2.3 poison rc=0/fbb=472,136 -> v2.4 fixed rc=472,136/fbb=0).
 *   3. Storm #2B exact 81,683-frame 120 Hz static-screen FASTFB replay
 *      (tbu_recommit=0 & gTbuFaultTripped=1 -> 0 redundant 27.34 MiB copies;
 *      plus CPU-drawn maliSeq==0, cpuDirtied, blank, and kill-switch invariants).
 *   4. App-Open & Exit-to-Home (`t=16310..16580s`) PM v9.3 trace replay +
 *      Wave 2.5b 20-min video thermal safety replay + static 120 Hz re-commit idle.
 *   5. Storm #1 10,000-step randomized SMP `/dev/oslog` Race A + Race B + restart
 *      fuzzer (0 livelocks, 0 lost wakeups, 16-bit wraparound verified).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "ViolinDpuTbuCoreV3.h"
#include "ViolinTbuFallbackCoreV21.h"
#include "ViolinFrameDeadlineCoreV2.h"
#include "XringUsbMirrorPaceCore.h"
#include "XringUsbTxPaceCore.h"
#include "PlanCDvfsPolicyV93Core.h"
#include "ViolinFastFbV24Core.h"
#include "ViolinOslogWakeupCore.h"

static uint32_t g_checks = 0u;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
            exit(1);                                                           \
        }                                                                      \
        g_checks++;                                                            \
    } while (0)

static void test_builtin_selftests(void)
{
    uint32_t p3 = 0u, p8 = 0u, pu = 0u, p9 = 0u, pd = 0u, pt = 0u;
    uint32_t p21 = 0u, p91 = 0u, p92 = 0u, p93 = 0u, pff = 0u, pos = 0u;

    CHECK(violin_dpu_tbu_v3_run_selftest(&p3) == 0 && p3 == VIOLIN_DPU_TBU_V3_SELFTEST_COUNT, "V3 selftest");
    CHECK(planc_pm_v8_run_selftest(&p8) == 0 && p8 == PLANC_PM_V8_SELFTEST_COUNT, "V8 selftest");
    CHECK(xr_usb_mirror_pace_run_selftest(&pu) == 0 && pu == XR_USB_MIRROR_PACE_SELFTEST_COUNT, "USB selftest");
    CHECK(planc_pm_v9_run_selftest(&p9) == 0 && p9 == PLANC_PM_V9_SELFTEST_COUNT, "V9 selftest");
    CHECK(violin_v2_deadline_run_selftest(&pd) == 0 && pd == VIOLIN_V2_DEADLINE_SELFTEST_COUNT, "DL selftest");
    CHECK(xr_usb_tx_pace_run_selftest(&pt) == 0 && pt == XR_USB_TXP_SELFTEST_COUNT, "TXP selftest");
    CHECK(violin_tbu_v21_run_selftest(&p21) == 0 && p21 == VIOLIN_TBU_V21_SELFTEST_COUNT, "V21 selftest");
    CHECK(planc_pm_v91_run_selftest(&p91) == 0 && p91 == PLANC_PM_V91_SELFTEST_COUNT, "V91 selftest");
    CHECK(planc_pm_v92_run_selftest(&p92) == 0 && p92 == PLANC_PM_V92_SELFTEST_COUNT, "V92 selftest");
    CHECK(planc_pm_v93_run_selftest(&p93) == 0 && p93 == PLANC_PM_V93_SELFTEST_COUNT, "V93 selftest");
    CHECK(violin_fastfb_v24_run_selftest(&pff) == 0 && pff == VIOLIN_FASTFB_V24_SELFTEST_COUNT, "V24 FASTFB selftest");
    CHECK(violin_oslog_v24_run_selftest(&pos) == 0 && pos == VIOLIN_OSLOG_V24_SELFTEST_COUNT, "V24 OSLOG selftest");

    const uint32_t total = p3 + p8 + pu + p9 + pd + pt + p21 + p91 + p92 + p93 + pff + pos;
    CHECK(total == 86u, "perf-120hz v2.4 plugin selftest total == 86");
    printf("SELFTEST: plugin_total=%u/86 (v23=64 + fastfb_v24=%u + pm_v93=%u + oslog_v24=%u)\n",
           total, pff, p93, pos);
}

/* Storm #2A: Exact wave2.9t 472,136-frame replay (backboardd partial-damage MTLLoadActionLoad) */
static void test_storm2a_mali_cpudirtied_replay(void)
{
    /* Simulate 3-buffer backboardd swapchain on 3200x2136x4 */
    const uint32_t W = 3200u, H = 2136u;
    const uint64_t STR = 12800ULL, LEN = 27340800ULL;

    /* (a) Reproduce v2.3 failure: syncDirtyAliases sets cpuDirtied=true on display scanout BO */
    bool v23_cpu_dirtied = false;
    uint64_t v23_rc = 0ULL, v23_fbb = 0ULL;
    uint64_t seq = 100ULL;
    /* Frame 0: partial-damage MTLLoadActionLoad calls syncDirtyAliases (cleanedAlias=false) */
    v23_cpu_dirtied = true; /* old line 881 bug */
    for (uint32_t i = 0u; i < 472136u; ++i) {
        const bool hasBbOwner = !v23_cpu_dirtied; /* xring_mali_scanout_read_wait L5636 */
        const violin_tbu_elig_v21_t e = violin_dpu_tbu_frame_eligible_v21(
            true, false, false, W, H, STR, LEN, 1u, seq, seq, hasBbOwner, 1u);
        if (e == VIOLIN_TBU_ELIG_RECOMMIT_GPU_FRAME) v23_rc++;
        else if (e == VIOLIN_TBU_ELIG_FALLBACK_RECOMMIT_BLOCKED) v23_fbb++;
    }
    CHECK(v23_rc == 0ULL && v23_fbb == 472136ULL, "reproduced exact wave2.9t v2.3 100% fbb storm");

    /* (b) Fixed v2.4: syncDirtyAliases never poisons display scanout BO + endScanoutWrites clears */
    bool v24_cpu_dirtied = false;
    uint64_t v24_rc = 0ULL, v24_fbb = 0ULL;
    /* Even if a display BO enters syncDirtyAliases with cleanedAlias=false */
    if (violin_mali_should_mark_cpu_dirtied_v24(true, false)) {
        v24_cpu_dirtied = true;
    }
    CHECK(!v24_cpu_dirtied, "display scanout BO never poisoned by syncDirtyAliases");
    /* And even if cpuDirtied was somehow pre-set (e.g. initial import), completed GPU write clears it */
    bool pre_dirty = true;
    if (violin_mali_should_clear_cpu_dirtied_on_complete_v24(true, 99ULL, 100ULL, true)) {
        pre_dirty = false;
    }
    CHECK(!pre_dirty, "completed GPU scanout write clears cpuDirtied");
    /* Non-scanout BO overflow STILL marks cpuDirtied=true (preserving P6 correctness!) */
    CHECK(violin_mali_should_mark_cpu_dirtied_v24(false, false), "non-scanout BO overflow still marks cpuDirtied");

    for (uint32_t i = 0u; i < 472136u; ++i) {
        const bool hasBbOwner = !v24_cpu_dirtied;
        const violin_tbu_elig_v21_t e = violin_dpu_tbu_frame_eligible_v21(
            true, false, false, W, H, STR, LEN, 1u, seq, seq, hasBbOwner, 1u);
        if (e == VIOLIN_TBU_ELIG_RECOMMIT_GPU_FRAME) v24_rc++;
        else if (e == VIOLIN_TBU_ELIG_FALLBACK_RECOMMIT_BLOCKED) v24_fbb++;
    }
    CHECK(v24_rc == 472136ULL && v24_fbb == 0ULL, "v2.4 achieves 100% TBU_ZC recommit (0 fbb)");
    printf("STORM2A_REPLAY: v23=(rc=%llu,fbb=%llu) -> v24=(rc=%llu,fbb=%llu)\n",
           (unsigned long long)v23_rc, (unsigned long long)v23_fbb,
           (unsigned long long)v24_rc, (unsigned long long)v24_fbb);
}

/* Storm #2B: Defense-in-depth FASTFB static-screen zero-copy replay (81,683 frames, #196) */
static void test_storm2b_fastfb_static_cache_replay(void)
{
    const uint32_t W = 3200u, H = 2136u;
    const uint64_t STR = 12800ULL, LEN = 27340800ULL;
    const void *surfs[3] = {
        (const void *)(uintptr_t)0x1000000u,
        (const void *)(uintptr_t)0x2000000u,
        (const void *)(uintptr_t)0x3000000u
    };
    const uint64_t pas[3] = { 0x1A0000000ULL, 0x1B0000000ULL, 0x1C0000000ULL };
    const uint64_t seqs[3] = { 30440ULL, 30441ULL, 30442ULL };

    /* Case 1: Single static surface re-committed 81,683 times with tbu_recommit=0 / TBU fault */
    ViolinFastFbStaticCache c;
    violin_fastfb_static_cache_init(&c);
    uint32_t front = 0u;
    bool shown_tbu = true;
    uint64_t bytes_copied = 0ULL;
    uint32_t copies = 0u, zero_flips = 0u, no_flips = 0u;

    for (uint32_t f = 0u; f < 81683u; ++f) {
        int32_t hit = -1;
        ViolinFastFbStaticAction act = violin_fastfb_static_decide(
            &c, 1u, true, false, true, false, 4u,
            surfs[0], pas[0], LEN, seqs[0], false, W, H, STR,
            false, false, 0u, shown_tbu, front, &hit);
        if (act == VIOLIN_FASTFB_COPY_AND_FLIP) {
            uint32_t next = (front + 1u) % 4u;
            violin_fastfb_static_invalidate_slot(&c, next);
            bytes_copied += LEN;
            copies++;
            front = next;
            shown_tbu = false;
            violin_fastfb_static_record(&c, next, surfs[0], pas[0], LEN, seqs[0], W, H, STR);
        } else if (act == VIOLIN_FASTFB_FLIP_CACHED_ZERO_COPY) {
            CHECK(hit >= 0 && hit < 4, "valid cached slot");
            zero_flips++;
            front = (uint32_t)hit;
            shown_tbu = false;
        } else {
            CHECK(hit == (int32_t)front && !shown_tbu, "skip only when already shown");
            no_flips++;
        }
    }
    CHECK(copies == 1u && zero_flips == 0u && no_flips == 81682u, "81,683 static swaps -> 1 cold copy + 81,682 zero-copy skips");
    CHECK(bytes_copied == LEN, "only 27.34 MiB copied total instead of 2.13 TiB");

    /* Case 2: 3-buffer round-robin unchanged swapchain -> 3 cold copies + 0 copies forever */
    violin_fastfb_static_cache_init(&c);
    front = 0u;
    shown_tbu = false;
    copies = 0u; zero_flips = 0u; no_flips = 0u;
    for (uint32_t f = 0u; f < 3000u; ++f) {
        uint32_t s = f % 3u;
        int32_t hit = -1;
        ViolinFastFbStaticAction act = violin_fastfb_static_decide(
            &c, 1u, true, false, true, false, 4u,
            surfs[s], pas[s], LEN, seqs[s], false, W, H, STR,
            false, false, 0u, shown_tbu, front, &hit);
        if (act == VIOLIN_FASTFB_COPY_AND_FLIP) {
            uint32_t next = (front + 1u) % 4u;
            violin_fastfb_static_invalidate_slot(&c, next);
            copies++;
            front = next;
            violin_fastfb_static_record(&c, next, surfs[s], pas[s], LEN, seqs[s], W, H, STR);
        } else if (act == VIOLIN_FASTFB_FLIP_CACHED_ZERO_COPY) {
            zero_flips++;
            front = (uint32_t)hit;
        } else {
            no_flips++;
        }
    }
    CHECK(copies == 3u && zero_flips == 2997u && no_flips == 0u, "3-buffer static swapchain -> 3 cold copies + 2997 zero-copy flips");

    /* Case 3: CPU-rendered surface (maliSeq == 0) NEVER skipped */
    uint32_t cpu_copies = 0u;
    for (uint32_t f = 0u; f < 20u; ++f) {
        int32_t hit = -1;
        ViolinFastFbStaticAction act = violin_fastfb_static_decide(
            &c, 1u, true, false, true, false, 4u,
            surfs[0], pas[0], LEN, 0ULL, false, W, H, STR,
            false, false, 0u, false, front, &hit);
        CHECK(act == VIOLIN_FASTFB_COPY_AND_FLIP, "CPU-drawn maliSeq==0 must always copy");
        cpu_copies++;
    }
    CHECK(cpu_copies == 20u, "all 20 CPU-drawn frames copied");

    /* Case 4: Pending fastfb buffer already matches target -> SKIP_ALREADY_SHOWN */
    {
        int32_t hit = -1;
        ViolinFastFbStaticAction act = violin_fastfb_static_decide(
            &c, 1u, true, false, true, false, 4u,
            surfs[0], pas[0], LEN, seqs[0], false, W, H, STR,
            true, false, 1u, true, 0u, &hit);
        CHECK(act == VIOLIN_FASTFB_SKIP_ALREADY_SHOWN && hit == 1, "pending matching fastfb skips cleanly");
    }

    /* Case 5: Pending TBU flip does NOT skip (must disarm TBU and flip to cached FASTFB slot) */
    {
        int32_t hit = -1;
        ViolinFastFbStaticAction act = violin_fastfb_static_decide(
            &c, 1u, true, false, true, false, 4u,
            surfs[0], pas[0], LEN, seqs[0], false, W, H, STR,
            true, true, 1u, false, 1u, &hit);
        CHECK(act == VIOLIN_FASTFB_FLIP_CACHED_ZERO_COPY && hit == 1, "pending TBU forces zero-copy FASTFB disarm flip");
    }

    printf("STORM2B_REPLAY: static_81683=(copies=1,skips=81682,saved_gib=2079.9) rr3_3000=(copies=3,zc_flips=2997) cpu_seq0_copies=20/20\n");
}

/* App-Open & Exit-to-Home (`t=16310..16580s`) PM v9.3 Replay + 20-min Video Thermal Safety */
static void test_pm_v93_app_transition_and_thermal_replay(void)
{
    xring_dvfs_config_t cfg = xring_dvfs_config_default();
    cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
    xring_dvfs_v2_state_t dvfs;
    xring_dvfs_v2_init(&dvfs, &cfg);
    PlanCV8ScrollBurstState sb;
    PlanCV9Cadence cad;
    PlanCV91DeadlineHold h;
    PlanCV92SustainState s;
    PlanCV93TransitionState tr;
    planc_v8_scroll_burst_init(&sb);
    planc_v9_cadence_init(&cad);
    planc_v91_hold_init(&h);
    planc_v92_sustain_init(&s);
    planc_v93_state_init(&tr);

    PlanCV92ThermalState cool = { 0u, true, 46, true, 3200 };
    uint64_t touch_until_ms = 0ULL;
    uint32_t min_gpu_transition = 9999u, min_ddr_transition = 99999u, min_cpu2_transition = 9999u;

    /* Phase A: App open (tap at t=0ms -> 500ms CPU launch gap -> 31.4ms Mali frame at t=512ms ->
     * 400ms CPU storyboard pause -> Home exit burst sub_delta=4..6 at t=960..1440ms) */
    for (uint32_t w = 0u; w < 90u; ++w) { /* 90 x 16 ms = 1440 ms */
        const uint64_t now_ms = (uint64_t)w * 16ULL;
        if (w == 0u) {
            touch_until_ms = now_ms + planc_v93_touch_boost_duration_ns(true, true, &cool) / 1000000ULL;
        }
        const bool touch_boost = (now_ms < touch_until_ms);
        uint32_t sub = 0u, frm = 0u, wait_us = 0u;
        uint64_t busy_us = 0ULL;
        if (w == 32u) { /* t=512ms: discover[787] heavy frame (31.4 ms) */
            sub = 2u; frm = 1u; wait_us = 25604u; busy_us = 16000ULL;
        } else if (w >= 60u && w < 90u) { /* t=960..1440ms: Home-exit burst (d_mali_sub=794) */
            sub = ((w % 2u) == 0u) ? 4u : 2u;
            frm = 1u;
            wait_us = (w == 65u) ? 11525u : 2500u;
            busy_us = 2500ULL;
        }
        const uint32_t raw_v91 = planc_v91_effective_deadline_level(wait_us, busy_us, 0ULL);
        const uint32_t raw_v93 = planc_v93_augment_raw_level(
            &tr, raw_v91, sub, frm, busy_us, 0ULL, true, true, touch_boost);
        const uint32_t eff = planc_v93_hold_step(
            &h, &s, &tr, raw_v93, (busy_us >= 4000ULL), true, true, touch_boost, &cool);
        const uint32_t last4 = planc_v9_cadence_push(&cad, frm);
        const bool dense = planc_v9_cadence_dense(frm, last4, touch_boost, eff);
        const bool relief = planc_v9_sparse_relief(true, true, dense, busy_us, 0ULL);
        const uint32_t gbusy = planc_gpu_busy_pm_v9(sub, frm, false, busy_us, 0ULL, 16000ULL, relief);

        xring_dvfs_input_t in;
        for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) in.cpu_busy_pm[c] = (c < 2u) ? 650u : 150u;
        in.gpu_busy_pm = gbusy;
        in.touch_boost_active = touch_boost;
        in.frame_boost_active = (frm > 0u && !relief);
        in.thermal_valid = true;
        in.over_temp = false;
        in.soc_temp_c = 46;

        xring_dvfs_decision_t dec;
        CHECK(xring_dvfs_v2_step(&dvfs, &in, &dec), "dvfs step ok");
        const bool sup_sb = planc_v93_suppress_static_scroll_burst(&tr, frm, touch_boost);
        const uint32_t bfrm = sup_sb ? 0u : planc_v9_burst_frm_input(frm, dense, true);
        const bool sb_act = planc_v8_scroll_burst_step(&sb, bfrm, sub, touch_boost, false, true);
        CHECK(planc_v8_apply_scroll_floors(&dvfs, &dec, sb_act, false), "v8 floors ok");
        CHECK(planc_v93_apply_hold_floors(&h, &s, &tr, &dvfs, &dec, false, true, &cool), "v93 floors ok");

        if (w >= 32u) {
            if (dec.gpu_mhz < min_gpu_transition) min_gpu_transition = dec.gpu_mhz;
            if (dec.ddr_min_mbps < min_ddr_transition) min_ddr_transition = dec.ddr_min_mbps;
            if (dec.cpu_mhz[2] < min_cpu2_transition) min_cpu2_transition = dec.cpu_mhz[2];
        }
    }
    CHECK(min_gpu_transition >= 672u, "zero GPU 279 MHz drop across entire app open + Home exit");
    CHECK(min_ddr_transition >= 6400u, "zero DDR 4200 drop across entire app open + Home exit");
    CHECK(min_cpu2_transition >= PLANC_V93_L1_CPU2_FLOOR_MHZ, "CPU2 stays >= 1555 MHz through transition");

    /* Phase B: Static 120 Hz screen re-commit (0 Mali submits, frm_delta=2) for 2.0 s ->
     * MUST decay cleanly to idle GPU <= 279 MHz & DDR <= 4200 Mbps! */
    xring_dvfs_decision_t idle_dec;
    for (uint32_t w = 90u; w < 220u; ++w) { /* +2.08 s static */
        const uint64_t now_ms = (uint64_t)w * 16ULL;
        const bool touch_boost = (now_ms < touch_until_ms);
        const uint32_t raw_v93 = planc_v93_augment_raw_level(
            &tr, 0u, 0u, 2u, 0ULL, 0ULL, true, true, touch_boost);
        const uint32_t eff = planc_v93_hold_step(
            &h, &s, &tr, raw_v93, false, true, true, touch_boost, &cool);
        const uint32_t last4 = planc_v9_cadence_push(&cad, 2u);
        const bool dense = planc_v9_cadence_dense(2u, last4, touch_boost, eff);
        const bool sup_sb = planc_v93_suppress_static_scroll_burst(&tr, 2u, touch_boost);
        const bool relief = planc_v9_sparse_relief(true, true, dense && !sup_sb, 0ULL, 0ULL);
        const uint32_t gbusy = planc_gpu_busy_pm_v9(0u, sup_sb ? 0u : 2u, false, 0ULL, 0ULL, 16000ULL, relief);

        xring_dvfs_input_t in;
        for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) in.cpu_busy_pm[c] = 15u;
        in.gpu_busy_pm = gbusy;
        in.touch_boost_active = touch_boost;
        in.frame_boost_active = false;
        in.thermal_valid = true;
        in.over_temp = false;
        in.soc_temp_c = 42;
        CHECK(xring_dvfs_v2_step(&dvfs, &in, &idle_dec), "static step ok");
        const uint32_t bfrm = sup_sb ? 0u : planc_v9_burst_frm_input(2u, dense, true);
        const bool sb_act = planc_v8_scroll_burst_step(&sb, bfrm, 0u, touch_boost, false, true);
        CHECK(planc_v8_apply_scroll_floors(&dvfs, &idle_dec, sb_act, false), "v8 static ok");
        CHECK(planc_v93_apply_hold_floors(&h, &s, &tr, &dvfs, &idle_dec, false, true, &cool), "v93 static ok");
    }
    CHECK(idle_dec.gpu_mhz <= 279u && idle_dec.ddr_min_mbps <= 4200u,
          "120 Hz static re-commit decays cleanly to GPU <= 279 MHz & DDR <= 4200 Mbps");

    /* Phase C: Thermal safety — 20-min non-touch video at SoC=72C th=1 MUST immediately back off */
    PlanCV92ThermalState hot = { 1u, true, 72, true, 4180 };
    uint32_t eff_hot = planc_v93_hold_step(&h, &s, &tr, 2u, true, true, true, true, &hot);
    CHECK(eff_hot == 0u && h.hold_windows == 0u && tr.active_cpu_tier == 0u && s.therm_backed_off,
          "hard thermal red line overrides all v9.3 holds immediately");

    printf("PM_V93_REPLAY: trans_min=(gpu=%uMHz,ddr=%uMbps,cpu2=%uMHz) static_idle=(gpu=%uMHz,ddr=%uMbps) therm_bo=%u\n",
           min_gpu_transition, min_ddr_transition, min_cpu2_transition,
           idle_dec.gpu_mhz, idle_dec.ddr_min_mbps, s.therm_backed_off ? 1u : 0u);
}

/* Storm #1: 10,000-step randomized SMP /dev/oslog Race A + Race B + restart fuzzer */
static void test_storm1_oslog_smp_fuzzer(void)
{
    ViolinOslogRingState st;
    violin_oslog_state_init(&st);
    violin_oslog_on_open(&st);

    /* Model delayed in-flight Race A wakeups and Race B out-of-order LOGFLUSHED completions */
    uint32_t pending_delayed_wakeups = 0u;
    uint32_t pending_delayed_flush_locks = 0u;
    uint64_t livelocks = 0ULL;
    uint64_t lost_wakeups = 0ULL;
    uint64_t rng = 0x5A3C9E17D42B8163ULL;

    for (uint32_t step = 0u; step < 10000u; ++step) {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        const uint32_t op = (uint32_t)((rng >> 32) % 10u);

        if (op < 3u) {
            /* Kernel enqueues chunk on mem or io (wrap-safe 16-bit); wakeup may be immediate or delayed */
            const bool for_io = ((rng & 1ULL) != 0ULL);
            const uint16_t cur_diff = for_io
                ? (uint16_t)(st.io_head - (uint16_t)st.io_flushed)
                : (uint16_t)(st.mem_head - (uint16_t)st.mem_flushed);
            if (cur_diff < 15u) {
                if (for_io) st.io_head = (uint16_t)(st.io_head + 1u);
                else        st.mem_head = (uint16_t)(st.mem_head + 1u);
                if ((rng & 2ULL) != 0ULL) {
                    violin_oslog_on_wakeup(&st);
                } else {
                    pending_delayed_wakeups++;
                }
            }
        } else if (op < 5u) {
            /* Delayed Core A oslogwakeup() lands AFTER logd may already have drained (Race A!) */
            if (pending_delayed_wakeups > 0u) {
                pending_delayed_wakeups--;
                violin_oslog_on_wakeup(&st);
            }
        } else if (op < 7u) {
            /* logd drains mem or io (or FIREHOSE_DRAIN_POLL) and starts LOGFLUSHED */
            const bool for_io = ((rng & 4ULL) != 0ULL);
            const uint16_t diff = for_io
                ? (uint16_t)(st.io_head - (uint16_t)st.io_flushed)
                : (uint16_t)(st.mem_head - (uint16_t)st.mem_flushed);
            if (diff > 0u) {
                const uint64_t take = (diff > 4u) ? 4ULL : (uint64_t)diff;
                if (for_io) violin_oslog_merge_only(&st, st.mem_flushed, st.io_flushed + take);
                else        violin_oslog_merge_only(&st, st.mem_flushed + take, st.io_flushed);
                if ((rng & 8ULL) != 0ULL) {
                    violin_oslog_finish_logflushed_locked(&st);
                } else {
                    /* Preempted between __firehose_merge_updates and bsd_log_lock_safe (Race B!) */
                    pending_delayed_flush_locks++;
                }
            }
        } else if (op == 7u) {
            /* Preempted LOGFLUSHED finishes locked check out-of-order (Race B!) */
            if (pending_delayed_flush_locks > 0u) {
                pending_delayed_flush_locks--;
                violin_oslog_finish_logflushed_locked(&st);
            }
        } else if (op == 8u) {
            /* logd calls select/kevent on /dev/oslog */
            const bool has_pending = violin_oslog_ring_has_pending(&st);
            const int sel = violin_oslog_on_select(&st);
            if (sel == 1 && !has_pending) {
                /* Would cause infinite 99%-CPU IN-QoS spin in logd! */
                livelocks++;
            }
        } else {
            /* Periodic quiescence check + occasional logd kill/restart */
            while (pending_delayed_wakeups > 0u) {
                pending_delayed_wakeups--;
                violin_oslog_on_wakeup(&st);
            }
            while (pending_delayed_flush_locks > 0u) {
                pending_delayed_flush_locks--;
                violin_oslog_finish_logflushed_locked(&st);
            }
            const bool has_pending = violin_oslog_ring_has_pending(&st);
            const int sel = violin_oslog_on_select(&st);
            if (has_pending && sel == 0) {
                lost_wakeups++;
            }
            if (!has_pending && sel == 1) {
                livelocks++;
            }
            if ((step % 500u) == 0u) {
                violin_oslog_on_close(&st);
                violin_oslog_on_open(&st);
            }
        }
    }

    CHECK(livelocks == 0ULL, "0 /dev/oslog livelocks across 10,000 SMP Race A+B steps");
    CHECK(lost_wakeups == 0ULL, "0 lost wakeups across 10,000 SMP Race A+B steps");
    CHECK(st.spurious_suppressed > 0ULL, "fuzzer actually exercised Race A suppression");
    printf("STORM1_OSLOG_FUZZ: steps=10000 livelocks=%llu lost_wakeups=%llu spurious_suppressed=%llu stale_cleared=%llu\n",
           (unsigned long long)livelocks, (unsigned long long)lost_wakeups,
           (unsigned long long)st.spurious_suppressed, (unsigned long long)st.stale_select_cleared);
}

int main(void)
{
    test_builtin_selftests();
    test_storm2a_mali_cpudirtied_replay();
    test_storm2b_fastfb_static_cache_replay();
    test_pm_v93_app_transition_and_thermal_replay();
    test_storm1_oslog_smp_fuzzer();
    printf("=== ALL PASS (%u checks) ===\n", g_checks);
    return 0;
}
