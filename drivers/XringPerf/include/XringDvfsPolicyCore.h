/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringDvfsPolicyCore.h — Freestanding C11 XRING O1 (O81A) Closed-Loop 16 ms DVFS Policy Core
 *
 * Verified strictly against primary hardware sources and audit report:
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/04-power-management-audit.md (§2.1.3, §3.1, §3.2, §4.1, §5.2, §5.3)
 *   - outputs/sched-v02-topology-20261204/raw-shell-readout.txt (L39, L66, L93, L126, L141):
 *       Cluster 0 A520  (cpu 0-1, 10 OPPs): 334..1795 MHz
 *       Cluster 1 A725L (cpu 2-3, 10 OPPs): 418..1891 MHz
 *       Cluster 2 A725H (cpu 4-7, 16 OPPs): 691..3043 MHz
 *       Cluster 3 X925  (cpu 8-9, 10 non-turbo + 1 gated turbo): 1891..3398 MHz + opp-10 = 3590 MHz
 *   - references/violin-v-oss/xring-dts/O1/soc/xring_o1_l3_devfreq.dtsi (L24-68):
 *       L3 / DSU (10 OPPs): 239..1594 MHz
 *   - outputs/device-baseline-20261124/running-fdt.dts (L21968-22016):
 *       Mali Immortalis-G925 MC16 GPU (10 real OPPs): 209..1200 MHz
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/live-android-ro-snapshot.txt (L535):
 *       LPDDR5T (10 OPPs): 836, 1672, 2133, 2750, 3608, 4200, 5472, 6400, 8533, 9600 Mbps
 *   - UniXNU-sheng@1dea4c65 PR #167/#173 (CpuFreqProbe.cpp):
 *       16 ms closed-loop window, 1.25x headroom on busiest core per cluster, immediate upshift,
 *       4-window idle decay hysteresis, touch/frame boost capped strictly to non-turbo OPPs,
 *       thermally gated X925 turbo (>= 900 pm busy + thermal valid + < 85 C / 78 C resume),
 *       monotonic thermal derating (85/90/95 C), and DDR MAX never clamped below 9600 unless thermal cap.
 */
#ifndef XRING_DVFS_POLICY_CORE_H
#define XRING_DVFS_POLICY_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_DVFS_CPU_COUNT             10u
#define XRING_DVFS_CLUSTER_COUNT         4u
#define XRING_DVFS_WINDOW_MS             16u
#define XRING_DVFS_WINDOW_NS             16000000ULL
#define XRING_DVFS_DECAY_WINDOWS         4u
#define XRING_DVFS_BUSY_PM_MAX           1000u
#define XRING_DVFS_HISPEED_BUSY_PM       900u
#define XRING_DVFS_TURBO_BUSY_PM         900u
#define XRING_DVFS_HEADROOM_NUM          125u  /* 1.25x headroom */
#define XRING_DVFS_HEADROOM_DEN          100u

#define XRING_DVFS_TURBO_TRIP_C          85
#define XRING_DVFS_TURBO_RESUME_C        78
#define XRING_DVFS_DERATE_L1_C           85
#define XRING_DVFS_DERATE_L2_C           90
#define XRING_DVFS_DERATE_L3_C           95

#define XRING_OPP_CPU0_COUNT             10u
#define XRING_OPP_CPU1_COUNT             10u
#define XRING_OPP_CPU2_COUNT             16u
#define XRING_OPP_CPU3_NONTURBO_COUNT    10u
#define XRING_OPP_CPU3_TOTAL_COUNT       11u /* opp-0..9 non-turbo + opp-10 turbo (3590 MHz) */
#define XRING_OPP_CPU3_TURBO_IDX         10u
#define XRING_OPP_L3_COUNT               10u
#define XRING_OPP_GPU_COUNT              10u
#define XRING_OPP_DDR_COUNT              10u

