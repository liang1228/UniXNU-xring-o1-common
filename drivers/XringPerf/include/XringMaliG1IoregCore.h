/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringMaliG1IoregCore.h — Freestanding C11 G1 OpenGL ES IORegistry Property Contract
 * for AGXAccelerator (IOAcceleratorES) on iPadOS 27.0.1 (24A446).
 *
 * Binary-verified contract from outputs/ios-gpu-check/g1-gles-contract.md §1.1:
 *   - libGFXShared.dylib (0x24b180be8..0x24b180cb0) reads:
 *       1. IOGLESMetalBundleName = "AppleMetalGLRenderer" (OSString, MANDATORY)
 *       2. IOGLESBundleName      = "AppleMetalGLRenderer" (OSString, MANDATORY)
 *       3. IOGLESDefaultUseMetal = true                   (OSBoolean, MANDATORY)
 *   - Instruments/diagnostic parity:
 *       4. IOGLBundleName        = "AppleMetalGLRenderer" (OSString, parity)
 *   - OpenGLES (0x24b16ee20) defaults EnableDataBufferCleanup to enabled when ABSENT;
 *     MUST NOT publish EnableDataBufferCleanup.
 */
#ifndef XRING_MALI_G1_IOREG_CORE_H
#define XRING_MALI_G1_IOREG_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_MALI_G1_PROP_COUNT          4u
#define XRING_MALI_G1_SELFTEST_COUNT      6u

#define XRING_MALI_G1_KEY_GLES_METAL_BUNDLE "IOGLESMetalBundleName"
#define XRING_MALI_G1_KEY_GLES_BUNDLE       "IOGLESBundleName"
#define XRING_MALI_G1_KEY_GLES_DEFAULT_MTL  "IOGLESDefaultUseMetal"
#define XRING_MALI_G1_KEY_GL_BUNDLE_PARITY  "IOGLBundleName"
#define XRING_MALI_G1_KEY_FORBIDDEN_CLEANUP "EnableDataBufferCleanup"
#define XRING_MALI_G1_VAL_RENDERER_BUNDLE   "AppleMetalGLRenderer"

typedef enum xring_mali_g1_prop_kind {
    XRING_MALI_G1_PROP_STRING = 1u,
    XRING_MALI_G1_PROP_BOOL   = 2u,
} xring_mali_g1_prop_kind_t;

typedef struct xring_mali_g1_prop_spec {
    const char *key;
    xring_mali_g1_prop_kind_t kind;
    const char *str_val;
    bool bool_val;
} xring_mali_g1_prop_spec_t;

typedef struct xring_mali_g1_ioreg_readback {
    const char *gles_metal_bundle;
    const char *gles_bundle;
    bool gles_default_use_metal_present;
    bool gles_default_use_metal_val;
    const char *gl_bundle_parity;
    bool enable_data_buffer_cleanup_present;
} xring_mali_g1_ioreg_readback_t;

static inline bool xring_mali_g1_streq(const char *a, const char *b)
{
    if (!a || !b) {
        return false;
    }
    while (*a && *b) {
        if (*a != *b) {
            return false;
        }
        ++a;
        ++b;
    }
    return (*a == '\0' && *b == '\0');
}

static inline size_t xring_mali_g1_get_specs(xring_mali_g1_prop_spec_t *out, size_t cap)
{
    static const xring_mali_g1_prop_spec_t kSpecs[XRING_MALI_G1_PROP_COUNT] = {
        {
            XRING_MALI_G1_KEY_GLES_METAL_BUNDLE,
            XRING_MALI_G1_PROP_STRING,
            XRING_MALI_G1_VAL_RENDERER_BUNDLE,
            false,
        },
        {
            XRING_MALI_G1_KEY_GLES_BUNDLE,
            XRING_MALI_G1_PROP_STRING,
            XRING_MALI_G1_VAL_RENDERER_BUNDLE,
            false,
        },
        {
            XRING_MALI_G1_KEY_GLES_DEFAULT_MTL,
            XRING_MALI_G1_PROP_BOOL,
            NULL,
            true,
        },
        {
            XRING_MALI_G1_KEY_GL_BUNDLE_PARITY,
            XRING_MALI_G1_PROP_STRING,
            XRING_MALI_G1_VAL_RENDERER_BUNDLE,
            false,
        },
    };
    if (!out || cap < XRING_MALI_G1_PROP_COUNT) {
        return 0u;
    }
    for (size_t i = 0u; i < XRING_MALI_G1_PROP_COUNT; ++i) {
        out[i] = kSpecs[i];
    }
    return XRING_MALI_G1_PROP_COUNT;
}

