/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * PlanESiliconOptCore.h — Pure C11 Freestanding Silicon Bug & Power Optimization Core
 * (Plan E Track E4: silicon-perf)
 *
 * Covers:
 *   1. Zero-overhead violin_cpu_top_hb() gating (skips proc_iterate(287 procs) & lock
 *      acquisition on real silicon when hb.verbose == 0 while keeping QEMU full-gate
 *      [VIOLIN_CPU_TOP] sampling active) + 5.0s staleness warmup detector for on-demand
 *      COM4 diag.top (supports both 2-arg (now_ns, prev_ns) and 3-arg (now_mat, prev_mat, age_ns)).
 *   2. XringBacklight DisplayBrightness OSDictionary pure-C11 request classifier &
 *      KTZ8866A Red-Line register write fence (ONLY 0x04/0x05 allowed, 0x08 strictly banned).
 *   3. XringMaliCsf host-imported IOSurface read-only cache-clean skip classifier
 *      (skips redundant pre-submit full-BO dc cvac passes ONLY on strictly read-only,
 *      non-scanout, already-import-cleaned, non-dirtied host-imported BOs).
 *   4. Deterministic 14-check freestanding in-kernel selftest ([VIOLIN_PLANE_OPT] 14/14).
 */

#ifndef VIOLIN_PLAN_E_SILICON_OPT_CORE_H
#define VIOLIN_PLAN_E_SILICON_OPT_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. CPU Top Heartbeat Zero-Lock Gate & On-Demand 150ms Warmup Detector
 * ========================================================================= */

#define PLANE_CPU_TOP_MAX_STALE_NS     5000000000ULL /* 5.0 seconds */
#define PLANE_CPU_TOP_WARMUP_SLEEP_MS  150u

/*
 * Returns true ONLY when hb_verbose != 0 || is_qemu != 0.
 * On real silicon (is_qemu == 0) with hb.verbose == 0, returns false so
 * violin_cpu_top_hb() performs ZERO proc_iterate() walks and ZERO lock takes.
 */
static inline bool
plane_cpu_top_should_sample_hb(uint32_t hb_verbose, uint32_t is_qemu)
{
    return (hb_verbose != 0u) || (is_qemu != 0u);
}

/*
 * 2-argument nanosecond timestamp form:
 * Returns true if prev_ns == 0, clock went backwards/stalled (now_ns <= prev_ns),
 * or sample age exceeds 5.0 seconds ((now_ns - prev_ns) > 5,000,000,000 ns).
 */
static inline bool
plane_cpu_top_needs_warmup_delta2(uint64_t now_ns, uint64_t prev_ns)
{
    if (prev_ns == 0ULL || now_ns <= prev_ns) {
        return true;
    }
    return (now_ns - prev_ns) > PLANE_CPU_TOP_MAX_STALE_NS;
}

/*
 * 3-argument Mach absolute time + converted age_ns form (used in bsd_init.c):
 * Returns true if prev_mat == 0, now_mat <= prev_mat, or age_ns > 5.0 seconds.
 */
static inline bool
plane_cpu_top_needs_warmup_delta3(uint64_t now_mat, uint64_t prev_mat, uint64_t age_ns)
{
    if (prev_mat == 0ULL || now_mat <= prev_mat) {
        return true;
    }
    return age_ns > PLANE_CPU_TOP_MAX_STALE_NS;
}

#define PLANE_CPU_TOP_WARMUP_SELECT_(_1, _2, _3, NAME, ...) NAME
#define plane_cpu_top_needs_warmup_delta(...) \
    PLANE_CPU_TOP_WARMUP_SELECT_(__VA_ARGS__, \
        plane_cpu_top_needs_warmup_delta3, \
        plane_cpu_top_needs_warmup_delta2)(__VA_ARGS__)

/* =========================================================================
 * 2. Dual-KTZ8866A DisplayBrightness OSDictionary Parser & Red-Line Fence
 * ========================================================================= */

#define PLANE_BL_REG_BRT_LSB        0x04u
#define PLANE_BL_REG_BRT_MSB        0x05u
#define PLANE_BL_REG_ENABLE_BANNED  0x08u
#define PLANE_BL_NORMAL_MAX_REG     1930u
#define PLANE_BL_HBM_MAX_REG        2047u
#define PLANE_BL_NITS_MAX           500u
#define PLANE_BL_FIXED_ONE          65536u /* Apple IOKit IOFixed 1.0 (0x00010000) */

/* RED LINE: ONLY KTZ8866A brightness LSB (0x04) and MSB (0x05) may ever be written. */
static inline bool
plane_bl_reg_write_allowed(uint8_t reg)
{
    return (reg == PLANE_BL_REG_BRT_LSB) || (reg == PLANE_BL_REG_BRT_MSB);
}