#define XRING_DVFS_DDR_FLOOR_MBPS        836u
#define XRING_DVFS_DDR_MAX_MBPS          9600u
#define XRING_DVFS_DDR_THERM_L2_MBPS     6400u
#define XRING_DVFS_DDR_THERM_L3_MBPS     4200u

/* Exact O81A OPP tables (MHz for CPU/L3/GPU, Mbps for LPDDR5T) */
static inline const uint32_t *xring_dvfs_cpu0_opps(uint32_t *out_count)
{
    static const uint32_t k_cpu0[XRING_OPP_CPU0_COUNT] = {
        334u, 418u, 557u, 643u, 835u, 1037u, 1229u, 1411u, 1603u, 1795u
    };
    if (out_count != NULL) *out_count = XRING_OPP_CPU0_COUNT;
    return k_cpu0;
}

static inline const uint32_t *xring_dvfs_cpu1_opps(uint32_t *out_count)
{
    static const uint32_t k_cpu1[XRING_OPP_CPU1_COUNT] = {
        418u, 557u, 691u, 845u, 1018u, 1200u, 1363u, 1536u, 1718u, 1891u
    };
    if (out_count != NULL) *out_count = XRING_OPP_CPU1_COUNT;
    return k_cpu1;
}

static inline const uint32_t *xring_dvfs_cpu2_opps(uint32_t *out_count)
{
    static const uint32_t k_cpu2[XRING_OPP_CPU2_COUNT] = {
        691u, 816u, 941u, 1142u, 1344u, 1555u, 1728u, 1901u,
        2083u, 2237u, 2381u, 2544u, 2678u, 2813u, 2928u, 3043u
    };
    if (out_count != NULL) *out_count = XRING_OPP_CPU2_COUNT;
    return k_cpu2;
}

static inline const uint32_t *xring_dvfs_cpu3_opps(uint32_t *out_nonturbo_count, uint32_t *out_total_count)
{
    static const uint32_t k_cpu3[XRING_OPP_CPU3_TOTAL_COUNT] = {
        1891u, 2045u, 2198u, 2400u, 2592u, 2794u, 2976u, 3149u, 3264u, 3398u,
        3590u /* opp-10 gated turbo-mode */
    };
    if (out_nonturbo_count != NULL) *out_nonturbo_count = XRING_OPP_CPU3_NONTURBO_COUNT;
    if (out_total_count != NULL) *out_total_count = XRING_OPP_CPU3_TOTAL_COUNT;
    return k_cpu3;
}

static inline const uint32_t *xring_dvfs_l3_opps(uint32_t *out_count)
{
    static const uint32_t k_l3[XRING_OPP_L3_COUNT] = {
        239u, 334u, 418u, 595u, 768u, 941u, 1133u, 1286u, 1440u, 1594u
    };
    if (out_count != NULL) *out_count = XRING_OPP_L3_COUNT;
    return k_l3;
}

static inline const uint32_t *xring_dvfs_gpu_opps(uint32_t *out_count)
{
    static const uint32_t k_gpu[XRING_OPP_GPU_COUNT] = {
        209u, 279u, 334u, 442u, 557u, 672u, 806u, 960u, 1075u, 1200u
    };
    if (out_count != NULL) *out_count = XRING_OPP_GPU_COUNT;
    return k_gpu;
}

static inline const uint32_t *xring_dvfs_ddr_opps(uint32_t *out_count)
{
    static const uint32_t k_ddr[XRING_OPP_DDR_COUNT] = {
        836u, 1672u, 2133u, 2750u, 3608u, 4200u, 5472u, 6400u, 8533u, 9600u
    };
    if (out_count != NULL) *out_count = XRING_OPP_DDR_COUNT;
    return k_ddr;
}

