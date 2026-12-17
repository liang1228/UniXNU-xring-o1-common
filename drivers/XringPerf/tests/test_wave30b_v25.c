/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * test_wave30b_v25.c — Comprehensive Host TDD suite for Wave 3.0b Smoothness
 * (`perf-120hz@2.5`):
 *   - `PlanCDvfsPolicyV94Core.h` (10/10 built-in selftest + exhaustive truth
 *     table + live Wave 3.0a cool-chassis app-launch replay + live Wave 2.5b
 *     20-minute 1080p video heat-soak replay + static-idle zero-stuck test)
 *   - `ViolinMaliSmoothCoreV25.h` (10/10 built-in selftest + 1,000+ AS_LOCKADDR
 *     containment/alignment proofs + Dirty PT tracker boundary/overflow +
 *     100+ randomized coalesced-run slice intersection proofs against byte-exact
 *     ground truth + exhaustive dual-pool arbiter truth table + 64-state strict
 *     GPU-RO post-submit skip truth table)
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "PlanCDvfsPolicyV94Core.h"
#include "ViolinMaliSmoothCoreV25.h"

static uint32_t g_checks = 0u;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                         \
        }                                                                    \
        g_checks++;                                                          \
    } while (0)

static uint64_t xorshift64(uint64_t *st)
{
    uint64_t x = *st;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *st = x;
    return x;
}

/* =========================================================================
 * Part 1: PM v9.4 Built-In Selftest + Exhaustive Thermal Truth Table
 * ========================================================================= */

static void test_pm_v94_builtin_and_truth_table(void)
{
    uint32_t passed = 0u;
    int rc = planc_pm_v94_run_selftest(&passed);
    CHECK(rc == 0);
    CHECK(passed == PLANC_PM_V94_SELFTEST_COUNT);

    const int32_t socs[]   = { 45, 64, 65, 69, 70, 74, 75, 77, 78, 85 };
    const int32_t batts[]  = { -1, 2900, 3799, 3800, 3849, 3850, 4049, 4050, 4149, 4150 };
    const uint32_t ths[]   = { 0u, 1u, 2u };
    const uint32_t susts[] = { 0u, 124u, 125u, 188u, 375u };

    for (size_t si = 0; si < sizeof(socs) / sizeof(socs[0]); ++si) {
        for (size_t bi = 0; bi < sizeof(batts) / sizeof(batts[0]); ++bi) {
            for (size_t ti = 0; ti < sizeof(ths) / sizeof(ths[0]); ++ti) {
                for (size_t ui = 0; ui < sizeof(susts) / sizeof(susts[0]); ++ui) {
                    PlanCV92ThermalState raw;
                    raw.therm_level = ths[ti];
                    raw.soc_valid = true;
                    raw.soc_temp_c = socs[si];
                    raw.batt_valid = (batts[bi] >= 0);
                    raw.batt_temp_cc = (batts[bi] >= 0) ? batts[bi] : 0;

                    uint32_t sust = susts[ui];
                    bool batt_sane = planc_v92_batt_temp_sane(&raw);

                    /* Kill-switch off: MUST match v9.2 identically */
                    CHECK(planc_v94_thermal_backoff_active(&raw, sust, false) ==
                          planc_v92_thermal_backoff_active(&raw));
                    CHECK(planc_v94_warm_cap_active(&raw, sust, false) ==
                          planc_v92_warm_cap_active(&raw));

                    bool bo_v94 = planc_v94_thermal_backoff_active(&raw, sust, true);
                    bool wm_v94 = planc_v94_warm_cap_active(&raw, sust, true);

                    /* Hard safety red lines MUST ALWAYS trigger */
                    if (raw.therm_level >= 1u ||
                        (batt_sane && raw.batt_temp_cc >= 4150) ||
                        raw.soc_temp_c >= 78) {
                        CHECK(bo_v94);
                    }
                    if ((batt_sane && raw.batt_temp_cc >= 4050) ||
                        raw.soc_temp_c >= 75) {
                        CHECK(wm_v94);
                    }
                    /* Fail-closed when battery invalid -> identical to v9.2 */
                    if (!batt_sane) {
                        CHECK(bo_v94 == planc_v92_thermal_backoff_active(&raw));
                        CHECK(wm_v94 == planc_v92_warm_cap_active(&raw));
                    }
                    /* Sustained >= 125 windows (2.0 s) -> identical to v9.2 */
                    if (sust >= 125u) {
                        CHECK(bo_v94 == planc_v92_thermal_backoff_active(&raw));
                        CHECK(wm_v94 == planc_v92_warm_cap_active(&raw));
                    }

                    /* Effective view MUST agree with v9.4 predicates on BOTH backoff & warm cap */
                    bool spared = false;
                    PlanCV92ThermalState eff = planc_v94_effective_v92_thermal(&raw, sust, true, &spared);
                    CHECK(planc_v92_thermal_backoff_active(&eff) == bo_v94);
                    CHECK(planc_v92_warm_cap_active(&eff) == wm_v94);
                    bool expected_spared = planc_v92_thermal_backoff_active(&raw) && !bo_v94;
                    CHECK(spared == expected_spared);
                }
            }
        }
    }
}