static inline uint16_t
plane_bl_clamp_to_knob_max(uint16_t candidate, uint32_t knob_max_reg, bool allow_hbm)
{
    const uint16_t hw_cap = allow_hbm ? (uint16_t)PLANE_BL_HBM_MAX_REG : (uint16_t)PLANE_BL_NORMAL_MAX_REG;
    uint16_t eff_cap = hw_cap;
    if (knob_max_reg > 0u && knob_max_reg < (uint32_t)eff_cap) {
        eff_cap = (uint16_t)knob_max_reg;
    }
    return (candidate > eff_cap) ? eff_cap : candidate;
}

static inline bool
plane_bl_streq(const char *a, const char *b)
{
    if (!a || !b) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return false;
        }
        ++a;
        ++b;
    }
    return (*a == '\0') && (*b == '\0');
}

/* Keys handled quietly without burning the 20-line [XRING_BL] other_prop log budget. */
static inline bool
plane_bl_is_known_quiet_key(const char *key)
{
    return plane_bl_streq(key, "DisplayBrightness");
}

struct PlaneBlDictInput {
    bool     has_nits;
    int32_t  nits_1616;
    bool     has_brightness;
    uint32_t brightness_raw;
    bool     has_factor;
    int32_t  factor_1616;
};

enum PlaneBlDictKind {
    PLANE_BL_DICT_METADATA_ONLY = 0,
    PLANE_BL_DICT_USE_NITS1616  = 1,
    PLANE_BL_DICT_USE_RAW_LEVEL = 2,
};

struct PlaneBlDictDecision {
    enum PlaneBlDictKind kind;
    int32_t              effective_nits1616;
    uint16_t             raw_level;
    bool                 suppress_other_prop_log;
};

static inline void
plane_bl_parse_display_brightness_dict(const struct PlaneBlDictInput *in,
                                       struct PlaneBlDictDecision *out)
{
    if (!out) {
        return;
    }
    out->kind = PLANE_BL_DICT_METADATA_ONLY;
    out->effective_nits1616 = 0;
    out->raw_level = 0u;
    out->suppress_other_prop_log = true;

    if (!in) {
        return;
    }

    uint32_t factor = PLANE_BL_FIXED_ONE;
    if (in->has_factor) {
        if (in->factor_1616 <= 0) {
            factor = 0u;
        } else if ((uint32_t)in->factor_1616 >= PLANE_BL_FIXED_ONE) {
            factor = PLANE_BL_FIXED_ONE;
        } else {
            factor = (uint32_t)in->factor_1616;
        }
    }

    const uint64_t max_nits1616 = ((uint64_t)PLANE_BL_NITS_MAX) << 16;

    if (in->has_nits) {
        out->kind = PLANE_BL_DICT_USE_NITS1616;
        if (in->nits_1616 <= 0 || factor == 0u) {
            out->effective_nits1616 = 0;
            return;
        }
        uint64_t v = (uint64_t)(uint32_t)in->nits_1616;
        if (v > (max_nits1616 * 2ULL)) {
            v = max_nits1616 * 2ULL;
        }
        uint64_t scaled = (v * (uint64_t)factor + (PLANE_BL_FIXED_ONE / 2u)) >> 16;
        if (scaled > 0x7FFFFFFFULL) {
            scaled = 0x7FFFFFFFULL;
        }
        out->effective_nits1616 = (int32_t)scaled;
        return;
    }

    if (in->has_brightness) {
        if (in->brightness_raw == 0u || factor == 0u) {
            out->kind = PLANE_BL_DICT_USE_RAW_LEVEL;
            out->raw_level = 0u;
            return;
        }
        if (in->brightness_raw > PLANE_BL_HBM_MAX_REG) {
            /* Apple CoreBrightness IOFixed [0..65536] normalized linear brightness (1.0 == 65536). */
            uint32_t norm = (in->brightness_raw > PLANE_BL_FIXED_ONE)
                                ? PLANE_BL_FIXED_ONE
                                : in->brightness_raw;
            uint64_t nits1616 = ((uint64_t)norm * max_nits1616 + (PLANE_BL_FIXED_ONE / 2u)) >> 16;
            nits1616 = (nits1616 * (uint64_t)factor + (PLANE_BL_FIXED_ONE / 2u)) >> 16;
            out->kind = PLANE_BL_DICT_USE_NITS1616;
            out->effective_nits1616 = (int32_t)nits1616;
            return;
        }
        /* Direct 11-bit hardware / linear level request in [1..2047]. */
        uint64_t scaled_raw = ((uint64_t)in->brightness_raw * (uint64_t)factor + (PLANE_BL_FIXED_ONE / 2u)) >> 16;
        if (scaled_raw > PLANE_BL_HBM_MAX_REG) {
            scaled_raw = PLANE_BL_HBM_MAX_REG;
        }
        out->kind = PLANE_BL_DICT_USE_RAW_LEVEL;
        out->raw_level = (uint16_t)scaled_raw;
    }
}