static inline const uint32_t *xring_dvfs_cluster_opps(
    uint32_t cluster,
    uint32_t *out_nonturbo_count,
    uint32_t *out_total_count)
{
    switch (cluster) {
    case 0u: {
        uint32_t n = 0u;
        const uint32_t *t = xring_dvfs_cpu0_opps(&n);
        if (out_nonturbo_count != NULL) *out_nonturbo_count = n;
        if (out_total_count != NULL) *out_total_count = n;
        return t;
    }
    case 1u: {
        uint32_t n = 0u;
        const uint32_t *t = xring_dvfs_cpu1_opps(&n);
        if (out_nonturbo_count != NULL) *out_nonturbo_count = n;
        if (out_total_count != NULL) *out_total_count = n;
        return t;
    }
    case 2u: {
        uint32_t n = 0u;
        const uint32_t *t = xring_dvfs_cpu2_opps(&n);
        if (out_nonturbo_count != NULL) *out_nonturbo_count = n;
        if (out_total_count != NULL) *out_total_count = n;
        return t;
    }
    case 3u:
        return xring_dvfs_cpu3_opps(out_nonturbo_count, out_total_count);
    default:
        if (out_nonturbo_count != NULL) *out_nonturbo_count = 0u;
        if (out_total_count != NULL) *out_total_count = 0u;
        return NULL;
    }
}

typedef struct {
    bool     turbo_enabled;      /* Default false (red line #3 until thermal verified) */
    uint32_t decay_windows;      /* Default 4 (4 x 16 ms = 64 ms) */
    uint32_t frame_floor_pct;    /* Default 60 (% of non-turbo max during frame boost) */
    int32_t  turbo_trip_c;       /* Default 85 C */
    int32_t  turbo_resume_c;     /* Default 78 C */
} xring_dvfs_config_t;

typedef struct {
    uint32_t cpu_busy_pm[XRING_DVFS_CPU_COUNT]; /* 0..1000 per mille for cpu 0..9 */
    uint32_t gpu_busy_pm;                       /* 0..1000 per mille */
    bool     touch_boost_active;
    bool     frame_boost_active;
    bool     thermal_valid;
    bool     over_temp;
    int32_t  soc_temp_c;                        /* integer degC from XringTsensCore */
} xring_dvfs_input_t;

typedef struct {
    uint32_t cpu_mhz[XRING_DVFS_CLUSTER_COUNT];
    uint32_t cpu_idx[XRING_DVFS_CLUSTER_COUNT];
    uint32_t cluster_busy_pm[XRING_DVFS_CLUSTER_COUNT];
    uint32_t l3_mhz;
    uint32_t gpu_mhz;
    uint32_t ddr_min_mbps;
    uint32_t ddr_max_mbps;
    uint32_t thermal_cap_pct;
    bool     turbo_admitted;
    bool     turbo_active;
    bool     ddr_thermal_cap_active;
} xring_dvfs_decision_t;

typedef struct {
    xring_dvfs_config_t cfg;
    uint32_t cpu_idx[XRING_DVFS_CLUSTER_COUNT];
    uint32_t cpu_down_win[XRING_DVFS_CLUSTER_COUNT];
    uint32_t l3_idx;
    uint32_t l3_down_win;
    uint32_t gpu_idx;
    uint32_t gpu_down_win;
    uint32_t ddr_min_idx;
    uint32_t ddr_down_win;
    bool     turbo_thermal_latched;
    uint32_t windows_elapsed;
} xring_dvfs_state_t;

static inline xring_dvfs_config_t xring_dvfs_config_default(void)
{
    xring_dvfs_config_t c;
    c.turbo_enabled   = false;
    c.decay_windows   = XRING_DVFS_DECAY_WINDOWS;
    c.frame_floor_pct = 60u;
    c.turbo_trip_c    = XRING_DVFS_TURBO_TRIP_C;
    c.turbo_resume_c  = XRING_DVFS_TURBO_RESUME_C;
    return c;
}