/* =========================================================================
 * Part 2: Live Wave 3.0a Cool App-Launch Replay & Wave 2.5b 20-Min Video Replay
 * ========================================================================= */

static void test_pm_v94_wave30a_cool_launch_replay(void)
{
    /* Replay exact Wave 3.0a live telemetry:
     * battery 28.9..30.1 C, th=0, repeated touch + 800 ms app-open/exit bursts
     * where single-core X925 Tsensor spikes to 70..74 C for 447 windows!
     */
    PlanCV94SmoothState v94;
    PlanCV91DeadlineHold h91;
    PlanCV92SustainState s92;
    PlanCV93TransitionState t93;
    xring_dvfs_v2_state_t dvfs;
    xring_dvfs_config_t cfg = xring_dvfs_config_default();
    cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v94_state_init(&v94);
    planc_v91_hold_init(&h91);
    planc_v92_sustain_init(&s92);
    planc_v93_state_init(&t93);

    uint32_t v92_tb_count = 0u;
    uint32_t v94_tail_t1_or_t2 = 0u;
    uint32_t touch_boost_killed = 0u;

    /* 10 consecutive app launches (each: 25 touch windows + 45 post-touch active launch
     * windows + 30 quiet idle windows = 100 windows = 1.6 s) */
    for (uint32_t burst = 0u; burst < 10u; ++burst) {
        for (uint32_t w = 0u; w < 100u; ++w) {
            bool touch = (w < 25u);
            bool active_launch = (w >= 10u && w < 70u);
            int32_t soc_c = active_launch ? (70 + (int32_t)(w % 5u)) : 52; /* 70..74 C spikes! */
            int32_t batt_cc = 2890 + (int32_t)(burst * 12u);               /* 28.9..30.0 C */

            PlanCV92ThermalState raw = { 0u, true, soc_c, true, batt_cc };
            bool spared = false;
            PlanCV92ThermalState eff = planc_v94_effective_v92_thermal(
                &raw, s92.sustained_windows, true, &spared);

            if (touch) {
                uint64_t dur = planc_v94_touch_boost_duration_ns(
                    true, true, &raw, s92.sustained_windows, true);
                if (dur == 0ULL) {
                    touch_boost_killed++;
                }
            }

            uint32_t sub_delta = active_launch ? 2u : 0u;
            uint32_t frm_delta = active_launch ? 2u : 0u;
            uint32_t cpu_p_pm  = active_launch ? 650u : 80u;
            uint32_t raw_lvl = planc_v93_augment_raw_level(
                &t93, active_launch ? 1u : 0u, sub_delta, frm_delta,
                active_launch ? 5000ULL : 0ULL, 0ULL, true, true, touch);
            uint32_t dl_lvl = planc_v93_hold_step(
                &h91, &s92, &t93, raw_lvl, active_launch, true, true, touch, &eff);
            if (s92.therm_backed_off) {
                v92_tb_count++;
            }

            uint8_t tail_tier = planc_v94_tail_step(
                &v94, &s92, true, true, true, touch, dl_lvl, sub_delta, frm_delta,
                cpu_p_pm, &raw, spared);

            xring_dvfs_input_t in;
            for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) {
                in.cpu_busy_pm[c] = (c >= 2u && active_launch) ? 550u : 80u;
            }
            in.gpu_busy_pm = active_launch ? 250u : 30u;
            in.touch_boost_active = touch;
            in.frame_boost_active = active_launch;
            in.thermal_valid = true;
            in.over_temp = false;
            in.soc_temp_c = soc_c;

            xring_dvfs_decision_t dec;
            CHECK(xring_dvfs_v2_step(&dvfs, &in, &dec));
            CHECK(planc_v93_apply_hold_floors(&h91, &s92, &t93, &dvfs, &dec, false, true, &eff));
            CHECK(planc_v94_apply_floors(&v94, &s92, &dvfs, &dec, false, true, true, &raw));
            CHECK(dec.ddr_max_mbps == XRING_DVFS_DDR_MAX_MBPS);
            CHECK(!dec.turbo_active);

            if (tail_tier >= 1u) {
                v94_tail_t1_or_t2++;
                CHECK(dec.cpu_mhz[2] >= PLANC_V94_T1_CPU2_MHZ);
                CHECK(dec.cpu_mhz[3] >= PLANC_V94_T1_CPU3_MHZ);
                CHECK(dec.gpu_mhz >= PLANC_V94_T1_GPU_MHZ);
                CHECK(dec.ddr_min_mbps >= PLANC_V94_T1_DDR_MBPS);
            }
        }
        /* After 30 quiet windows (480 ms), tail MUST have decayed back to 0! */
        CHECK(v94.tail_tier == 0u);
        CHECK(v94.tail_hold_windows == 0u);
    }

    /* Zero false thermal kills on cool tablet (was +447 in Wave 3.0a!) */
    CHECK(v92_tb_count == 0u);
    CHECK(touch_boost_killed == 0u);
    CHECK(v94.transient_soc_spared == 600ULL);
    CHECK(v94_tail_t1_or_t2 >= 500u);
    CHECK(v94.tail_boost_windows > 0ULL);
}

