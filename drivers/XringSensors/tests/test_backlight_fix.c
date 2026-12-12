/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * test_backlight_fix.c — Strict Red-Green-Refactor Host C11 TDD Suite for
 * Wave 2.3 Backlight Fix (`XringBacklightFixCore.h` + `Ktz8866O81aCurveCore.h`).
 *
 * Reproduces the exact Wave 2.2 live-silicon `lvl=10` bug proven from:
 *   1. 24A446 CoreBrightness.framework (0x22a75d6e0..0x22a75dd70 + 0x22a8248c0):
 *      - Synchronous `brightness-nits` = CFNumber(kCFNumberSInt32Type=3, nits<<16)
 *      - Asynchronous `DisplayBrightness` = CFDictionary {
 *            "Brightness":   CFNumber(kCFNumberFloatType=12, float 0.0..1.0),
 *            "Nits":         CFNumber(kCFNumberFloat32Type=5, float 2.0..500.0),
 *            "NitsPhysical": CFNumber(kCFNumberFloat32Type=5, float 2.0..500.0),
 *        }
 *   2. 24A446 IOKit.framework DoCFSerializeBinary (0x18f07cac8..0x18f07cbdc):
 *      - Serializes Float32(5)/Float(12) as kOSSerializeNumber | 31 (0x0400001f).
 *   3. XNU OSUnserializeBinary + OSNumber::unsigned32BitValue():
 *      - Creates OSNumber(size=31, fpValue=nits), whose unsigned32BitValue()
 *        returns plain truncated integer nits (2..500), NOT 16.16 fixed-point!
 *   4. 24A446 AppleARMBacklight::setPropertiesGated (com.apple.driver.AppleARMPlatform):
 *      - Never actuates hardware backlight from `"DisplayBrightness"`.
 */

#include "XringBacklightFixCore.h"
#include "Ktz8866O81aCurveCore.h"

#ifdef XRING_BL_FIX_FREESTANDING_TEST

int xring_bl_fix_freestanding_probe(void);
int xring_bl_fix_freestanding_probe(void)
{
    uint32_t p_fix = 0u;
    uint32_t p_o81a = 0u;
    if (xring_bl_fix_run_selftest(&p_fix) != 0 || p_fix != 12u) {
        return -1;
    }
    if (ktz8866_o81a_run_selftest(&p_o81a) != 0 || p_o81a != 10u) {
        return -2;
    }
    return 0;
}

#else

#include "PlanESiliconOptCore.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/*
 * Proof test 1: Directly reproduces the exact Wave 2.2 bug in PlanESiliconOptCore.h!
 * When CoreBrightness sends DisplayBrightness {"Nits": 500.0f} (100% MAX slider),
 * OSNumber(size=31)::unsigned32BitValue() returns 500 (0x1f4).
 * Plan E fed 500 straight into nits_1616 -> ktz8866_o81a_nits1616_to_level(500, false) == 10!
 */
static void
test_reproduce_wave22_lvl10_bug_in_old_plan_e(void)
{
    const uint32_t nits_samples[] = { 2u, 8u, 40u, 140u, 225u, 345u, 500u };
    for (size_t i = 0; i < sizeof(nits_samples) / sizeof(nits_samples[0]); ++i) {
        struct PlaneBlDictInput old_in = {
            .has_nits = true,
            .nits_1616 = (int32_t)nits_samples[i], /* OSNumber(size=31)::unsigned32BitValue() */
            .has_brightness = true,
            .brightness_raw = (nits_samples[i] == 500u) ? 1u : 0u,
            .has_factor = false,
            .factor_1616 = 0,
        };
        struct PlaneBlDictDecision old_dec;
        plane_bl_parse_display_brightness_dict(&old_in, &old_dec);
        assert(old_dec.kind == PLANE_BL_DICT_USE_NITS1616);
        uint16_t buggy_lvl = ktz8866_o81a_nits1616_to_level(old_dec.effective_nits1616, false);
        /* Every single brightness from 2 nits to 500 nits (100% MAX) collapsed to lvl=10! */
        assert(buggy_lvl == 10u);
    }
}

/*
 * Proof test 2: Verify the Wave 2.3 fix smoothly drives 0% -> 100% (0 -> 1930)
 * when CoreBrightness sends interleaved `brightness-nits` (SInt32 16.16) and
 * async `DisplayBrightness` (Float32 bits=31) dicts, including out-of-order
 * async arrival AFTER `brightness-nits` AND extra trailing `DisplayBrightness` calls!
 */