static inline void xring_dvfs_init(xring_dvfs_state_t *st, const xring_dvfs_config_t *cfg)
{
    if (st == NULL) {
        return;
    }
    st->cfg = (cfg != NULL) ? *cfg : xring_dvfs_config_default();
    if (st->cfg.decay_windows == 0u) {
        st->cfg.decay_windows = XRING_DVFS_DECAY_WINDOWS;
    }
    if (st->cfg.frame_floor_pct > 100u) {
        st->cfg.frame_floor_pct = 100u;
    }
    if (st->cfg.turbo_resume_c >= st->cfg.turbo_trip_c) {
        st->cfg.turbo_resume_c = st->cfg.turbo_trip_c - 1;
    }
    for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
        st->cpu_idx[c] = 0u;
        st->cpu_down_win[c] = 0u;
    }
    st->l3_idx = 0u;
    st->l3_down_win = 0u;
    st->gpu_idx = 0u;
    st->gpu_down_win = 0u;
    st->ddr_min_idx = 0u;
    st->ddr_down_win = 0u;
    st->turbo_thermal_latched = false;
    st->windows_elapsed = 0u;
}

/*
 * Monotonic thermal derating percentage (50..100% of non-turbo max):
 *   < 85 C : 100% (or 75% if over_temp flag set)
 *   85..90 : linear 90% -> 75%
 *   90..95 : linear 75% -> 50%
 *   >= 95  : 50%
 */
static inline uint32_t xring_dvfs_thermal_cap_pct(
    bool thermal_valid,
    int32_t soc_temp_c,
    bool over_temp)
{
    if (!thermal_valid) {
        return over_temp ? 75u : 100u;
    }
    uint32_t pct = 100u;
    if (soc_temp_c >= XRING_DVFS_DERATE_L3_C) {
        pct = 50u;
    } else if (soc_temp_c >= XRING_DVFS_DERATE_L2_C) {
        uint32_t dt = (uint32_t)(soc_temp_c - XRING_DVFS_DERATE_L2_C);
        pct = 75u - (dt * 25u) / 5u;
    } else if (soc_temp_c >= XRING_DVFS_DERATE_L1_C) {
        uint32_t dt = (uint32_t)(soc_temp_c - XRING_DVFS_DERATE_L1_C);
        pct = 90u - (dt * 15u) / 5u;
    }
    if (over_temp && pct > 75u) {
        pct = 75u;
    }
    return pct;
}

/* Lowest OPP index in table[0..count-1] whose frequency >= target_freq. */
static inline uint32_t xring_dvfs_pick_opp_ge(const uint32_t *table, uint32_t count, uint32_t target_freq)
{
    if (table == NULL || count == 0u) {
        return 0u;
    }
    uint32_t idx = 0u;
    while (idx + 1u < count && table[idx] < target_freq) {
        idx++;
    }
    return idx;
}

/* Highest OPP index in table[0..count-1] whose frequency <= cap_freq (clamped to >= 0). */
static inline uint32_t xring_dvfs_pick_opp_le(const uint32_t *table, uint32_t count, uint32_t cap_freq)
{
    if (table == NULL || count == 0u) {
        return 0u;
    }
    uint32_t idx = count - 1u;
    while (idx > 0u && table[idx] > cap_freq) {
        idx--;
    }
    return idx;
}

/* Hysteresis transition helper: immediate upshift, immediate ceiling enforcement, 4-window decay down. */
static inline void xring_dvfs_apply_hysteresis(
    uint32_t *cur_idx,
    uint32_t *down_win,
    uint32_t want_idx,
    uint32_t hard_cap_idx,
    uint32_t decay_windows)
{
    if (want_idx > hard_cap_idx) {
        want_idx = hard_cap_idx;
    }
    if (want_idx > *cur_idx) {
        /* Immediate upshift */
        *cur_idx = want_idx;
        *down_win = 0u;
    } else if (*cur_idx > hard_cap_idx) {
        /* Immediate thermal / turbo revocation drop — zero lag */
        *cur_idx = hard_cap_idx;
        *down_win = 0u;
    } else if (want_idx < *cur_idx) {
        (*down_win)++;
        if (*down_win >= decay_windows) {
            *cur_idx = want_idx;
            *down_win = 0u;
        }
    } else {
        *down_win = 0u;
    }
}

