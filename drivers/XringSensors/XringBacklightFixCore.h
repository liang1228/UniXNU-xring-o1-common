/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringBacklightFixCore.h — Pure Freestanding C11 Core for Wave 2.3 Backlight Fix
 * (Xiaomi Pad 7S Pro `violin`, O81A, Dual KTZ8866A @ 0x11 on I2C3 + I2C11,
 *  iPadOS 27.0.1 `24A446` `AppleARMBacklight`).
 *
 * Root Cause Addressed (Wave 2.2 Live Silicon `lvl=10` Stuck-Dim Bug):
 *   1. 24A446 CoreBrightness.framework (`DisplayUpdateBrightness` 0x22a760600..0x22a761700):
 *      - Sends authoritative hardware brightness via synchronous `"brightness-nits"`
 *        as `CFNumber(kCFNumberSInt32Type=3)` in signed 16.16 fixed-point (e.g.
 *        `0x01f40000` = 500.0 nits -> O81A KTZ8866A reg `1930`).
 *      - Also dispatches asynchronous (`dispatch_async` 0x22a8248c0) status notification
 *        `"DisplayBrightness"` `CFDictionary` whose numeric fields (`Brightness`, `Nits`,
 *        `NitsPhysical`, plus optional EDR/HDR keys) are `kCFNumberFloatType(12)` /
 *        `kCFNumberFloat32Type(5)`.
 *   2. 24A446 IOKit.framework `DoCFSerializeBinary` (0x18f07cac8..0x18f07cbdc) serializes
 *      Float32/Float CFNumbers with tag `kOSSerializeNumber | 31` (`0x0400001f`).
 *   3. XNU `OSUnserializeBinary` creates `OSNumber::withFloat()` (`size == 31`, `fpValue`),
 *      whose `unsigned32BitValue()` returns `(unsigned int)fpValue` — plain truncated integer
 *      nits (`2..500`), NOT 16.16 fixed-point (`2<<16..500<<16`).
 *   4. Plan E's `ViolinBacklight::setProperties()` fed `DisplayBrightness.Nits` (`500`)
 *      directly into `ktz8866_o81a_nits1616_to_level(500, false)` (= 0.0076 nits -> idx 1 ->
 *      `kKtz8866O81aRemap[1] == 10`), crushing the screen to `lvl=10` (0.5%) whenever the
 *      async `"DisplayBrightness"` notification arrived after `"brightness-nits"`.
 *   5. Real 24A446 `AppleARMBacklight::setPropertiesGated` (`com.apple.driver.AppleARMPlatform`,
 *      0xfffffe0008700780..0xfffffe0008702e84) NEVER actuates hardware from `"DisplayBrightness"`.
 *
 * Design Guarantees:
 *   - Pure C11 freestanding (`<stdint.h>`, `<stdbool.h>`), zero libc, zero FP/NEON.
 *   - Hardware Red Line: ONLY KTZ8866A regs 0x04 (LSB) & 0x05 (MSB) permitted; 0x08 strictly banned.
 *   - `"DisplayBrightness"` is strictly non-actuating telemetry: increments `bl_dict`, suppresses
 *     `other_prop` spam, decodes float/int nits for bounded diagnostics, NEVER writes KTZ8866A.
 *   - Bounded first-8-distinct signature deduplicator for Wave 2.3 live diagnostic logging.
 */

#ifndef XRING_BACKLIGHT_FIX_CORE_H
#define XRING_BACKLIGHT_FIX_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* KTZ8866A hardware registers & O81A limits */
#define XRING_BL_FIX_REG_BRT_LSB          0x04u
#define XRING_BL_FIX_REG_BRT_MSB          0x05u
#define XRING_BL_FIX_REG_DISP_BL_EN       0x08u /* STRICTLY BANNED (LCD bias +/-5.5V rails) */
#define XRING_BL_FIX_NORMAL_MAX_REG       1930u /* O81A 100% normal ceiling (500 nits) */
#define XRING_BL_FIX_HBM_MAX_REG          2047u /* O81A opt-in outdoor HBM max */
#define XRING_BL_FIX_NITS_MAX             500u
#define XRING_BL_FIX_NITS_FLOAT_CLAMP_MAX 1000u