static inline bool xring_mali_g1_validate_readback(const xring_mali_g1_ioreg_readback_t *rb)
{
    if (!rb) {
        return false;
    }
    if (!xring_mali_g1_streq(rb->gles_metal_bundle, XRING_MALI_G1_VAL_RENDERER_BUNDLE)) {
        return false;
    }
    if (!xring_mali_g1_streq(rb->gles_bundle, XRING_MALI_G1_VAL_RENDERER_BUNDLE)) {
        return false;
    }
    if (!rb->gles_default_use_metal_present || !rb->gles_default_use_metal_val) {
        return false;
    }
    if (!xring_mali_g1_streq(rb->gl_bundle_parity, XRING_MALI_G1_VAL_RENDERER_BUNDLE)) {
        return false;
    }
    if (rb->enable_data_buffer_cleanup_present) {
        return false;
    }
    return true;
}

static inline int xring_mali_g1_run_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;
    xring_mali_g1_prop_spec_t specs[XRING_MALI_G1_PROP_COUNT];

    /* 1. Spec table returns all 4 canonical properties and rejects undersized buffers */
    if (xring_mali_g1_get_specs(specs, 2u) == 0u &&
        xring_mali_g1_get_specs(specs, XRING_MALI_G1_PROP_COUNT) == XRING_MALI_G1_PROP_COUNT) {
        passed++;
    }

    /* 2. Exact key names, types, and values match 24A446 libGFXShared.dylib contract */
    if (xring_mali_g1_streq(specs[0].key, XRING_MALI_G1_KEY_GLES_METAL_BUNDLE) &&
        specs[0].kind == XRING_MALI_G1_PROP_STRING &&
        xring_mali_g1_streq(specs[0].str_val, XRING_MALI_G1_VAL_RENDERER_BUNDLE) &&
        xring_mali_g1_streq(specs[1].key, XRING_MALI_G1_KEY_GLES_BUNDLE) &&
        specs[1].kind == XRING_MALI_G1_PROP_STRING &&
        xring_mali_g1_streq(specs[1].str_val, XRING_MALI_G1_VAL_RENDERER_BUNDLE) &&
        xring_mali_g1_streq(specs[2].key, XRING_MALI_G1_KEY_GLES_DEFAULT_MTL) &&
        specs[2].kind == XRING_MALI_G1_PROP_BOOL &&
        specs[2].bool_val == true &&
        xring_mali_g1_streq(specs[3].key, XRING_MALI_G1_KEY_GL_BUNDLE_PARITY) &&
        specs[3].kind == XRING_MALI_G1_PROP_STRING &&
        xring_mali_g1_streq(specs[3].str_val, XRING_MALI_G1_VAL_RENDERER_BUNDLE)) {
        passed++;
    }

    /* 3. Spec table never publishes EnableDataBufferCleanup */
    bool has_forbidden = false;
    for (size_t i = 0u; i < XRING_MALI_G1_PROP_COUNT; ++i) {
        if (xring_mali_g1_streq(specs[i].key, XRING_MALI_G1_KEY_FORBIDDEN_CLEANUP)) {
            has_forbidden = true;
        }
    }
    if (!has_forbidden) {
        passed++;
    }

    /* 4. Valid complete readback passes */
    xring_mali_g1_ioreg_readback_t ok_rb = {
        XRING_MALI_G1_VAL_RENDERER_BUNDLE,
        XRING_MALI_G1_VAL_RENDERER_BUNDLE,
        true,
        true,
        XRING_MALI_G1_VAL_RENDERER_BUNDLE,
        false,
    };
    if (xring_mali_g1_validate_readback(&ok_rb)) {
        passed++;
    }

    /* 5. Missing IOGLESMetalBundleName or false IOGLESDefaultUseMetal rejected */
    xring_mali_g1_ioreg_readback_t bad_missing = ok_rb;
    bad_missing.gles_metal_bundle = NULL;
    xring_mali_g1_ioreg_readback_t bad_bool = ok_rb;
    bad_bool.gles_default_use_metal_val = false;
    if (!xring_mali_g1_validate_readback(&bad_missing) &&
        !xring_mali_g1_validate_readback(&bad_bool)) {
        passed++;
    }

    /* 6. Setting EnableDataBufferCleanup rejected */
    xring_mali_g1_ioreg_readback_t bad_cleanup = ok_rb;
    bad_cleanup.enable_data_buffer_cleanup_present = true;
    if (!xring_mali_g1_validate_readback(&bad_cleanup) &&
        !xring_mali_g1_validate_readback(NULL)) {
        passed++;
    }

    if (passed_out) {
        *passed_out = passed;
    }
    return (passed == XRING_MALI_G1_SELFTEST_COUNT) ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_MALI_G1_IOREG_CORE_H */