/* =========================================================================
 * 3. Mali CSF Read-Only Host-Imported IOSurface BO Cache-Clean Skip Policy
 * ========================================================================= */

/*
 * Decides whether syncAllHostImportedBos(clean_only=true) can safely skip a
 * redundant full-BO `dc cvac` pass on a host-imported BO.
 *
 * Returns true ONLY when ALL 7 safety invariants hold:
 *   1. clean_only == true (pre-submit CPU->GPU clean pass; never skips post-GPU invalidate)
 *   2. has_desc && is_imported (valid host-imported BO)
 *   3. import_cleaned == true (already full-cleaned via dc civac at BO_IMPORT)
 *   4. !is_real_display_scanout (display scanout surfaces are ALWAYS cleaned)
 *   5. !cpu_dirtied (no pending uncleaned dirty range from selector 26 or BO_CPU_SYNC)
 *   6. !has_writable_vma (NEVER mapped with XRING_MALI_VM_FLAG_WRITE)
 *   7. is_kernel_ro || has_mapped_vma (either kernel kIODirectionOut read-only pages
 *      or already VM_MAP'd strictly read-only with (flags & WRITE) == 0).
 */
static inline bool
plane_mali_should_skip_ro_clean(bool has_desc,
                                bool is_imported,
                                bool import_cleaned,
                                bool is_real_display_scanout,
                                bool is_kernel_ro,
                                bool has_mapped_vma,
                                bool has_writable_vma,
                                bool cpu_dirtied,
                                bool clean_only)
{
    if (!clean_only || !has_desc || !is_imported) {
        return false;
    }
    if (!import_cleaned || is_real_display_scanout || cpu_dirtied) {
        return false;
    }
    if (has_writable_vma) {
        return false;
    }
    if (!is_kernel_ro && !has_mapped_vma) {
        return false;
    }
    return true;
}

/* =========================================================================
 * 4. Built-In 14-Check Deterministic Freestanding Selftest
 * ========================================================================= */

