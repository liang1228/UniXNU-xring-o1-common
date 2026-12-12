/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringThermalLevelCore.h — Freestanding C11 XRING O1 Multi-Source Thermal Fusion &
 * Safe IOPMrootDomain Warning Core (aligned with UniXNU-sheng PR #171).
 *
 * Verified strictly against primary sources and audit report:
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/04-power-management-audit.md (§3.2, §4.1, §5.3)
 *   - UniXNU-sheng PR #171 ThermalLevel.h (L39-142, L230-377) & ThermalLevel.cpp (L69-141):
 *       * OSThermalPressureLevel: Nominal(0), Moderate(1), Heavy(2), Trapping(3), Sleeping(4)
 *       * Multi-source fusion: SoC Tsensor domains + battery temp (42/45/48 C, critical 52 C)
 *       * Hysteresis trip points (SoC 90/95/108 C hyst 2 C; GPU 85/90/110 C hyst 1 C;
 *         Other 85/92/105 C hyst 2 C; Battery 42/45/48 C hyst 1.5 C)
 *       * 3-second sustained critical glitch filter before Sleeping (SoC >= 108 C / resume < 105 C,
 *         Battery >= 52 C / resume < 50 C)
 *       * Safe IOPMrootDomain warning mapping:
 *           Nominal/Moderate/Heavy -> 0   (silent mTPL + DVFS derating, NO ThermalTrap popup)
 *           Trapping               -> 100 (kIOPMThermalLevelWarning)
 *           Sleeping               -> 110 (kIOPMThermalLevelTrap + one-shot kIOPMOverTemp)
 *       * 10-second clear hold before dropping IOPM warning back to 0
 *       * AppleSMCSensorDispatcher wire key 'mTPL' (0x6D54504C), 15 slots
 */
#ifndef XRING_THERMAL_LEVEL_CORE_H
#define XRING_THERMAL_LEVEL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringTsensCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* OSThermalPressureLevel (0..4) */
enum {
    XRING_THERMAL_LEVEL_NOMINAL  = 0u,
    XRING_THERMAL_LEVEL_MODERATE = 1u,
    XRING_THERMAL_LEVEL_HEAVY    = 2u,
    XRING_THERMAL_LEVEL_TRAPPING = 3u,
    XRING_THERMAL_LEVEL_SLEEPING = 4u,
    XRING_THERMAL_LEVEL_COUNT    = 5u
};

/* AppleSMCSensorDispatcher wire constants (ThermalLevel.h) */
enum {
    XRING_SMC_THERMAL_SEL_COUNT    = 0u,
    XRING_SMC_THERMAL_SEL_KEYS     = 1u,
    XRING_SMC_THERMAL_SEL_VALUES   = 2u,
    XRING_SMC_THERMAL_SEL_WRITE    = 3u,
    XRING_SMC_THERMAL_SELECTORS    = 4u,
    XRING_SMC_THERMAL_SLOTS        = 15u,
    XRING_SMC_THERMAL_ARRAY_BYTES  = 60u,
    XRING_SMC_THERMAL_KEY_COUNT    = 1u
};
#define XRING_SMC_KEY_MTPL                 0x6D54504Cu /* 'mTPL' */

/* IOPMrootDomain kIOPMThermalLevel* warning values */
enum {
    XRING_IOPM_THERMAL_NORMAL  = 0u,
    XRING_IOPM_THERMAL_WARNING = 100u,
    XRING_IOPM_THERMAL_TRAP    = 110u
};

/* Multi-source indices */
enum {
    XRING_THERMAL_SRC_SOC   = 0u,
    XRING_THERMAL_SRC_GPU   = 1u,
    XRING_THERMAL_SRC_OTHER = 2u,
    XRING_THERMAL_SRC_BATT  = 3u,
    XRING_THERMAL_SRC_COUNT = 4u,
    XRING_THERMAL_TRIPS     = 3u
};

#define XRING_THERMAL_NONE                 (-2147483647 - 1) /* INT32_MIN */
#define XRING_THERMAL_STALE_ROUNDS         3u

#define XRING_THERMAL_SOC_CRIT_MC          108000
#define XRING_THERMAL_SOC_CRIT_RESUME_MC   105000
#define XRING_THERMAL_BATT_CRIT_MC         52000
#define XRING_THERMAL_BATT_CRIT_RESUME_MC  50000

#define XRING_THERMAL_BATT_MIN_CENTI_C     (-4000) /* -40.00 C */
#define XRING_THERMAL_BATT_MAX_CENTI_C     (9000)  /* +90.00 C */

#define XRING_THERMAL_CRIT_HOLD_NS         3000000000ULL  /* 3 s sustained critical filter */
#define XRING_THERMAL_IOPM_CLEAR_HOLD_NS   10000000000ULL /* 10 s IOPM warning clear hold */

typedef struct {
    int32_t mc;
    int32_t hysteresis_mc;
} xring_thermal_trip_t;

typedef struct {
    int32_t  soc_max_c;        /* degC or XRING_TSENS_TEMP_INVALID */
    int32_t  gpu_max_c;        /* degC or XRING_TSENS_TEMP_INVALID */
    int32_t  other_max_c;      /* max(media, npu, peri) degC or XRING_TSENS_TEMP_INVALID */
    bool     soc_sampled;
    uint32_t soc_sample_count; /* monotonic counter for stale detection */
    bool     batt_valid;
    int32_t  batt_centi_c;     /* 0.01 degC from XringBatteryCore (e.g. 4200 = 42.00 C) */
    uint64_t now_ns;           /* monotonic timestamp in nanoseconds */
} xring_thermal_input_t;

typedef struct {
    uint8_t  crossed[XRING_THERMAL_SRC_COUNT];
    int32_t  reading_mc[XRING_THERMAL_SRC_COUNT];
    uint8_t  level;
    uint8_t  highest;
    uint32_t rounds;
    uint32_t changes;
    uint32_t last_samples;
    uint32_t same_samples;
    uint32_t stale_rounds;
    bool     crit_active;
    bool     sleeping;
    uint64_t crit_since_ns;
} xring_thermal_level_state_t;

typedef struct {
    int32_t  notified_val;     /* -1 = never notified, else 0 / 100 / 110 */
    bool     clear_pending;
    uint64_t clear_since_ns;
    bool     overtemp_sent;
} xring_thermal_iopm_state_t;

typedef struct {
    uint32_t raw_iopm_val;
    uint32_t effective_iopm_val;
    bool     should_notify_warning;
    bool     should_notify_overtemp;
} xring_thermal_iopm_action_t;

static inline const char *xring_thermal_level_name(uint32_t level)
{
    static const char *const k_names[XRING_THERMAL_LEVEL_COUNT] = {
        "nominal", "moderate", "heavy", "trapping", "sleeping"
    };
    return (level < XRING_THERMAL_LEVEL_COUNT) ? k_names[level] : "?";
}

static inline const xring_thermal_trip_t *xring_thermal_trips_for_src(uint32_t src)
{
    static const xring_thermal_trip_t k_soc_trips[XRING_THERMAL_TRIPS] = {
        { 90000, 2000 }, { 95000, 2000 }, { 108000, 2000 }
    };
    static const xring_thermal_trip_t k_gpu_trips[XRING_THERMAL_TRIPS] = {
        { 85000, 1000 }, { 90000, 1000 }, { 110000, 1000 }
    };
    static const xring_thermal_trip_t k_other_trips[XRING_THERMAL_TRIPS] = {
        { 85000, 2000 }, { 92000, 2000 }, { 105000, 2000 }
    };
    static const xring_thermal_trip_t k_batt_trips[XRING_THERMAL_TRIPS] = {
        { 42000, 1500 }, { 45000, 1500 }, { 48000, 1500 }
    };
    switch (src) {
    case XRING_THERMAL_SRC_SOC:   return k_soc_trips;
    case XRING_THERMAL_SRC_GPU:   return k_gpu_trips;
    case XRING_THERMAL_SRC_OTHER: return k_other_trips;
    case XRING_THERMAL_SRC_BATT:  return k_batt_trips;
    default:                      return k_soc_trips;
    }
}

static inline int32_t xring_thermal_deg_c_to_mc(int32_t temp_c)
{
    if (temp_c == XRING_TSENS_TEMP_INVALID || !xring_tsens_temp_is_plausible(temp_c)) {
        return XRING_THERMAL_NONE;
    }
    return temp_c * 1000;
}

static inline int32_t xring_thermal_batt_centi_c_to_mc(bool valid, int32_t batt_centi_c)
{
    if (!valid) {
        return XRING_THERMAL_NONE;
    }
    if (batt_centi_c < XRING_THERMAL_BATT_MIN_CENTI_C ||
        batt_centi_c > XRING_THERMAL_BATT_MAX_CENTI_C) {
        return XRING_THERMAL_NONE;
    }
    return batt_centi_c * 10;
}

/* Build a multi-source thermal input directly from an XringTsensCore snapshot + battery temp. */
static inline void xring_thermal_input_from_tsens(
    const xring_tsens_snapshot_t *ts,
    uint32_t sample_count,
    bool batt_valid,
    int32_t batt_centi_c,
    uint64_t now_ns,
    xring_thermal_input_t *out)
{
    if (out == NULL) {
        return;
    }
    out->soc_max_c = XRING_TSENS_TEMP_INVALID;
    out->gpu_max_c = XRING_TSENS_TEMP_INVALID;
    out->other_max_c = XRING_TSENS_TEMP_INVALID;
    out->soc_sampled = false;
    out->soc_sample_count = sample_count;
    out->batt_valid = batt_valid;
    out->batt_centi_c = batt_centi_c;
    out->now_ns = now_ns;

    if (ts != NULL && ts->valid_count > 0u) {
        out->soc_sampled = true;
        out->soc_max_c = ts->soc_max_c;
        out->gpu_max_c = ts->gpu_max_c;
        int32_t other = XRING_TSENS_TEMP_INVALID;
        const int32_t cands[3] = { ts->media_max_c, ts->npu_max_c, ts->peri_c };
        for (uint32_t i = 0u; i < 3u; ++i) {
            if (cands[i] != XRING_TSENS_TEMP_INVALID &&
                (other == XRING_TSENS_TEMP_INVALID || cands[i] > other)) {
                other = cands[i];
            }
        }
        out->other_max_c = other;
    }
}

static inline uint32_t xring_thermal_eval_trips(
    uint32_t prev_crossed,
    int32_t mc,
    const xring_thermal_trip_t trips[XRING_THERMAL_TRIPS])
{
    if (mc == XRING_THERMAL_NONE) {
        return 0u;
    }
    uint32_t level = 0u;
    for (uint32_t t = 0u; t < XRING_THERMAL_TRIPS; ++t) {
        int32_t threshold = (prev_crossed > t)
            ? (trips[t].mc - trips[t].hysteresis_mc)
            : trips[t].mc;
        if (mc < threshold) {
            break;
        }
        level = t + 1u;
    }
    return level;
}

static inline void xring_thermal_level_init(xring_thermal_level_state_t *st)
{
    if (st == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < XRING_THERMAL_SRC_COUNT; ++i) {
        st->crossed[i] = 0u;
        st->reading_mc[i] = XRING_THERMAL_NONE;
    }
    st->level = XRING_THERMAL_LEVEL_NOMINAL;
    st->highest = XRING_THERMAL_LEVEL_NOMINAL;
    st->rounds = 0u;
    st->changes = 0u;
    st->last_samples = 0u;
    st->same_samples = 0u;
    st->stale_rounds = 0u;
    st->crit_active = false;
    st->sleeping = false;
    st->crit_since_ns = 0ULL;
}

/*
 * Multi-source thermal fusion step:
 *   Fuses SoC/GPU/Other Tsensor readings + battery temperature (0.01 C) with trip
 *   hysteresis, stale-sample protection, and 3-second sustained critical glitch filter
 *   before admitting XRING_THERMAL_LEVEL_SLEEPING (4).
 */
static inline uint32_t xring_thermal_level_step(
    xring_thermal_level_state_t *st,
    const xring_thermal_input_t *in)
{
    if (st == NULL || in == NULL) {
        return XRING_THERMAL_LEVEL_NOMINAL;
    }

    if (st->rounds > 0u && in->soc_sample_count == st->last_samples) {
        if (st->same_samples < XRING_THERMAL_STALE_ROUNDS) {
            st->same_samples++;
        }
    } else {
        st->same_samples = 0u;
    }
    st->last_samples = in->soc_sample_count;

    const bool soc_usable = in->soc_sampled && (st->same_samples < XRING_THERMAL_STALE_ROUNDS);
    if (!soc_usable) {
        st->stale_rounds++;
    }

    const int32_t soc_mc   = soc_usable ? xring_thermal_deg_c_to_mc(in->soc_max_c)   : XRING_THERMAL_NONE;
    const int32_t gpu_mc   = soc_usable ? xring_thermal_deg_c_to_mc(in->gpu_max_c)   : XRING_THERMAL_NONE;
    const int32_t other_mc = soc_usable ? xring_thermal_deg_c_to_mc(in->other_max_c) : XRING_THERMAL_NONE;
    const int32_t batt_mc  = xring_thermal_batt_centi_c_to_mc(in->batt_valid, in->batt_centi_c);

    st->reading_mc[XRING_THERMAL_SRC_SOC]   = soc_mc;
    st->reading_mc[XRING_THERMAL_SRC_GPU]   = gpu_mc;
    st->reading_mc[XRING_THERMAL_SRC_OTHER] = other_mc;
    st->reading_mc[XRING_THERMAL_SRC_BATT]  = batt_mc;

    uint32_t level = XRING_THERMAL_LEVEL_NOMINAL;
    for (uint32_t src = 0u; src < XRING_THERMAL_SRC_COUNT; ++src) {
        st->crossed[src] = (uint8_t)xring_thermal_eval_trips(
            st->crossed[src], st->reading_mc[src], xring_thermal_trips_for_src(src));
        if (st->crossed[src] > level) {
            level = st->crossed[src];
        }
    }

    /* Effective SoC max across all usable SoC readings for critical admission */
    int32_t eff_soc_max_mc = soc_mc;
    if (gpu_mc != XRING_THERMAL_NONE && (eff_soc_max_mc == XRING_THERMAL_NONE || gpu_mc > eff_soc_max_mc)) {
        eff_soc_max_mc = gpu_mc;
    }
    if (other_mc != XRING_THERMAL_NONE && (eff_soc_max_mc == XRING_THERMAL_NONE || other_mc > eff_soc_max_mc)) {
        eff_soc_max_mc = other_mc;
    }

    const bool soc_crit  = (eff_soc_max_mc != XRING_THERMAL_NONE) && (eff_soc_max_mc >= XRING_THERMAL_SOC_CRIT_MC);
    const bool batt_crit = (batt_mc != XRING_THERMAL_NONE) && (batt_mc >= XRING_THERMAL_BATT_CRIT_MC);
    const bool soc_safe  = (eff_soc_max_mc == XRING_THERMAL_NONE) || (eff_soc_max_mc < XRING_THERMAL_SOC_CRIT_RESUME_MC);
    const bool batt_safe = (batt_mc == XRING_THERMAL_NONE) || (batt_mc < XRING_THERMAL_BATT_CRIT_RESUME_MC);

    if (soc_crit || batt_crit) {
        if (!st->crit_active) {
            st->crit_active = true;
            st->crit_since_ns = in->now_ns;
        } else if (in->now_ns >= st->crit_since_ns &&
                   (in->now_ns - st->crit_since_ns) >= XRING_THERMAL_CRIT_HOLD_NS) {
            st->sleeping = true;
        }
    } else if (!st->sleeping) {
        st->crit_active = false;
        st->crit_since_ns = 0ULL;
    } else if (soc_safe && batt_safe) {
        st->sleeping = false;
        st->crit_active = false;
        st->crit_since_ns = 0ULL;
    }

    if (st->sleeping && level < XRING_THERMAL_LEVEL_SLEEPING) {
        level = XRING_THERMAL_LEVEL_SLEEPING;
    }

    if (level != (uint32_t)st->level) {
        st->changes++;
    }
    if (level > (uint32_t)st->highest) {
        st->highest = (uint8_t)level;
    }
    st->level = (uint8_t)level;
    st->rounds++;
    return level;
}

/* Safe IOPMrootDomain warning level mapping (PR #171): Nominal/Moderate/Heavy -> 0, Trapping -> 100, Sleeping -> 110 */
static inline uint32_t xring_thermal_level_to_iopm_raw(uint32_t level)
{
    switch (level) {
    case XRING_THERMAL_LEVEL_NOMINAL:  return XRING_IOPM_THERMAL_NORMAL;
    case XRING_THERMAL_LEVEL_MODERATE: return XRING_IOPM_THERMAL_NORMAL;
    case XRING_THERMAL_LEVEL_HEAVY:    return XRING_IOPM_THERMAL_NORMAL;
    case XRING_THERMAL_LEVEL_TRAPPING: return XRING_IOPM_THERMAL_WARNING;
    case XRING_THERMAL_LEVEL_SLEEPING: return XRING_IOPM_THERMAL_TRAP;
    default:                           return XRING_IOPM_THERMAL_NORMAL;
    }
}

static inline void xring_thermal_iopm_init(xring_thermal_iopm_state_t *st)
{
    if (st == NULL) {
        return;
    }
    st->notified_val = -1;
    st->clear_pending = false;
    st->clear_since_ns = 0ULL;
    st->overtemp_sent = false;
}

/*
 * IOPMrootDomain notification state machine (aligned with ThermalLevel.cpp:L77-137):
 *   - Raises 100 / 110 immediately.
 *   - Holds active warning for 10 seconds (XRING_THERMAL_IOPM_CLEAR_HOLD_NS) before clearing to 0.
 *   - Edge-triggers overtemp notification once upon entering SLEEPING (4).
 */
static inline void xring_thermal_iopm_step(
    xring_thermal_iopm_state_t *st,
    uint32_t level,
    uint64_t now_ns,
    xring_thermal_iopm_action_t *out)
{
    if (st == NULL || out == NULL) {
        return;
    }
    const uint32_t raw = xring_thermal_level_to_iopm_raw(level);
    const int32_t prev = st->notified_val;
    uint32_t eff = raw;

    if (raw > 0u) {
        st->clear_pending = false;
        st->clear_since_ns = 0ULL;
    } else if (prev > 0) {
        if (!st->clear_pending) {
            st->clear_pending = true;
            st->clear_since_ns = now_ns;
            eff = (uint32_t)prev;
        } else if (now_ns >= st->clear_since_ns &&
                   (now_ns - st->clear_since_ns) >= XRING_THERMAL_IOPM_CLEAR_HOLD_NS) {
            st->clear_pending = false;
            st->clear_since_ns = 0ULL;
            eff = 0u;
        } else {
            eff = (uint32_t)prev;
        }
    } else {
        st->clear_pending = false;
        st->clear_since_ns = 0ULL;
    }

    out->raw_iopm_val = raw;
    out->effective_iopm_val = eff;
    out->should_notify_warning = ((int32_t)eff != prev);
    if (out->should_notify_warning) {
        st->notified_val = (int32_t)eff;
    }

    if (level == XRING_THERMAL_LEVEL_SLEEPING) {
        if (!st->overtemp_sent) {
            st->overtemp_sent = true;
            out->should_notify_overtemp = true;
        } else {
            out->should_notify_overtemp = false;
        }
    } else {
        st->overtemp_sent = false;
        out->should_notify_overtemp = false;
    }
}

/* AppleSMCSensorDispatcher wire helpers ('mTPL', 15 slots, 60 bytes). */
static inline void xring_thermal_fill_smc_keys(uint32_t out[XRING_SMC_THERMAL_SLOTS])
{
    if (out == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < XRING_SMC_THERMAL_SLOTS; ++i) {
        out[i] = 0u;
    }
    out[0] = XRING_SMC_KEY_MTPL;
}

static inline void xring_thermal_fill_smc_values(uint32_t out[XRING_SMC_THERMAL_SLOTS], uint32_t level)
{
    if (out == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < XRING_SMC_THERMAL_SLOTS; ++i) {
        out[i] = 0u;
    }
    out[0] = (level < XRING_THERMAL_LEVEL_COUNT) ? level : XRING_THERMAL_LEVEL_NOMINAL;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_THERMAL_LEVEL_CORE_H */