/* XNU OSNumber sentinel bit-widths for floating-point values (OSNumber.cpp:118,133) */
#define XRING_BL_FIX_OSNUM_FLOAT32_BITS   31u
#define XRING_BL_FIX_OSNUM_FLOAT64_BITS   63u

/* Bounded diagnostic logging budget for distinct DisplayBrightness dicts */
#define XRING_BL_FIX_DIAG_MAX_SAMPLES     8u

static inline bool
xring_bl_fix_reg_write_allowed(uint8_t reg)
{
    return (reg == XRING_BL_FIX_REG_BRT_LSB) || (reg == XRING_BL_FIX_REG_BRT_MSB);
}

static inline uint16_t
xring_bl_fix_clamp_to_knob_max(uint16_t level, uint32_t max_reg_knob, bool allow_hbm)
{
    uint32_t hard_cap = allow_hbm ? XRING_BL_FIX_HBM_MAX_REG : XRING_BL_FIX_NORMAL_MAX_REG;
    uint32_t eff_cap = hard_cap;
    if (max_reg_knob > 0u && max_reg_knob < eff_cap) {
        eff_cap = max_reg_knob;
    }
    if ((uint32_t)level > eff_cap) {
        return (uint16_t)eff_cap;
    }
    return level;
}

static inline bool
xring_bl_fix_streq(const char *a, const char *b)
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
xring_bl_fix_is_known_quiet_key(const char *key)
{
    return xring_bl_fix_streq(key, "DisplayBrightness");
}

static inline bool
xring_bl_fix_is_float_osnumber_bits(uint32_t num_bits)
{
    return (num_bits == XRING_BL_FIX_OSNUM_FLOAT32_BITS) ||
           (num_bits == XRING_BL_FIX_OSNUM_FLOAT64_BITS);
}

/*
 * Decodes an OSNumber representing nits into signed 16.16 fixed-point without FPU:
 *   - Integer OSNumber (bits != 31 && bits != 63): already 16.16 fixed-point (e.g.
 *     CoreBrightness `"brightness-nits"` kCFNumberSInt32Type, 500 nits = 0x01f40000).
 *     Negative signed 32-bit values clamp cleanly to 0.
 *   - Float/Double OSNumber (bits == 31 || bits == 63): OSNumber::unsigned64BitValue()
 *     returns truncated plain integer nits (e.g. 500.0f -> 500ULL). Clamp to [0..1000]
 *     and shift << 16 into 16.16 fixed-point.
 */
static inline int32_t
xring_bl_fix_decode_nits_number(uint64_t u64_val, uint32_t num_bits)
{
    if (xring_bl_fix_is_float_osnumber_bits(num_bits)) {
        uint64_t clamped = u64_val;
        if (clamped > (uint64_t)XRING_BL_FIX_NITS_FLOAT_CLAMP_MAX) {
            clamped = (uint64_t)XRING_BL_FIX_NITS_FLOAT_CLAMP_MAX;
        }
        return (int32_t)((uint32_t)clamped << 16);
    }
    int32_t s = (int32_t)(uint32_t)u64_val;
    if (s <= 0) {
        return 0;
    }
    return s;
}

typedef struct xring_bl_fix_dict_obs {
    bool     has_nits;
    uint64_t nits_u64;
    uint32_t nits_bits;
    bool     has_nits_physical;
    uint64_t nits_physical_u64;
    uint32_t nits_physical_bits;
    bool     has_brightness;
    uint64_t brightness_u64;
    uint32_t brightness_bits;
    bool     has_factor;
    uint64_t factor_u64;
    uint32_t factor_bits;
    uint32_t entry_count;
} xring_bl_fix_dict_obs_t;

typedef enum xring_bl_fix_dict_kind {
    XRING_BL_FIX_DICT_TELEMETRY_ONLY = 0,
} xring_bl_fix_dict_kind_t;