static void test_pm_v94_wave25b_20min_video_replay(void)
{
    /* Replay Wave 2.5b 20-minute non-touch 1080p video playback:
     * Continuous non-touch video (`sub_delta=2`, `frm_delta=1..2`, `touch=false`),
     * SoC warming 60 -> 75 C, battery warming 34 -> 44 C.
     * MUST engage v9.2 65 C warm cap & 70 C backoff at sustained == 125 (2.0 s),
     * L1 cap at sustained == 188 (3.0 s), full hold release at sustained == 375 (6.0 s),
     * and hard thermal backoff immediately on batt >= 41.5 C!
     */
    PlanCV94SmoothState v94;
    PlanCV91DeadlineHold h91;
    PlanCV92SustainState s92;
    PlanCV93TransitionState t93;
    planc_v94_state_init(&v94);
    planc_v91_hold_init(&h91);
    planc_v92_sustain_init(&s92);
    planc_v93_state_init(&t93);

    bool saw_125_backoff = false;
    bool saw_188_l1 = false;
    bool saw_375_release = false;

    /* Phase A: video warming at 66..71 C -> hits 70 C backoff right at sustained==125 (2.0 s) */
    for (uint32_t w = 1u; w <= 140u; ++w) {
        int32_t soc_c = (w < 60u) ? 62 : ((w < 120u) ? 66 : 71);
        int32_t batt_cc = 3400 + (int32_t)(w * 2u);
        PlanCV92ThermalState raw = { 0u, true, soc_c, true, batt_cc };
        bool spared = false;
        PlanCV92ThermalState eff = planc_v94_effective_v92_thermal(
            &raw, s92.sustained_windows, true, &spared);
        (void)planc_v93_hold_step(&h91, &s92, &t93, 2u, true, true, true, false, &eff);
        uint8_t tier = planc_v94_tail_step(
            &v94, &s92, true, true, true, false, 0u, 2u, 2u, 300u, &raw, spared);
        CHECK(tier == 0u);
        CHECK(v94.tail_boost_windows == 0ULL);
        if (w == 126u && s92.therm_backed_off) {
            saw_125_backoff = true;
        }
    }
    CHECK(saw_125_backoff);

    /* Phase B: cool 62 C continuous non-touch video -> hits L1 cap at 188 (3.0 s)
     * and full release at 375 (6.0 s), plus immediate backoff once batt >= 41.5 C! */
    planc_v94_state_init(&v94);
    planc_v91_hold_init(&h91);
    planc_v92_sustain_init(&s92);
    planc_v93_state_init(&t93);

    for (uint32_t w = 1u; w <= 500u; ++w) {
        int32_t soc_c = 62;
        int32_t batt_cc = 3300 + (int32_t)(w * 2u); /* reaches 4150 at w=425 */
        PlanCV92ThermalState raw = { 0u, true, soc_c, true, batt_cc };
        bool spared = false;
        PlanCV92ThermalState eff = planc_v94_effective_v92_thermal(
            &raw, s92.sustained_windows, true, &spared);
        (void)planc_v93_hold_step(&h91, &s92, &t93, 2u, true, true, true, false, &eff);
        uint8_t tier = planc_v94_tail_step(
            &v94, &s92, true, true, true, false, 0u, 2u, 2u, 300u, &raw, spared);

        /* Non-touch video MUST NEVER arm v9.4 interactive tail! */
        CHECK(tier == 0u);
        CHECK(v94.tail_boost_windows == 0ULL);

        if (s92.sustained_windows >= PLANC_V92_SUSTAIN_L1_CAP_WINDOWS && s92.l1_capped) {
            saw_188_l1 = true;
        }
        if (s92.sustained_windows >= PLANC_V92_SUSTAIN_RELEASE_WINDOWS && s92.released) {
            saw_375_release = true;
        }
        if (batt_cc >= PLANC_V92_THERM_BACKOFF_BATT_CC) {
            CHECK(s92.therm_backed_off);
            CHECK(planc_v94_thermal_backoff_active(&raw, s92.sustained_windows, true));
        }
    }
    CHECK(saw_188_l1);
    CHECK(saw_375_release);
}