static void
test_wave23_fix_slider_0_to_100_interleaved(void)
{
    static const uint32_t kMarketingNits[12] = {
        0u, 2u, 8u, 20u, 40u, 75u, 140u, 210u, 290u, 370u, 440u, 500u
    };
    uint16_t hw_level = 1302u;
    uint16_t prev_level = 0u;
    uint32_t hw_requests = 0u;
    uint32_t bl_dict_updates = 0u;

    for (size_t i = 0; i < 12u; ++i) {
        uint32_t nits = kMarketingNits[i];
        int32_t nits1616 = xring_bl_fix_decode_nits_number((uint64_t)(nits << 16), 32u);
        uint16_t target = xring_bl_fix_clamp_to_knob_max(
            ktz8866_o81a_nits1616_to_level(nits1616, false),
            XRING_BL_FIX_NORMAL_MAX_REG, false);
        hw_level = target;
        hw_requests++;

        if (i == 0u) {
            assert(hw_level == 0u);
        } else {
            assert(hw_level > prev_level);
            assert(hw_level != 10u); /* 2 nits -> 63, never crushed to 10 */
        }
        prev_level = hw_level;

        /* Now async DisplayBrightness (Path 2: Brightness/Nits/NitsPhysical as Float32 bits=31) arrives AFTER! */
        xring_bl_fix_dict_obs_t obs = {
            .has_nits = true,
            .nits_u64 = (uint64_t)nits,
            .nits_bits = 31u,
            .has_nits_physical = true,
            .nits_physical_u64 = (uint64_t)nits,
            .nits_physical_bits = 31u,
            .has_brightness = true,
            .brightness_u64 = (nits == 500u) ? 1ULL : 0ULL,
            .brightness_bits = 31u,
            .has_factor = false,
            .factor_u64 = 0ULL,
            .factor_bits = 0u,
            .entry_count = 3u,
        };
        xring_bl_fix_dict_decision_t dec;
        xring_bl_fix_eval_display_brightness_dict(&obs, &dec);

        assert(dec.kind == XRING_BL_FIX_DICT_TELEMETRY_ONLY);
        assert(!dec.actuate_hardware);
        assert(dec.suppress_other_prop_log);
        assert(dec.increment_dict_counter);
        assert(dec.observed_nits1616 == (int32_t)(nits << 16));
        bl_dict_updates++;

        /* Hardware level MUST NOT be touched by DisplayBrightness! */
        assert(hw_level == target);
    }

    /* 100% MAX slider MUST land at exact O81A normal ceiling 1930 (never 10, never 2047 HBM)! */
    assert(hw_level == 1930u);
    assert(hw_requests == 12u);
    assert(bl_dict_updates == 12u);

    /* Simulate 7 trailing DisplayBrightness notifications (exact Wave 2.2 live log ratio 2*738-1469=7) */
    for (uint32_t k = 0; k < 7u; ++k) {
        xring_bl_fix_dict_obs_t stale = {
            .has_nits = true,
            .nits_u64 = 500ULL,
            .nits_bits = 31u,
            .has_nits_physical = true,
            .nits_physical_u64 = 500ULL,
            .nits_physical_bits = 31u,
            .has_brightness = true,
            .brightness_u64 = 1ULL,
            .brightness_bits = 31u,
            .entry_count = 8u, /* Path 3 EDR/HDR 8-key dict */
        };
        xring_bl_fix_dict_decision_t dec;
        xring_bl_fix_eval_display_brightness_dict(&stale, &dec);
        assert(!dec.actuate_hardware);
        assert(dec.observed_nits1616 == (int32_t)(500u << 16));
        bl_dict_updates++;
    }
    assert(hw_level == 1930u);
    assert(bl_dict_updates == 19u);
}