typedef struct xring_bl_fix_dict_decision {
    xring_bl_fix_dict_kind_t kind;
    bool                     actuate_hardware;
    bool                     suppress_other_prop_log;
    bool                     increment_dict_counter;
    int32_t                  observed_nits1616;
} xring_bl_fix_dict_decision_t;

/*
 * Evaluates a CoreBrightness `"DisplayBrightness"` OSDictionary.
 * Strictly non-actuating (`actuate_hardware = false`) to match real 24A446
 * AppleARMBacklight::setPropertiesGated and avoid both the Float32 unit crush
 * and the dispatch_async ordering race against synchronous `"brightness-nits"`.
 */
static inline void
xring_bl_fix_eval_display_brightness_dict(const xring_bl_fix_dict_obs_t *obs,
                                          xring_bl_fix_dict_decision_t *out)
{
    if (!out) {
        return;
    }
    out->kind = XRING_BL_FIX_DICT_TELEMETRY_ONLY;
    out->actuate_hardware = false;
    out->suppress_other_prop_log = true;
    out->increment_dict_counter = true;
    out->observed_nits1616 = 0;

    if (!obs) {
        return;
    }
    if (obs->has_nits) {
        out->observed_nits1616 = xring_bl_fix_decode_nits_number(obs->nits_u64, obs->nits_bits);
    } else if (obs->has_nits_physical) {
        out->observed_nits1616 = xring_bl_fix_decode_nits_number(obs->nits_physical_u64,
                                                                 obs->nits_physical_bits);
    }
}

/* FNV-1a 64-bit signature builder for bounded distinct-dictionary logging */
static inline uint64_t
xring_bl_fix_sig_init(void)
{
    return 14695981039346656037ULL;
}

static inline uint64_t
xring_bl_fix_sig_mix_u64(uint64_t h, uint64_t v)
{
    for (uint32_t i = 0u; i < 8u; ++i) {
        uint8_t b = (uint8_t)((v >> (i * 8u)) & 0xFFu);
        h ^= (uint64_t)b;
        h *= 1099511628211ULL;
    }
    return h;
}

static inline uint64_t
xring_bl_fix_sig_mix_str(uint64_t h, const char *s)
{
    if (!s) {
        return xring_bl_fix_sig_mix_u64(h, 0xFFULL);
    }
    while (*s != '\0') {
        h ^= (uint64_t)(uint8_t)(*s);
        h *= 1099511628211ULL;
        ++s;
    }
    h ^= 0x1Fu;
    h *= 1099511628211ULL;
    return h;
}

typedef struct xring_bl_fix_diag_dedup {
    uint64_t sigs[XRING_BL_FIX_DIAG_MAX_SAMPLES];
    uint32_t count;
} xring_bl_fix_diag_dedup_t;

/*
 * Returns true iff `sig` has not yet been seen and fewer than 8 distinct
 * DisplayBrightness dictionary samples have been logged in this boot.
 * Caller holds lock or serializes access.
 */
static inline bool
xring_bl_fix_should_log_dict_sample(xring_bl_fix_diag_dedup_t *dedup,
                                    uint64_t sig,
                                    uint32_t *out_idx)
{
    if (!dedup) {
        return false;
    }
    uint32_t n = dedup->count;
    if (n > XRING_BL_FIX_DIAG_MAX_SAMPLES) {
        n = XRING_BL_FIX_DIAG_MAX_SAMPLES;
    }
    for (uint32_t i = 0u; i < n; ++i) {
        if (dedup->sigs[i] == sig) {
            return false;
        }
    }
    if (n >= XRING_BL_FIX_DIAG_MAX_SAMPLES) {
        return false;
    }
    dedup->sigs[n] = sig;
    dedup->count = n + 1u;
    if (out_idx) {
        *out_idx = dedup->count;
    }
    return true;
}