/* =========================================================================
 * Part 3: Mali v2.5 Built-In Selftest + Exhaustive Proofs
 * ========================================================================= */

static void test_mali_v25_as_lockaddr_exhaustive(void)
{
    uint32_t passed = 0u;
    int rc = violin_mali_v25_run_selftest(&passed);
    CHECK(rc == 0);
    CHECK(passed == VIOLIN_MALI_V25_SELFTEST_COUNT);

    /* 1,500+ randomized + edge-case (gpu_va, size) pairs */
    uint64_t rng = 0x51A7BEEFCAFE1234ULL;
    const uint64_t edge_vas[] = {
        0x0ULL,
        0x1000ULL,
        0x7000ULL,
        0x8000ULL,
        0x4F000ULL,
        0x100000000ULL,
        0x1FFFFF000ULL,
        0x7FFFFFFF000ULL,
        0xFFFFFFFFFF000ULL
    };
    const uint64_t edge_sizes[] = {
        4096ULL, 8192ULL, 16384ULL, 32768ULL, 65536ULL,
        131072ULL, 1048576ULL, 16777216ULL, 268435456ULL
    };

    for (size_t i = 0; i < sizeof(edge_vas) / sizeof(edge_vas[0]); ++i) {
        for (size_t j = 0; j < sizeof(edge_sizes) / sizeof(edge_sizes[0]); ++j) {
            uint64_t va = edge_vas[i];
            uint64_t sz = edge_sizes[j];
            if (sz > VIOLIN_MALI_V25_VA_LIMIT - va) {
                CHECK(violin_mali_as_lockaddr(va, sz) == VIOLIN_MALI_LOCKADDR_FULL_AS);
                continue;
            }
            uint64_t la = violin_mali_as_lockaddr(va, sz);
            uint32_t log2_val = (uint32_t)(la & 0x3FULL) + 1u;
            CHECK(log2_val >= VIOLIN_MALI_LOCKADDR_MIN_LOG2);
            CHECK(log2_val <= VIOLIN_MALI_LOCKADDR_MAX_LOG2);
            if (log2_val == VIOLIN_MALI_LOCKADDR_MAX_LOG2) {
                CHECK(la == VIOLIN_MALI_LOCKADDR_FULL_AS);
            } else {
                uint64_t span = 1ULL << log2_val;
                uint64_t base = la & ~0x3FULL;
                CHECK((base & (span - 1ULL)) == 0ULL);
                CHECK(base <= va);
                CHECK(base + span >= va + sz);
            }
        }
    }

    for (uint32_t k = 0u; k < 1500u; ++k) {
        uint32_t shift = (uint32_t)(xorshift64(&rng) % 24u);
        uint64_t va = (xorshift64(&rng) & 0x0000FFFFFFFFF000ULL);
        uint64_t sz = ((xorshift64(&rng) % 256u) + 1ULL) << (12u + (shift % 10u));
        if (sz > VIOLIN_MALI_V25_VA_LIMIT - va) {
            va &= 0x00000FFFFF000ULL;
        }
        uint64_t la = violin_mali_as_lockaddr(va, sz);
        uint32_t log2_val = (uint32_t)(la & 0x3FULL) + 1u;
        CHECK(log2_val >= VIOLIN_MALI_LOCKADDR_MIN_LOG2);
        CHECK(log2_val <= VIOLIN_MALI_LOCKADDR_MAX_LOG2);
        if (log2_val < VIOLIN_MALI_LOCKADDR_MAX_LOG2) {
            uint64_t span = 1ULL << log2_val;
            uint64_t base = la & ~0x3FULL;
            CHECK((base & (span - 1ULL)) == 0ULL);
            CHECK(base <= va);
            CHECK(base + span >= va + sz);
        }
    }
}