/* Check invariants on any emitted DVFS decision (zero hardware writes). */
static inline bool xring_dvfs_decision_check_invariants(const xring_dvfs_decision_t *dec)
{
    if (dec == NULL) {
        return false;
    }
    for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
        uint32_t nt = 0u, tot = 0u;
        const uint32_t *opps = xring_dvfs_cluster_opps(c, &nt, &tot);
        if (opps == NULL || dec->cpu_idx[c] >= tot) {
            return false;
        }
        if (dec->cpu_mhz[c] != opps[dec->cpu_idx[c]]) {
            return false;
        }
        if (c < 3u && dec->cpu_idx[c] >= nt) {
            return false;
        }
        if (c == 3u && dec->cpu_idx[3] == XRING_OPP_CPU3_TURBO_IDX) {
            if (!dec->turbo_admitted || !dec->turbo_active) {
                return false;
            }
        }
    }
    if (dec->turbo_active && !dec->turbo_admitted) {
        return false;
    }
    if (dec->l3_mhz < 239u || dec->l3_mhz > 1594u) {
        return false;
    }
    if (dec->gpu_mhz < 209u || dec->gpu_mhz > 1200u) {
        return false;
    }
    if (dec->ddr_min_mbps < XRING_DVFS_DDR_FLOOR_MBPS || dec->ddr_min_mbps > XRING_DVFS_DDR_MAX_MBPS) {
        return false;
    }
    if (dec->ddr_max_mbps < dec->ddr_min_mbps || dec->ddr_max_mbps > XRING_DVFS_DDR_MAX_MBPS) {
        return false;
    }
    /* HARD INVARIANT: DDR MAX is NEVER clamped below 9600 unless thermal cap is active! */
    if (!dec->ddr_thermal_cap_active && dec->ddr_max_mbps != XRING_DVFS_DDR_MAX_MBPS) {
        return false;
    }
    if (dec->thermal_cap_pct < 50u || dec->thermal_cap_pct > 100u) {
        return false;
    }
    return true;
}