/* Built-in 12-check freestanding selftest (zero MMIO/I2C, zero FP/NEON) */
static inline int
xring_bl_fix_run_selftest(uint32_t *out_passed)
{
    uint32_t p = 0u;
    if (out_passed) {
        *out_passed = 0u;
    }

    /* 1. KTZ8866A Red Line register fence across all 256 byte values */
    for (uint32_t r = 0u; r < 256u; ++r) {
        bool expect = (r == XRING_BL_FIX_REG_BRT_LSB) || (r == XRING_BL_FIX_REG_BRT_MSB);
        if (xring_bl_fix_reg_write_allowed((uint8_t)r) != expect) {
            return -1;
        }
    }
    p++;

    /* 2. Knob clamp respects 1930 normal ceiling and 2047 opt-in HBM ceiling */
    if (xring_bl_fix_clamp_to_knob_max(1930u, 1930u, false) != 1930u ||
        xring_bl_fix_clamp_to_knob_max(2047u, 2047u, false) != 1930u ||
        xring_bl_fix_clamp_to_knob_max(1930u, 900u, false) != 900u ||
        xring_bl_fix_clamp_to_knob_max(2047u, 2047u, true) != 2047u) {
        return -2;
    }
    p++;

    /* 3. Float OSNumber bit-width sentinel detection (31 & 63 only) */
    if (!xring_bl_fix_is_float_osnumber_bits(31u) ||
        !xring_bl_fix_is_float_osnumber_bits(63u) ||
        xring_bl_fix_is_float_osnumber_bits(8u) ||
        xring_bl_fix_is_float_osnumber_bits(16u) ||
        xring_bl_fix_is_float_osnumber_bits(32u) ||
        xring_bl_fix_is_float_osnumber_bits(64u)) {
        return -3;
    }
    p++;

    /* 4. Integer SInt32 16.16 brightness-nits decoding */
    if (xring_bl_fix_decode_nits_number(0x01f40000ULL, 32u) != (int32_t)(500u << 16) ||
        xring_bl_fix_decode_nits_number(0x008c0000ULL, 32u) != (int32_t)(140u << 16) ||
        xring_bl_fix_decode_nits_number(0x00020000ULL, 32u) != (int32_t)(2u << 16) ||
        xring_bl_fix_decode_nits_number(0ULL, 32u) != 0 ||
        xring_bl_fix_decode_nits_number(0xFFFF0000ULL, 32u) != 0) {
        return -4;
    }
    p++;

    /* 5. Float32/Float64 OSNumber plain-integer nits decoding */
    if (xring_bl_fix_decode_nits_number(500ULL, 31u) != (int32_t)(500u << 16) ||
        xring_bl_fix_decode_nits_number(345ULL, 31u) != (int32_t)(345u << 16) ||
        xring_bl_fix_decode_nits_number(2ULL, 63u) != (int32_t)(2u << 16) ||
        xring_bl_fix_decode_nits_number(0ULL, 31u) != 0 ||
        xring_bl_fix_decode_nits_number(5000ULL, 31u) != (int32_t)(1000u << 16)) {
        return -5;
    }
    p++;

    /* 6. Wave 2.2 100% slider DisplayBrightness dict (Path 2) is telemetry-only */
    xring_bl_fix_dict_obs_t max_obs = {
        true, 500ULL, 31u,
        true, 500ULL, 31u,
        true, 1ULL, 31u,
        false, 0ULL, 0u,
        3u
    };
    xring_bl_fix_dict_decision_t dec;
    xring_bl_fix_eval_display_brightness_dict(&max_obs, &dec);
    if (dec.kind != XRING_BL_FIX_DICT_TELEMETRY_ONLY ||
        dec.actuate_hardware != false ||
        dec.suppress_other_prop_log != true ||
        dec.increment_dict_counter != true ||
        dec.observed_nits1616 != (int32_t)(500u << 16)) {
        return -6;
    }
    p++;

    /* 7. Mid-slider & low-slider DisplayBrightness dicts never actuate */
    xring_bl_fix_dict_obs_t mid_obs = {
        true, 225ULL, 31u,
        true, 225ULL, 31u,
        true, 0ULL, 31u,
        false, 0ULL, 0u,
        3u
    };
    xring_bl_fix_eval_display_brightness_dict(&mid_obs, &dec);
    if (dec.actuate_hardware != false || dec.observed_nits1616 != (int32_t)(225u << 16)) {
        return -7;
    }
    p++;

    /* 8. NitsPhysical fallback & empty metadata-only DisplayBrightness dicts */
    xring_bl_fix_dict_obs_t phys_obs = {
        false, 0ULL, 0u,
        true, 140ULL, 31u,
        false, 0ULL, 0u,
        false, 0ULL, 0u,
        1u
    };
    xring_bl_fix_eval_display_brightness_dict(&phys_obs, &dec);
    if (dec.actuate_hardware != false || dec.observed_nits1616 != (int32_t)(140u << 16)) {
        return -8;
    }
    xring_bl_fix_dict_obs_t empty_obs = {
        false, 0ULL, 0u, false, 0ULL, 0u, false, 0ULL, 0u, false, 0ULL, 0u, 0u
    };
    xring_bl_fix_eval_display_brightness_dict(&empty_obs, &dec);
    if (dec.actuate_hardware != false || dec.observed_nits1616 != 0 || !dec.suppress_other_prop_log) {
        return -8;
    }
    p++;

    /* 9. NULL obs safety */
    xring_bl_fix_eval_display_brightness_dict((const xring_bl_fix_dict_obs_t *)0, &dec);
    if (dec.actuate_hardware != false || !dec.suppress_other_prop_log) {
        return -9;
    }
    p++;

    /* 10. Distinct-signature diagnostic deduplicator caps strictly at 8 */
    xring_bl_fix_diag_dedup_t dedup;
    dedup.count = 0u;
    for (uint32_t i = 0u; i < XRING_BL_FIX_DIAG_MAX_SAMPLES; ++i) {
        dedup.sigs[i] = 0ULL;
    }
    uint32_t idx = 0u;
    for (uint32_t i = 0u; i < XRING_BL_FIX_DIAG_MAX_SAMPLES; ++i) {
        uint64_t s = xring_bl_fix_sig_mix_u64(xring_bl_fix_sig_init(), (uint64_t)(i + 100u));
        if (!xring_bl_fix_should_log_dict_sample(&dedup, s, &idx) || idx != i + 1u) {
            return -10;
        }
        if (xring_bl_fix_should_log_dict_sample(&dedup, s, &idx)) {
            return -10;
        }
    }
    if (xring_bl_fix_should_log_dict_sample(&dedup, 0xDEADBEEFULL, &idx)) {
        return -10;
    }
    p++;

    /* 11. Quiet key filter matches DisplayBrightness only */
    if (!xring_bl_fix_is_known_quiet_key("DisplayBrightness") ||
        xring_bl_fix_is_known_quiet_key("DisplayBrightnessSliderPosition") ||
        xring_bl_fix_is_known_quiet_key("DisplayBrightnessNitsNVRAM") ||
        xring_bl_fix_is_known_quiet_key("brightness-nits") ||
        xring_bl_fix_is_known_quiet_key((const char *)0)) {
        return -11;
    }
    p++;

    /* 12. Signature mixer distinguishes different keys/values deterministically */
    uint64_t h1 = xring_bl_fix_sig_mix_u64(
        xring_bl_fix_sig_mix_str(xring_bl_fix_sig_init(), "Nits"), 500ULL);
    uint64_t h2 = xring_bl_fix_sig_mix_u64(
        xring_bl_fix_sig_mix_str(xring_bl_fix_sig_init(), "Nits"), 345ULL);
    uint64_t h3 = xring_bl_fix_sig_mix_u64(
        xring_bl_fix_sig_mix_str(xring_bl_fix_sig_init(), "Brightness"), 500ULL);
    if (h1 == h2 || h1 == h3 || h2 == h3) {
        return -12;
    }
    p++;

    if (out_passed) {
        *out_passed = p;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_BACKLIGHT_FIX_CORE_H */