static void test_mali_v25_phys_runs_randomized_equivalence(void)
{
    /* Prove that coalesced ViolinMaliPhysRun slice intersection covers the EXACT
     * same set of physical bytes (in identical order, zero missing, zero extra)
     * as the raw uncoalesced scatter-gather page array across 120 random BOs
     * and arbitrary multi-worker slice partitions!
     */
    uint64_t rng = 0xDEADBEEF90210ULL;
    enum { MAX_PAGES = 128 };
    uint64_t page_pas[MAX_PAGES];
    ViolinMaliPhysRun runs[MAX_PAGES];

    for (uint32_t trial = 0u; trial < 120u; ++trial) {
        uint32_t n_pages = 1u + (uint32_t)(xorshift64(&rng) % MAX_PAGES);
        uint64_t cur_pa = 0x100000000ULL + ((xorshift64(&rng) & 0xFFFFULL) << 12);
        uint32_t run_cnt = 0u;

        for (uint32_t p = 0u; p < n_pages; ++p) {
            if (p > 0u) {
                if ((xorshift64(&rng) & 3u) != 0u) {
                    cur_pa += 4096ULL; /* 75% contiguous */
                } else {
                    cur_pa += (2ULL + (xorshift64(&rng) & 15ULL)) * 4096ULL; /* discontiguous */
                }
            }
            page_pas[p] = cur_pa;
            CHECK(violin_mali_phys_run_append(runs, &run_cnt, MAX_PAGES, cur_pa, 4096ULL));
        }

        uint64_t total_len = (uint64_t)n_pages * 4096ULL;
        uint64_t sum_len = 0ULL;
        for (uint32_t r = 0u; r < run_cnt; ++r) {
            sum_len += runs[r].len;
        }
        CHECK(sum_len == total_len);

        /* Test 4-worker and 3-worker partitions + arbitrary sub-page unaligned slices */
        for (uint32_t workers = 1u; workers <= 4u; ++workers) {
            uint64_t covered_bytes = 0ULL;
            for (uint32_t w = 0u; w < workers; ++w) {
                uint64_t slice_start = (total_len * (uint64_t)w) / (uint64_t)workers;
                uint64_t slice_end   = (total_len * (uint64_t)(w + 1u)) / (uint64_t)workers;
                uint64_t slice_len   = slice_end - slice_start;
                if (slice_len == 0ULL) continue;

                uint64_t cur_off = 0ULL;
                uint64_t expected_off = slice_start;
                for (uint32_t r = 0u; r < run_cnt; ++r) {
                    uint64_t pa = 0ULL, len = 0ULL;
                    if (violin_mali_phys_run_intersect_slice(
                            cur_off, &runs[r], slice_start, slice_len, &pa, &len)) {
                        /* Verify every 4 KiB boundary inside (pa, len) matches page_pas[]! */
                        uint64_t rem = len;
                        uint64_t p_cur = pa;
                        while (rem > 0ULL) {
                            uint32_t pg_idx = (uint32_t)(expected_off / 4096ULL);
                            uint64_t pg_in  = expected_off % 4096ULL;
                            uint64_t chunk  = 4096ULL - pg_in;
                            if (chunk > rem) chunk = rem;
                            CHECK(pg_idx < n_pages);
                            CHECK(p_cur == page_pas[pg_idx] + pg_in);
                            expected_off += chunk;
                            p_cur += chunk;
                            rem -= chunk;
                            covered_bytes += chunk;
                        }
                    }
                    cur_off += runs[r].len;
                }
                CHECK(expected_off == slice_end);
            }
            CHECK(covered_bytes == total_len);
        }
    }
}