static inline int
plane_opt_run_selftest(uint32_t *passed_out)
{
    uint32_t p = 0u;
    if (passed_out) {
        *passed_out = 0u;
    }

    /* 1. Real silicon with hb.verbose=0 skips proc_iterate completely */
    if (plane_cpu_top_should_sample_hb(0u, 0u) != false) {
        return -1;
    }
    p++;

    /* 2. Real silicon with hb.verbose=1 enables heartbeat sampling */
    if (plane_cpu_top_should_sample_hb(1u, 0u) != true) {
        return -2;
    }
    p++;

    /* 3. QEMU mode always samples [VIOLIN_CPU_TOP] regardless of hb.verbose */
    if (!plane_cpu_top_should_sample_hb(0u, 1u) ||
        !plane_cpu_top_should_sample_hb(1u, 1u)) {
        return -3;
    }
    p++;

    /* 4. Cold prev_ns / prev_mat == 0 forces 150ms 2-sample warmup delta */
    if (!plane_cpu_top_needs_warmup_delta(1000000ULL, 0ULL) ||
        !plane_cpu_top_needs_warmup_delta(100ULL, 0ULL, 0ULL)) {
        return -4;
    }
    p++;

    /* 5. Exact 5.0s staleness boundary in 2-argument (now_ns, prev_ns) form */
    if (plane_cpu_top_needs_warmup_delta(6000000000ULL, 1000000000ULL) != false ||
        plane_cpu_top_needs_warmup_delta(6000000001ULL, 1000000000ULL) != true ||
        plane_cpu_top_needs_warmup_delta(1000000000ULL, 1000000000ULL) != true) {
        return -5;
    }
    p++;

    /* 6. Exact 5.0s staleness boundary & clock-skew safety in 3-argument bsd_init form */
    if (plane_cpu_top_needs_warmup_delta(500ULL, 400ULL, 5000000000ULL) != false ||
        plane_cpu_top_needs_warmup_delta(500ULL, 400ULL, 5000000001ULL) != true ||
        plane_cpu_top_needs_warmup_delta(300ULL, 400ULL, 1000ULL) != true) {
        return -6;
    }
    p++;

    /* 7. KTZ8866A Red-Line register fence: ONLY 0x04/0x05 allowed, 0x08 strictly banned */
    if (!plane_bl_reg_write_allowed(PLANE_BL_REG_BRT_LSB) ||
        !plane_bl_reg_write_allowed(PLANE_BL_REG_BRT_MSB) ||
        plane_bl_reg_write_allowed(PLANE_BL_REG_ENABLE_BANNED) ||
        plane_bl_reg_write_allowed(0x00u) ||
        plane_bl_clamp_to_knob_max(2047u, 1930u, false) != 1930u ||
        plane_bl_clamp_to_knob_max(1930u, 1200u, false) != 1200u) {
        return -7;
    }
    p++;

    /* 8. DisplayBrightness dict with Nits (140 nits) + Factor (0.5) -> 70 nits 16.16 */
    {
        struct PlaneBlDictInput in = {true, (int32_t)(140u << 16), false, 0u, true, 32768};
        struct PlaneBlDictDecision dec;
        plane_bl_parse_display_brightness_dict(&in, &dec);
        if (dec.kind != PLANE_BL_DICT_USE_NITS1616 ||
            dec.effective_nits1616 != (int32_t)(70u << 16) ||
            !dec.suppress_other_prop_log) {
            return -8;
        }
    }
    p++;

    /* 9. DisplayBrightness dict with IOFixed Brightness (0.5 -> 250 nits) & raw level (1200) */
    {
        struct PlaneBlDictInput in_norm = {false, 0, true, 32768u, false, 0};
        struct PlaneBlDictDecision dec_norm;
        plane_bl_parse_display_brightness_dict(&in_norm, &dec_norm);
        if (dec_norm.kind != PLANE_BL_DICT_USE_NITS1616 ||
            dec_norm.effective_nits1616 != (int32_t)(250u << 16)) {
            return -9;
        }
        struct PlaneBlDictInput in_raw = {false, 0, true, 1200u, false, 0};
        struct PlaneBlDictDecision dec_raw;
        plane_bl_parse_display_brightness_dict(&in_raw, &dec_raw);
        if (dec_raw.kind != PLANE_BL_DICT_USE_RAW_LEVEL || dec_raw.raw_level != 1200u) {
            return -9;
        }
    }
    p++;

    /* 10. DisplayBrightness metadata-only dict suppresses other_prop spam without clobbering level */
    {
        struct PlaneBlDictInput in_meta = {false, 0, false, 0u, true, 65536};
        struct PlaneBlDictDecision dec_meta;
        plane_bl_parse_display_brightness_dict(&in_meta, &dec_meta);
        if (dec_meta.kind != PLANE_BL_DICT_METADATA_ONLY ||
            !dec_meta.suppress_other_prop_log ||
            !plane_bl_is_known_quiet_key("DisplayBrightness") ||
            plane_bl_is_known_quiet_key("FadePeriod")) {
            return -10;
        }
    }
    p++;

    /* 11. Mali RO clean skip: strictly read-only, non-scanout, already-cleaned BO skips dc cvac */
    if (!plane_mali_should_skip_ro_clean(true, true, true, false, false, true, false, false, true) ||
        !plane_mali_should_skip_ro_clean(true, true, true, false, true, false, false, false, true)) {
        return -11;
    }
    p++;

    /* 12. Mali RO clean skip NEVER skips writable VMAs or unmapped RW-capable BOs */
    if (plane_mali_should_skip_ro_clean(true, true, true, false, false, true, true, false, true) ||
        plane_mali_should_skip_ro_clean(true, true, true, false, false, false, false, false, true)) {
        return -12;
    }
    p++;

    /* 13. Mali RO clean skip NEVER skips display scanout BOs or first-time uncleaned BOs */
    if (plane_mali_should_skip_ro_clean(true, true, true, true, true, true, false, false, true) ||
        plane_mali_should_skip_ro_clean(true, true, false, false, true, true, false, false, true)) {
        return -13;
    }
    p++;

    /* 14. Mali RO clean skip NEVER skips CPU-dirtied BOs, post-GPU (!clean_only), or non-imported BOs */
    if (plane_mali_should_skip_ro_clean(true, true, true, false, true, true, false, true, true) ||
        plane_mali_should_skip_ro_clean(true, true, true, false, true, true, false, false, false) ||
        plane_mali_should_skip_ro_clean(false, true, true, false, true, true, false, false, true) ||
        plane_mali_should_skip_ro_clean(true, false, true, false, true, true, false, false, true)) {
        return -14;
    }
    p++;

    if (passed_out) {
        *passed_out = p;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_PLAN_E_SILICON_OPT_CORE_H */