/* Execute one 16 ms closed-loop DVFS policy step across CPU0..3, L3, GPU, and LPDDR5T. */
static inline bool xring_dvfs_step(
    xring_dvfs_state_t *st,
    const xring_dvfs_input_t *in,
    xring_dvfs_decision_t *out)
{
    if (st == NULL || in == NULL || out == NULL) {
        return false;
    }
    static const uint8_t k_cluster_first[XRING_DVFS_CLUSTER_COUNT] = { 0u, 2u, 4u, 8u };
    static const uint8_t k_cluster_count[XRING_DVFS_CLUSTER_COUNT] = { 2u, 2u, 4u, 2u };

    uint32_t sum_cpu_busy = 0u;
    uint32_t cluster_busy[XRING_DVFS_CLUSTER_COUNT] = { 0u, 0u, 0u, 0u };
    for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
        uint32_t max_b = 0u;
        for (uint32_t i = 0u; i < k_cluster_count[c]; ++i) {
            uint32_t b = in->cpu_busy_pm[k_cluster_first[c] + i];
            if (b > XRING_DVFS_BUSY_PM_MAX) {
                b = XRING_DVFS_BUSY_PM_MAX;
            }
            sum_cpu_busy += b;
            if (b > max_b) {
                max_b = b;
            }
        }
        cluster_busy[c] = max_b;
        out->cluster_busy_pm[c] = max_b;
    }

    uint32_t gpu_busy = in->gpu_busy_pm;
    if (gpu_busy > XRING_DVFS_BUSY_PM_MAX) {
        gpu_busy = XRING_DVFS_BUSY_PM_MAX;
    }

    /* Update turbo thermal hysteresis latch (trip >= 85 C, resume <= 78 C, deny if thermal invalid) */
    if (!in->thermal_valid || in->over_temp || in->soc_temp_c >= st->cfg.turbo_trip_c) {
        st->turbo_thermal_latched = true;
    } else if (st->turbo_thermal_latched && in->soc_temp_c <= st->cfg.turbo_resume_c) {
        st->turbo_thermal_latched = false;
    }

    const uint32_t cap_pct = xring_dvfs_thermal_cap_pct(in->thermal_valid, in->soc_temp_c, in->over_temp);
    out->thermal_cap_pct = cap_pct;

    const bool turbo_admitted = st->cfg.turbo_enabled &&
                                in->thermal_valid &&
                                !in->over_temp &&
                                !st->turbo_thermal_latched &&
                                (cap_pct == 100u);
    out->turbo_admitted = turbo_admitted;

    /* 1. 4-Cluster CPU DVFS */
    for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
        uint32_t nt_cnt = 0u, tot_cnt = 0u;
        const uint32_t *opps = xring_dvfs_cluster_opps(c, &nt_cnt, &tot_cnt);
        const uint32_t nt_max_idx = nt_cnt - 1u;
        const uint32_t cur_mhz = opps[st->cpu_idx[c]];

        /* Compute load-driven target with 1.25x headroom on busiest core */
        uint32_t want = nt_max_idx;
        if (cluster_busy[c] < XRING_DVFS_HISPEED_BUSY_PM) {
            uint32_t need = (uint32_t)(((uint64_t)cur_mhz * (uint64_t)cluster_busy[c] *
                                        (uint64_t)XRING_DVFS_HEADROOM_NUM) /
                                       ((uint64_t)XRING_DVFS_BUSY_PM_MAX * (uint64_t)XRING_DVFS_HEADROOM_DEN));
            want = xring_dvfs_pick_opp_ge(opps, nt_cnt, need);
        }

        /* Frame boost: floor >= frame_floor_pct% of non-turbo max (never turbo) */
        if (in->frame_boost_active) {
            uint32_t frame_mhz = (uint32_t)(((uint64_t)opps[nt_max_idx] * (uint64_t)st->cfg.frame_floor_pct) / 100ULL);
            uint32_t frame_idx = xring_dvfs_pick_opp_ge(opps, nt_cnt, frame_mhz);
            if (frame_idx > want) {
                want = frame_idx;
            }
        }

        /* Touch boost: strictly capped to non-turbo OPPs (NEVER unlocks X925 3590 MHz turbo) */
        if (in->touch_boost_active) {
            if (c >= 1u) {
                want = nt_max_idx;
            } else {
                uint32_t e_boost_mhz = (uint32_t)(((uint64_t)opps[nt_max_idx] * 70ULL) / 100ULL);
                uint32_t e_idx = xring_dvfs_pick_opp_ge(opps, nt_cnt, e_boost_mhz);
                if (e_idx > want) {
                    want = e_idx;
                }
            }
        }

        /* Compute hard thermal ceiling index */
        uint32_t hard_cap_idx = nt_max_idx;
        if (cap_pct < 100u) {
            uint32_t cap_mhz = (uint32_t)(((uint64_t)opps[nt_max_idx] * (uint64_t)cap_pct) / 100ULL);
            hard_cap_idx = xring_dvfs_pick_opp_le(opps, nt_cnt, cap_mhz);
        }

        /* X925 opp-10 (3590 MHz) gated turbo: requires >= 900 pm busy + thermal admitted */
        if (c == 3u && turbo_admitted && cluster_busy[3] >= XRING_DVFS_TURBO_BUSY_PM) {
            hard_cap_idx = XRING_OPP_CPU3_TURBO_IDX;
            want = XRING_OPP_CPU3_TURBO_IDX;
        }

        xring_dvfs_apply_hysteresis(&st->cpu_idx[c], &st->cpu_down_win[c],
                                    want, hard_cap_idx, st->cfg.decay_windows);
        out->cpu_idx[c] = st->cpu_idx[c];
        out->cpu_mhz[c] = opps[st->cpu_idx[c]];
    }
    out->turbo_active = (st->cpu_idx[3] == XRING_OPP_CPU3_TURBO_IDX);

    /* 2. L3 / DSU DVFS (239..1594 MHz) */
    {
        uint32_t l3_cnt = 0u;
        const uint32_t *l3_opps = xring_dvfs_l3_opps(&l3_cnt);
        uint32_t peak_cpu_busy = 0u;
        for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
            if (cluster_busy[c] > peak_cpu_busy) {
                peak_cpu_busy = cluster_busy[c];
            }
        }
        uint32_t want_l3 = 0u;
        if (peak_cpu_busy >= XRING_DVFS_HISPEED_BUSY_PM || in->touch_boost_active) {
            want_l3 = l3_cnt - 1u;
        } else {
            uint32_t need_l3 = (uint32_t)(((uint64_t)l3_opps[st->l3_idx] * (uint64_t)peak_cpu_busy *
                                           (uint64_t)XRING_DVFS_HEADROOM_NUM) /
                                          ((uint64_t)XRING_DVFS_BUSY_PM_MAX * (uint64_t)XRING_DVFS_HEADROOM_DEN));
            /* Also lift proportional to sum load across clusters */
            uint32_t prop_l3 = (uint32_t)(((uint64_t)l3_opps[l3_cnt - 1u] * (uint64_t)peak_cpu_busy) /
                                          (uint64_t)XRING_DVFS_BUSY_PM_MAX);
            if (prop_l3 > need_l3) {
                need_l3 = prop_l3;
            }
            want_l3 = xring_dvfs_pick_opp_ge(l3_opps, l3_cnt, need_l3);
        }
        if (in->frame_boost_active) {
            uint32_t fl_mhz = (uint32_t)(((uint64_t)l3_opps[l3_cnt - 1u] * (uint64_t)st->cfg.frame_floor_pct) / 100ULL);
            uint32_t fl_idx = xring_dvfs_pick_opp_ge(l3_opps, l3_cnt, fl_mhz);
            if (fl_idx > want_l3) want_l3 = fl_idx;
        }
        uint32_t l3_cap_idx = l3_cnt - 1u;
        if (cap_pct < 100u) {
            uint32_t cap_mhz = (uint32_t)(((uint64_t)l3_opps[l3_cnt - 1u] * (uint64_t)cap_pct) / 100ULL);
            l3_cap_idx = xring_dvfs_pick_opp_le(l3_opps, l3_cnt, cap_mhz);
        }
        xring_dvfs_apply_hysteresis(&st->l3_idx, &st->l3_down_win, want_l3, l3_cap_idx, st->cfg.decay_windows);
        out->l3_mhz = l3_opps[st->l3_idx];
    }

    /* 3. Mali G925 GPU DVFS (209..1200 MHz) */
    {
        uint32_t gpu_cnt = 0u;
        const uint32_t *gpu_opps = xring_dvfs_gpu_opps(&gpu_cnt);
        uint32_t want_gpu = 0u;
        if (gpu_busy >= XRING_DVFS_HISPEED_BUSY_PM) {
            want_gpu = gpu_cnt - 1u;
        } else {
            uint32_t need_gpu = (uint32_t)(((uint64_t)gpu_opps[st->gpu_idx] * (uint64_t)gpu_busy *
                                            (uint64_t)XRING_DVFS_HEADROOM_NUM) /
                                           ((uint64_t)XRING_DVFS_BUSY_PM_MAX * (uint64_t)XRING_DVFS_HEADROOM_DEN));
            want_gpu = xring_dvfs_pick_opp_ge(gpu_opps, gpu_cnt, need_gpu);
        }
        if (in->frame_boost_active) {
            uint32_t frame_gpu_idx = xring_dvfs_pick_opp_ge(gpu_opps, gpu_cnt, 442u);
            if (frame_gpu_idx > want_gpu) want_gpu = frame_gpu_idx;
        }
        uint32_t gpu_cap_idx = gpu_cnt - 1u;
        if (cap_pct < 100u) {
            uint32_t cap_mhz = (uint32_t)(((uint64_t)gpu_opps[gpu_cnt - 1u] * (uint64_t)cap_pct) / 100ULL);
            gpu_cap_idx = xring_dvfs_pick_opp_le(gpu_opps, gpu_cnt, cap_mhz);
        }
        xring_dvfs_apply_hysteresis(&st->gpu_idx, &st->gpu_down_win, want_gpu, gpu_cap_idx, st->cfg.decay_windows);
        out->gpu_mhz = gpu_opps[st->gpu_idx];
    }

    /* 4. LPDDR5T DVFS (836..9600 Mbps): dynamic MIN vote, MAX stays 9600 unless thermal cap! */
    {
        uint32_t ddr_cnt = 0u;
        const uint32_t *ddr_opps = xring_dvfs_ddr_opps(&ddr_cnt);
        bool ddr_therm_cap = false;
        uint32_t ddr_max_mbps = XRING_DVFS_DDR_MAX_MBPS;

        if (in->thermal_valid && in->soc_temp_c >= XRING_DVFS_DERATE_L3_C) {
            ddr_therm_cap = true;
            ddr_max_mbps = XRING_DVFS_DDR_THERM_L3_MBPS; /* 4200 Mbps */
        } else if ((in->thermal_valid && in->soc_temp_c >= XRING_DVFS_DERATE_L2_C) || in->over_temp) {
            ddr_therm_cap = true;
            ddr_max_mbps = XRING_DVFS_DDR_THERM_L2_MBPS; /* 6400 Mbps */
        }

        uint32_t want_ddr = 0u; /* idle floor = 836 Mbps */
        if (gpu_busy >= 750u || cluster_busy[3] >= 800u || sum_cpu_busy >= 4000u) {
            want_ddr = ddr_cnt - 1u; /* 9600 Mbps */
        } else if (gpu_busy >= 500u || cluster_busy[3] >= 500u || cluster_busy[2] >= 700u ||
                   sum_cpu_busy >= 2500u || in->touch_boost_active) {
            want_ddr = xring_dvfs_pick_opp_ge(ddr_opps, ddr_cnt, 6400u);
        } else if (in->frame_boost_active || gpu_busy >= 250u || cluster_busy[2] >= 400u ||
                   cluster_busy[1] >= 500u || sum_cpu_busy >= 1200u) {
            want_ddr = xring_dvfs_pick_opp_ge(ddr_opps, ddr_cnt, 4200u);
        } else if (gpu_busy >= 100u || cluster_busy[0] >= 500u || cluster_busy[1] >= 250u ||
                   cluster_busy[2] >= 150u || cluster_busy[3] >= 150u || sum_cpu_busy >= 500u) {
            want_ddr = xring_dvfs_pick_opp_ge(ddr_opps, ddr_cnt, 2133u);
        }

        uint32_t ddr_cap_idx = xring_dvfs_pick_opp_le(ddr_opps, ddr_cnt, ddr_max_mbps);
        xring_dvfs_apply_hysteresis(&st->ddr_min_idx, &st->ddr_down_win, want_ddr, ddr_cap_idx, st->cfg.decay_windows);

        out->ddr_thermal_cap_active = ddr_therm_cap;
        out->ddr_max_mbps = ddr_max_mbps;
        out->ddr_min_mbps = ddr_opps[st->ddr_min_idx];
    }

    st->windows_elapsed++;
    return xring_dvfs_decision_check_invariants(out);
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_DVFS_POLICY_CORE_H */