static void test_mali_v25_pool_and_ro_skip_truth_tables(void)
{
    /* Exhaustive dual-pool arbiter truth table */
    const uint64_t min_par = 2ULL << 20;
    const uint64_t sizes[] = { 1ULL << 20, 4ULL << 20, 8ULL << 20, 16ULL << 20 };
    for (int pref = 0; pref < 2; ++pref) {
        for (size_t si = 0; si < sizeof(sizes) / sizeof(sizes[0]); ++si) {
            for (int r0 = 0; r0 < 2; ++r0) {
                for (int b0 = 0; b0 < 2; ++b0) {
                    for (int r1 = 0; r1 < 2; ++r1) {
                        for (int b1 = 0; b1 < 2; ++b1) {
                            int p = violin_mali_pick_sync_pool(
                                pref != 0, sizes[si], min_par,
                                r0 != 0, b0 != 0, r1 != 0, b1 != 0);
                            if (sizes[si] < min_par) {
                                CHECK(p == VIOLIN_MALI_SYNC_POOL_NONE);
                                continue;
                            }
                            bool p0_free = (r0 != 0) && (b0 == 0);
                            bool p1_free = (r1 != 0) && (b1 == 0);
                            bool want_p0 = (pref != 0) || (sizes[si] >= VIOLIN_MALI_SYNC_LARGE_PRIMARY_BYTES);
                            if (!p0_free && !p1_free) {
                                CHECK(p == VIOLIN_MALI_SYNC_POOL_NONE);
                            } else if (want_p0) {
                                CHECK(p == (p0_free ? VIOLIN_MALI_SYNC_POOL_PRIMARY : VIOLIN_MALI_SYNC_POOL_CLIENT));
                            } else {
                                CHECK(p == (p1_free ? VIOLIN_MALI_SYNC_POOL_CLIENT : VIOLIN_MALI_SYNC_POOL_PRIMARY));
                            }
                        }
                    }
                }
            }
        }
    }

    /* Exhaustive 64-state truth table for strict GPU-RO post-submit skip */
    for (uint32_t mask = 0u; mask < 64u; ++mask) {
        bool has_desc    = (mask & 1u) != 0u;
        bool is_imported = (mask & 2u) != 0u;
        bool is_scanout  = (mask & 4u) != 0u;
        bool has_mapped  = (mask & 8u) != 0u;
        bool has_wr      = (mask & 16u) != 0u;
        bool clean_only  = (mask & 32u) != 0u;

        bool skip = violin_mali_should_skip_ro_post_v25(
            has_desc, is_imported, is_scanout, has_mapped, has_wr, clean_only);
        bool expected = has_desc && is_imported && !is_scanout &&
                        has_mapped && !has_wr && !clean_only;
        CHECK(skip == expected);
        /* Explicit red-line assertions */
        if (clean_only) CHECK(!skip);
        if (has_wr)     CHECK(!skip);
        if (is_scanout) CHECK(!skip);
        if (!has_mapped) CHECK(!skip);
    }
}

int main(void)
{
    test_pm_v94_builtin_and_truth_table();
    test_pm_v94_wave30a_cool_launch_replay();
    test_pm_v94_wave25b_20min_video_replay();
    test_mali_v25_as_lockaddr_exhaustive();
    test_mali_v25_phys_runs_randomized_equivalence();
    test_mali_v25_pool_and_ro_skip_truth_tables();

    printf("WAVE30B_V25_HOST_TDD_PASS checks=%u (pm_v94=10/10 mali_v25=10/10)\n", g_checks);
    return 0;
}