static void
test_ktz8866a_redlines_and_knob_clamping(void)
{
    /* Exhaustive 0x00..0xFF register fence: ONLY 0x04 and 0x05 allowed; 0x08 strictly banned */
    for (uint32_t r = 0u; r < 256u; ++r) {
        bool allow = xring_bl_fix_reg_write_allowed((uint8_t)r);
        assert(allow == (r == 0x04u || r == 0x05u));
    }
    assert(!xring_bl_fix_reg_write_allowed(0x08u));

    /* Knob clamping */
    assert(xring_bl_fix_clamp_to_knob_max(1930u, 1930u, false) == 1930u);
    assert(xring_bl_fix_clamp_to_knob_max(2047u, 2047u, false) == 1930u);
    assert(xring_bl_fix_clamp_to_knob_max(1930u, 1000u, false) == 1000u);
    assert(xring_bl_fix_clamp_to_knob_max(1930u, 0u, false) == 1930u); /* 0 knob = uninitialized safe default */
    assert(xring_bl_fix_clamp_to_knob_max(2047u, 2047u, true) == 2047u);
    assert(xring_bl_fix_clamp_to_knob_max(2047u, 1600u, true) == 1600u);
}

static void
test_nits_number_decoding_all_bitwidths(void)
{
    /* Standard SInt32 (bits=32) 16.16 fixed-point from CoreBrightness brightness-nits */
    assert(xring_bl_fix_decode_nits_number(0x01f40000ULL, 32u) == (int32_t)(500u << 16));
    assert(xring_bl_fix_decode_nits_number(0x008c0000ULL, 32u) == (int32_t)(140u << 16));
    assert(xring_bl_fix_decode_nits_number(0x00020000ULL, 32u) == (int32_t)(2u << 16));
    assert(xring_bl_fix_decode_nits_number(0ULL, 32u) == 0);
    assert(xring_bl_fix_decode_nits_number(0xFFFF0000ULL, 32u) == 0); /* negative int32 -> 0 */

    /* Float32 (bits=31) and Float64 (bits=63) OSNumber truncated plain nits */
    assert(xring_bl_fix_decode_nits_number(500ULL, 31u) == (int32_t)(500u << 16));
    assert(xring_bl_fix_decode_nits_number(345ULL, 31u) == (int32_t)(345u << 16));
    assert(xring_bl_fix_decode_nits_number(2ULL, 63u) == (int32_t)(2u << 16));
    assert(xring_bl_fix_decode_nits_number(0ULL, 31u) == 0);
    /* Over-range / negative-cast float clamp */
    assert(xring_bl_fix_decode_nits_number(999999ULL, 31u) == (int32_t)(1000u << 16));
    assert(xring_bl_fix_decode_nits_number(0xFFFFFFFFULL, 31u) == (int32_t)(1000u << 16));
}

static void
test_diag_dedup_first_8_distinct(void)
{
    xring_bl_fix_diag_dedup_t d;
    memset(&d, 0, sizeof(d));
    uint32_t idx = 0u;

    /* First 8 distinct signatures accepted with 1-based indices 1..8 */
    for (uint32_t i = 0; i < 8u; ++i) {
        uint64_t sig = 0x1000ULL + (uint64_t)i;
        assert(xring_bl_fix_should_log_dict_sample(&d, sig, &idx));
        assert(idx == i + 1u);
        /* Immediate duplicate rejected */
        assert(!xring_bl_fix_should_log_dict_sample(&d, sig, &idx));
    }
    /* Earlier duplicate rejected */
    assert(!xring_bl_fix_should_log_dict_sample(&d, 0x1000ULL, &idx));
    /* 9th distinct signature strictly rejected (hard cap = 8) */
    assert(!xring_bl_fix_should_log_dict_sample(&d, 0x9999ULL, &idx));
    assert(d.count == 8u);
}

int
main(void)
{
    uint32_t p_o81a = 0u;
    int rc_o81a = ktz8866_o81a_run_selftest(&p_o81a);
    assert(rc_o81a == 0 && p_o81a == 10u);

    uint32_t p_fix = 0u;
    int rc_fix = xring_bl_fix_run_selftest(&p_fix);
    assert(rc_fix == 0 && p_fix == 12u);

    test_reproduce_wave22_lvl10_bug_in_old_plan_e();
    test_wave23_fix_slider_0_to_100_interleaved();
    test_ktz8866a_redlines_and_knob_clamping();
    test_nits_number_decoding_all_bitwidths();
    test_diag_dedup_first_8_distinct();

    printf("[TEST_BL_FIX] PASS: o81a=%u/10 bl_fix=%u/12 bug_repro=PASS slider_0_100=PASS redline_0x08=PASS dedup_8=PASS\n",
           p_o81a, p_fix);
    return 0;
}

#endif
