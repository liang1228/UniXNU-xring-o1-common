/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringImuHidCore.h — Freestanding C11 IMU / Auto-Rotation HID Protocol Core (v2.2)
 *
 * Clean-room implementation for Xiaomi Pad 7S Pro ("violin", O81A, XRING O1)
 * targeting iPadOS 27.0.1 (24A446) arm64e IOHIDEventDriver -> backboardd.
 *
 * Binary-verified against 24A446 kernelcache.decompressed (com.apple.iokit.IOHIDFamily)
 * and 24A446 /usr/libexec/backboardd:
 *   - 3 motion HID roles (all reusing ViolinHidInput's single IOHIDDevice OSMetaClass):
 *       1. Accelerometer     : Sensor 0x20 / 0x73 (post-match stamped {0xFF00, 0x03})
 *       2. Gyrometer         : Sensor 0x20 / 0x76 (post-match stamped {0xFF00, 0x09})
 *       3. DeviceOrientation : Sensor 0x20 / 0x8A (post-match stamped {0x20, 0x8A})
 *   - Sensor-first descriptors with minimal Keyboard opener (Report ID 1: 0x01/0x06,
 *     usages 0x00..0x03 < kHIDUsage_KeyboardA so IOHIDEventDriver never sets Keyboard
 *     event mask) kept intact on `this` throughout ViolinHidInput::start() so
 *     IOHIDInterface::matchPropertyTable() -> provider->matchPropertyTable() attaches
 *     IOHIDEventDriver cleanly; post-match ensureEventDriver() then strips {0x01, 0x06}
 *     from device, IOHIDInterface, and IOHIDEventDriver so the iPadOS virtual keyboard
 *     is NEVER suppressed.
 *   - DeviceOrientation (Report ID 2, 8 bytes) emits BOTH:
 *       * 7x 1-bit discrete kHIDPage_AppleVendorMotion (0xFF0C, binary-verified at
 *         24A446 IOHIDEventDriver::parseDeviceOrientationElement 0xfffffe000a215040)
 *         usages 0x64..0x6A (Ambiguous, Portrait, PortraitUpsideDown, LandscapeLeft,
 *         LandscapeRight, FaceUp, FaceDown; verified against 24A446 backboardd
 *         0x100045f20..30) -> IOHIDEventDriver emits kIOHIDOrientationTypeCMUsage
 *         directly to backboardd even while com.apple.locationd is disabled!
 *       * 3x 16-bit signed TiltX/Y/Z (0x20 / 0x047F..0x0481, 0.1 deg) ->
 *         kIOHIDOrientationTypeTilt.
 *   - Motion events (kIOHIDEventTypeAccelerometer=13, Gyro=20, Orientation=10) receive
 *     an 8-byte LE mach_absolute_time vendorDefinedEvent child (0xFF15 / 0x02).
 *   - Pure integer freestanding C11: zero libc, zero FP/SIMD (-mgeneral-regs-only).
 */

#ifndef XRING_IMU_HID_CORE_H
#define XRING_IMU_HID_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Constants (24A446 IOHIDEventTypes & Binary-Verified Apple Vendor Usages)
 * ========================================================================= */

#define XRING_HID_EVENT_TYPE_VENDOR_DEFINED 1U
#define XRING_HID_EVENT_TYPE_ORIENTATION    10U
#define XRING_HID_EVENT_TYPE_DIGITIZER      11U
#define XRING_HID_EVENT_TYPE_ALS            12U
#define XRING_HID_EVENT_TYPE_ACCELEROMETER  13U
#define XRING_HID_EVENT_TYPE_GYRO           20U

#define XRING_HID_PAGE_GENERIC_DESKTOP      0x0001U
#define XRING_HID_USAGE_GD_MOUSE            0x0002U
#define XRING_HID_USAGE_GD_KEYBOARD         0x0006U

#define XRING_HID_PAGE_CONSUMER             0x000CU
#define XRING_HID_USAGE_CSMR_CONTROL        0x0001U

#define XRING_HID_PAGE_DIGITIZER            0x000DU
#define XRING_HID_USAGE_DIG_TOUCHSCREEN     0x0004U

#define XRING_HID_PAGE_SENSOR               0x0020U
#define XRING_HID_USAGE_SNSR_ACCEL_3D       0x0073U
#define XRING_HID_USAGE_SNSR_GYRO_3D        0x0076U
#define XRING_HID_USAGE_SNSR_DEV_ORIENT     0x008AU

#define XRING_HID_PAGE_APPLE_VENDOR         0xFF00U
#define XRING_HID_USAGE_APPLE_ACCEL         0x0003U
#define XRING_HID_USAGE_APPLE_GYRO          0x0009U

/*
 * Binary-verified in 24A446 kernelcache.decompressed:
 *   IOHIDEventDriver::parseDeviceOrientationElement (0xfffffe000a214fd8):
 *     mov w8, #65292 (=0xFF0C); cmp usagePage, w8; sub w8, usage, #100 (=0x64); cmp w8, #7
 *   backboardd (0x100045f20..0x100045f30 & 0x100037d84..0x100037d94):
 *     UIDeviceOrientation 1..6 -> (orient - 1) + 0x65 (= 0x65..0x6A), else 0x64
 */
#define XRING_HID_PAGE_APPLE_VENDOR_MOTION      0xFF0CU
#define XRING_HID_USAGE_AVM_ORIENT_AMBIGUOUS    0x0064U /* bit 0: Unknown/Ambiguous (0) */
#define XRING_HID_USAGE_AVM_ORIENT_PORTRAIT     0x0065U /* bit 1: Portrait (1) */
#define XRING_HID_USAGE_AVM_ORIENT_PORTRAIT_UD  0x0066U /* bit 2: PortraitUpsideDown (2) */
#define XRING_HID_USAGE_AVM_ORIENT_LANDSCAPE_L  0x0067U /* bit 3: LandscapeLeft (3) */
#define XRING_HID_USAGE_AVM_ORIENT_LANDSCAPE_R  0x0068U /* bit 4: LandscapeRight (4) */
#define XRING_HID_USAGE_AVM_ORIENT_FACE_UP      0x0069U /* bit 5: FaceUp (5) */
#define XRING_HID_USAGE_AVM_ORIENT_FACE_DOWN    0x006AU /* bit 6: FaceDown (6) */
#define XRING_HID_AVM_ORIENT_USAGE_COUNT        7U

#define XRING_HID_PAGE_APPLE_VENDOR_SENSOR  0xFF15U
#define XRING_HID_USAGE_APPLE_TIMESYNC_TS   0x0002U

#define XRING_HID_MOTION_REPORT_ID_KBD      1U
#define XRING_HID_MOTION_REPORT_ID_DATA     2U
#define XRING_HID_MOTION_REPORT_BYTES       7U /* Accel/Gyro: [rid=2, i16_x, i16_y, i16_z] */
#define XRING_HID_ORIENT_CM_REPORT_BYTES    8U /* Orient: [rid=2, cm_bits, i16_tx, i16_ty, i16_tz] */
#define XRING_HID_TIMESYNC_PAYLOAD_BYTES    8U /* u64 LE mach_absolute_time */

#define XRING_IMU_MAX_ABS_MG                32000
#define XRING_IMU_MAX_ABS_DDPS              32000
#define XRING_IMU_MAX_ABS_TILT_DDEG         1800

/* 4-way iPadOS orientation presets (matches COM4 sensors.orient <0..3>) */
typedef enum {
    XRING_ORIENT_PRESET_PORTRAIT            = 0U, /* Home bottom:  (    0, -1000, 0) mg -> 0x65 */
    XRING_ORIENT_PRESET_LANDSCAPE_LEFT      = 1U, /* Left edge dn: (-1000,     0, 0) mg -> 0x67 */
    XRING_ORIENT_PRESET_PORTRAIT_UPSIDEDOWN = 2U, /* Top edge dn:  (    0, +1000, 0) mg -> 0x66 */
    XRING_ORIENT_PRESET_LANDSCAPE_RIGHT     = 3U, /* Right edge dn:(+1000,     0, 0) mg -> 0x68 */
    XRING_ORIENT_PRESET_COUNT               = 4U
} xring_orient_preset_t;

/* Discrete Apple CMDeviceOrientation / UIDeviceOrientation states (maps 1:1 to 0xFF0C / 0x64..0x6A) */
typedef enum {
    XRING_CM_ORIENT_AMBIGUOUS           = 0U, /* 0x64 (bit 0) */
    XRING_CM_ORIENT_PORTRAIT            = 1U, /* 0x65 (bit 1) */
    XRING_CM_ORIENT_PORTRAIT_UPSIDEDOWN = 2U, /* 0x66 (bit 2) */
    XRING_CM_ORIENT_LANDSCAPE_LEFT      = 3U, /* 0x67 (bit 3) */
    XRING_CM_ORIENT_LANDSCAPE_RIGHT     = 4U, /* 0x68 (bit 4) */
    XRING_CM_ORIENT_FACE_UP             = 5U, /* 0x69 (bit 5) */
    XRING_CM_ORIENT_FACE_DOWN           = 6U, /* 0x6A (bit 6) */
    XRING_CM_ORIENT_COUNT               = 7U
} xring_cm_orient_t;

typedef struct {
    int32_t ax_mg;
    int32_t ay_mg;
    int32_t az_mg;
    int32_t gx_ddps;
    int32_t gy_ddps;
    int32_t gz_ddps;
    int32_t tilt_x_ddeg;
    int32_t tilt_y_ddeg;
    int32_t tilt_z_ddeg;
    uint8_t preset;     /* xring_orient_preset_t (0..3) */
    uint8_t cm_orient;  /* xring_cm_orient_t (0..6 -> 0xFF0C usage 0x64..0x6A) */
} xring_imu_motion_sample_t;

/* =========================================================================
 * 2. Sensor-First Motion HID Report Descriptors (with Post-Match Kbd Opener)
 * ========================================================================= */

/*
 * Accelerometer3D (65 bytes; Report ID 2 = 7 bytes, Report ID 1 = 2 bytes):
 *   Collection 1 (Report ID 2, PRIMARY): Sensor (0x20) / Accelerometer3D (0x73)
 *     0x0453 AccelX, 0x0454 AccelY, 0x0455 AccelZ, 16-bit signed, Unit Exponent -3 (milli-g)
 *   Collection 2 (Report ID 1, OPENER): Generic Desktop / Keyboard (0x01/0x06)
 *     Usages 0x00..0x03 (< kHIDUsage_KeyboardA=0x04) so IOHIDEventDriver matches via
 *     {0x01, 0x06} in DeviceUsagePairs while leaving _keyboard.elements == NULL;
 *     {0x01, 0x06} is stripped post-match in ensureEventDriver().
 */
static const uint8_t XRING_HID_DESC_MOTION_ACCEL[65] = {
    /* Collection 1 (PRIMARY): Sensor / Accelerometer3D (Report ID 2, 6 bytes payload) */
    0x05U, 0x20U,       /* Usage Page (Sensor = 0x0020) */
    0x09U, 0x73U,       /* Usage (Accelerometer3D = 0x0073) */
    0xA1U, 0x01U,       /* Collection (Application) */
    0x85U, 0x02U,       /*   Report ID (2) */
    0x16U, 0x00U, 0x80U,/*   Logical Minimum (-32768) */
    0x26U, 0xFFU, 0x7FU,/*   Logical Maximum (32767) */
    0x55U, 0x0DU,       /*   Unit Exponent (-3, 4-bit two's complement = 0x0D) */
    0x75U, 0x10U,       /*   Report Size (16) */
    0x95U, 0x03U,       /*   Report Count (3) */
    0x0AU, 0x53U, 0x04U,/*   Usage (Data: Motion Acceleration Axis X = 0x0453) */
    0x0AU, 0x54U, 0x04U,/*   Usage (Data: Motion Acceleration Axis Y = 0x0454) */
    0x0AU, 0x55U, 0x04U,/*   Usage (Data: Motion Acceleration Axis Z = 0x0455) */
    0x81U, 0x02U,       /*   Input (Data,Var,Abs) */
    0xC0U,              /* End Collection */

    /* Collection 2 (OPENER): Generic Desktop / Keyboard (Report ID 1, 1 byte payload) */
    0x05U, 0x01U,       /* Usage Page (Generic Desktop) */
    0x09U, 0x06U,       /* Usage (Keyboard) */
    0xA1U, 0x01U,       /* Collection (Application) */
    0x85U, 0x01U,       /*   Report ID (1) */
    0x05U, 0x07U,       /*   Usage Page (Keyboard/Keypad) */
    0x19U, 0x00U,       /*   Usage Minimum (0x00) */
    0x29U, 0x03U,       /*   Usage Maximum (0x03 < kHIDUsage_KeyboardA) */
    0x15U, 0x00U,       /*   Logical Minimum (0) */
    0x25U, 0x01U,       /*   Logical Maximum (1) */
    0x55U, 0x00U,       /*   Unit Exponent (0) */
    0x75U, 0x01U,       /*   Report Size (1) */
    0x95U, 0x04U,       /*   Report Count (4) */
    0x81U, 0x02U,       /*   Input (Data,Var,Abs) */
    0x75U, 0x04U,       /*   Report Size (4) */
    0x95U, 0x01U,       /*   Report Count (1) */
    0x81U, 0x03U,       /*   Input (Const,Var,Abs) */
    0xC0U               /* End Collection */
};

/*
 * Gyrometer3D (65 bytes; Report ID 2 = 7 bytes, Report ID 1 = 2 bytes):
 *   Collection 1 (Report ID 2, PRIMARY): Sensor (0x20) / Gyrometer3D (0x76)
 *     0x0457 AngularVelX, 0x0458 AngularVelY, 0x0459 AngularVelZ, 16-bit signed, Unit Exponent -1 (0.1 dps)
 *   Collection 2 (Report ID 1, OPENER): Generic Desktop / Keyboard (0x01/0x06)
 */
static const uint8_t XRING_HID_DESC_MOTION_GYRO[65] = {
    /* Collection 1 (PRIMARY): Sensor / Gyrometer3D (Report ID 2, 6 bytes payload) */
    0x05U, 0x20U,       /* Usage Page (Sensor = 0x0020) */
    0x09U, 0x76U,       /* Usage (Gyrometer3D = 0x0076) */
    0xA1U, 0x01U,       /* Collection (Application) */
    0x85U, 0x02U,       /*   Report ID (2) */
    0x16U, 0x00U, 0x80U,/*   Logical Minimum (-32768) */
    0x26U, 0xFFU, 0x7FU,/*   Logical Maximum (32767) */
    0x55U, 0x0FU,       /*   Unit Exponent (-1, 4-bit two's complement = 0x0F) */
    0x75U, 0x10U,       /*   Report Size (16) */
    0x95U, 0x03U,       /*   Report Count (3) */
    0x0AU, 0x57U, 0x04U,/*   Usage (Data: Motion Angular Velocity X = 0x0457) */
    0x0AU, 0x58U, 0x04U,/*   Usage (Data: Motion Angular Velocity Y = 0x0458) */
    0x0AU, 0x59U, 0x04U,/*   Usage (Data: Motion Angular Velocity Z = 0x0459) */
    0x81U, 0x02U,       /*   Input (Data,Var,Abs) */
    0xC0U,              /* End Collection */

    /* Collection 2 (OPENER): Generic Desktop / Keyboard (Report ID 1, 1 byte payload) */
    0x05U, 0x01U,
    0x09U, 0x06U,
    0xA1U, 0x01U,
    0x85U, 0x01U,
    0x05U, 0x07U,
    0x19U, 0x00U,
    0x29U, 0x03U,
    0x15U, 0x00U,
    0x25U, 0x01U,
    0x55U, 0x00U,
    0x75U, 0x01U,
    0x95U, 0x04U,
    0x81U, 0x02U,
    0x75U, 0x04U,
    0x95U, 0x01U,
    0x81U, 0x03U,
    0xC0U
};

/*
 * DeviceOrientation (92 bytes; Report ID 2 = 8 bytes, Report ID 1 = 2 bytes):
 *   Collection 1 (Report ID 2, PRIMARY): Sensor (0x20) / DeviceOrientation (0x8A)
 *     - Byte 1 (bits 0..6): kHIDPage_AppleVendorMotion (0xFF0C) discrete usages
 *       0x64..0x6A (Ambiguous, Portrait, PortraitUpsideDown, LandscapeLeft,
 *       LandscapeRight, FaceUp, FaceDown) + 1 pad bit -> kIOHIDOrientationTypeCMUsage
 *       (rising edge 0->1 triggers IOHIDEventDriver::handleDeviceOrientationReport).
 *     - Bytes 2..7: 0x20 / 0x047F TiltX, 0x0480 TiltY, 0x0481 TiltZ, 16-bit signed
 *       [-1800, 1800], Unit Exponent -1 (0.1 deg) -> kIOHIDOrientationTypeTilt.
 *   Collection 2 (Report ID 1, OPENER): Generic Desktop / Keyboard (0x01/0x06)
 */
static const uint8_t XRING_HID_DESC_MOTION_ORIENT[92] = {
    /* Collection 1 (PRIMARY): Sensor / DeviceOrientation (Report ID 2, 7 bytes payload) */
    0x05U, 0x20U,       /* Usage Page (Sensor = 0x0020) */
    0x09U, 0x8AU,       /* Usage (DeviceOrientation = 0x008A) */
    0xA1U, 0x01U,       /* Collection (Application) */
    0x85U, 0x02U,       /*   Report ID (2) */

    /* Part A: 7x 1-bit discrete CMUsage flags on kHIDPage_AppleVendorMotion (0xFF0C) + 1 pad bit */
    0x06U, 0x0CU, 0xFFU,/*   Usage Page (AppleVendorMotion = 0xFF0C) */
    0x19U, 0x64U,       /*   Usage Minimum (0x64 = Ambiguous) */
    0x29U, 0x6AU,       /*   Usage Maximum (0x6A = FaceDown) */
    0x15U, 0x00U,       /*   Logical Minimum (0) */
    0x25U, 0x01U,       /*   Logical Maximum (1) */
    0x55U, 0x00U,       /*   Unit Exponent (0) */
    0x75U, 0x01U,       /*   Report Size (1) */
    0x95U, 0x07U,       /*   Report Count (7) */
    0x81U, 0x02U,       /*   Input (Data,Var,Abs) */
    0x75U, 0x01U,       /*   Report Size (1) */
    0x95U, 0x01U,       /*   Report Count (1) */
    0x81U, 0x03U,       /*   Input (Const,Var,Abs) -- byte align */

    /* Part B: 3x 16-bit signed TiltX/Y/Z on Sensor page (0x20 / 0x047F..0x0481) */
    0x05U, 0x20U,       /*   Usage Page (Sensor = 0x0020) */
    0x16U, 0xF8U, 0xF8U,/*   Logical Minimum (-1800 = 0xF8F8) */
    0x26U, 0x08U, 0x07U,/*   Logical Maximum (+1800 = 0x0708) */
    0x55U, 0x0FU,       /*   Unit Exponent (-1, 0.1 deg) */
    0x75U, 0x10U,       /*   Report Size (16) */
    0x95U, 0x03U,       /*   Report Count (3) */
    0x0AU, 0x7FU, 0x04U,/*   Usage (Data: Orientation Tilt X = 0x047F) */
    0x0AU, 0x80U, 0x04U,/*   Usage (Data: Orientation Tilt Y = 0x0480) */
    0x0AU, 0x81U, 0x04U,/*   Usage (Data: Orientation Tilt Z = 0x0481) */
    0x81U, 0x02U,       /*   Input (Data,Var,Abs) */
    0xC0U,              /* End Collection */

    /* Collection 2 (OPENER): Generic Desktop / Keyboard (Report ID 1, 1 byte payload) */
    0x05U, 0x01U,
    0x09U, 0x06U,
    0xA1U, 0x01U,
    0x85U, 0x01U,
    0x05U, 0x07U,
    0x19U, 0x00U,
    0x29U, 0x03U,
    0x15U, 0x00U,
    0x25U, 0x01U,
    0x55U, 0x00U,
    0x75U, 0x01U,
    0x95U, 0x04U,
    0x81U, 0x02U,
    0x75U, 0x04U,
    0x95U, 0x01U,
    0x81U, 0x03U,
    0xC0U
};

/* =========================================================================
 * 3. Pure Integer Helpers: Clamp, Discrete CMUsage Mapping, Report Encoding
 * ========================================================================= */

static inline int32_t xring_imu_clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline int32_t xring_imu_abs_i32(int32_t v)
{
    return (v < 0) ? (int32_t)(0U - (uint32_t)v) : v;
}

static inline uint32_t xring_imu_cm_orient_from_preset(uint32_t preset)
{
    switch (preset) {
        case XRING_ORIENT_PRESET_PORTRAIT:
            return (uint32_t)XRING_CM_ORIENT_PORTRAIT;
        case XRING_ORIENT_PRESET_LANDSCAPE_LEFT:
            return (uint32_t)XRING_CM_ORIENT_LANDSCAPE_LEFT;
        case XRING_ORIENT_PRESET_PORTRAIT_UPSIDEDOWN:
            return (uint32_t)XRING_CM_ORIENT_PORTRAIT_UPSIDEDOWN;
        case XRING_ORIENT_PRESET_LANDSCAPE_RIGHT:
            return (uint32_t)XRING_CM_ORIENT_LANDSCAPE_RIGHT;
        default:
            return (uint32_t)XRING_CM_ORIENT_AMBIGUOUS;
    }
}

static inline uint32_t xring_imu_cm_orient_from_accel_mg(int32_t ax_mg, int32_t ay_mg, int32_t az_mg)
{
    int32_t abs_x = xring_imu_abs_i32(ax_mg);
    int32_t abs_y = xring_imu_abs_i32(ay_mg);
    int32_t abs_z = xring_imu_abs_i32(az_mg);

    if (abs_z >= 700 && abs_z > abs_x && abs_z > abs_y) {
        /* Apple CoreMotion right-handed frame (+Z out of screen): FaceUp -> gravity along -Z (az < 0) */
        return (az_mg < 0) ? (uint32_t)XRING_CM_ORIENT_FACE_UP
                           : (uint32_t)XRING_CM_ORIENT_FACE_DOWN;
    }
    if (abs_x >= abs_y && abs_x >= 300) {
        return (ax_mg < 0) ? (uint32_t)XRING_CM_ORIENT_LANDSCAPE_LEFT
                           : (uint32_t)XRING_CM_ORIENT_LANDSCAPE_RIGHT;
    }
    if (abs_y >= 300) {
        return (ay_mg < 0) ? (uint32_t)XRING_CM_ORIENT_PORTRAIT
                           : (uint32_t)XRING_CM_ORIENT_PORTRAIT_UPSIDEDOWN;
    }
    return (uint32_t)XRING_CM_ORIENT_AMBIGUOUS;
}

static inline uint32_t xring_imu_cm_usage_from_orient(uint32_t cm_orient)
{
    if (cm_orient >= XRING_CM_ORIENT_COUNT) {
        return XRING_HID_USAGE_AVM_ORIENT_AMBIGUOUS;
    }
    return XRING_HID_USAGE_AVM_ORIENT_AMBIGUOUS + cm_orient;
}

static inline uint8_t xring_imu_cm_bitmask_from_orient(uint32_t cm_orient)
{
    if (cm_orient >= XRING_CM_ORIENT_COUNT) {
        return 0x01U; /* Ambiguous fallback */
    }
    return (uint8_t)(1U << cm_orient);
}

static inline int xring_imu_sample_from_preset(uint32_t preset, xring_imu_motion_sample_t *out)
{
    if (out == NULL || preset >= XRING_ORIENT_PRESET_COUNT) {
        return -1;
    }
    out->gx_ddps   = 0;
    out->gy_ddps   = 0;
    out->gz_ddps   = 0;
    out->preset    = (uint8_t)preset;
    out->cm_orient = (uint8_t)xring_imu_cm_orient_from_preset(preset);
    switch (preset) {
        case XRING_ORIENT_PRESET_PORTRAIT:
            out->ax_mg = 0;     out->ay_mg = -1000; out->az_mg = 0;
            out->tilt_x_ddeg = 0;    out->tilt_y_ddeg = -900; out->tilt_z_ddeg = 0;
            break;
        case XRING_ORIENT_PRESET_LANDSCAPE_LEFT:
            out->ax_mg = -1000; out->ay_mg = 0;     out->az_mg = 0;
            out->tilt_x_ddeg = -900; out->tilt_y_ddeg = 0;    out->tilt_z_ddeg = 0;
            break;
        case XRING_ORIENT_PRESET_PORTRAIT_UPSIDEDOWN:
            out->ax_mg = 0;     out->ay_mg = 1000;  out->az_mg = 0;
            out->tilt_x_ddeg = 0;    out->tilt_y_ddeg = 900;  out->tilt_z_ddeg = 0;
            break;
        case XRING_ORIENT_PRESET_LANDSCAPE_RIGHT:
        default:
            out->ax_mg = 1000;  out->ay_mg = 0;     out->az_mg = 0;
            out->tilt_x_ddeg = 900;  out->tilt_y_ddeg = 0;    out->tilt_z_ddeg = 0;
            break;
    }
    return 0;
}

static inline int xring_imu_sample_from_accel_mg(int32_t ax_mg, int32_t ay_mg, int32_t az_mg,
                                                 xring_imu_motion_sample_t *out)
{
    if (out == NULL) {
        return -1;
    }
    ax_mg = xring_imu_clamp_i32(ax_mg, -XRING_IMU_MAX_ABS_MG, XRING_IMU_MAX_ABS_MG);
    ay_mg = xring_imu_clamp_i32(ay_mg, -XRING_IMU_MAX_ABS_MG, XRING_IMU_MAX_ABS_MG);
    az_mg = xring_imu_clamp_i32(az_mg, -XRING_IMU_MAX_ABS_MG, XRING_IMU_MAX_ABS_MG);

    out->ax_mg   = ax_mg;
    out->ay_mg   = ay_mg;
    out->az_mg   = az_mg;
    out->gx_ddps = 0;
    out->gy_ddps = 0;
    out->gz_ddps = 0;

    /* Linear integer tilt approximation: +/-1000 mg -> +/-900 (90.0 deg), clamped [-1800, 1800] */
    out->tilt_x_ddeg = xring_imu_clamp_i32((ax_mg * 9) / 10, -XRING_IMU_MAX_ABS_TILT_DDEG, XRING_IMU_MAX_ABS_TILT_DDEG);
    out->tilt_y_ddeg = xring_imu_clamp_i32((ay_mg * 9) / 10, -XRING_IMU_MAX_ABS_TILT_DDEG, XRING_IMU_MAX_ABS_TILT_DDEG);
    out->tilt_z_ddeg = xring_imu_clamp_i32((az_mg * 9) / 10, -XRING_IMU_MAX_ABS_TILT_DDEG, XRING_IMU_MAX_ABS_TILT_DDEG);

    int32_t abs_x = xring_imu_abs_i32(ax_mg);
    int32_t abs_y = xring_imu_abs_i32(ay_mg);
    if (abs_x >= abs_y && abs_x >= 300) {
        out->preset = (ax_mg < 0) ? (uint8_t)XRING_ORIENT_PRESET_LANDSCAPE_LEFT
                                  : (uint8_t)XRING_ORIENT_PRESET_LANDSCAPE_RIGHT;
    } else if (abs_y >= 300) {
        out->preset = (ay_mg < 0) ? (uint8_t)XRING_ORIENT_PRESET_PORTRAIT
                                  : (uint8_t)XRING_ORIENT_PRESET_PORTRAIT_UPSIDEDOWN;
    } else {
        out->preset = (uint8_t)XRING_ORIENT_PRESET_PORTRAIT;
    }
    out->cm_orient = (uint8_t)xring_imu_cm_orient_from_accel_mg(ax_mg, ay_mg, az_mg);
    return 0;
}

static inline void xring_imu_put_i16_le(uint8_t *dst, int16_t v)
{
    uint16_t u = (uint16_t)v;
    dst[0] = (uint8_t)(u & 0xFFU);
    dst[1] = (uint8_t)((u >> 8U) & 0xFFU);
}

static inline int16_t xring_imu_get_i16_le(const uint8_t *src)
{
    uint16_t u = (uint16_t)((uint16_t)src[0] | ((uint16_t)src[1] << 8U));
    return (int16_t)u;
}

static inline int xring_imu_hid_encode_3axis_report(uint8_t out[XRING_HID_MOTION_REPORT_BYTES],
                                                    int32_t x, int32_t y, int32_t z,
                                                    int32_t max_abs)
{
    if (out == NULL || max_abs <= 0 || max_abs > 32767) {
        return -1;
    }
    out[0] = (uint8_t)XRING_HID_MOTION_REPORT_ID_DATA;
    xring_imu_put_i16_le(&out[1], (int16_t)xring_imu_clamp_i32(x, -max_abs, max_abs));
    xring_imu_put_i16_le(&out[3], (int16_t)xring_imu_clamp_i32(y, -max_abs, max_abs));
    xring_imu_put_i16_le(&out[5], (int16_t)xring_imu_clamp_i32(z, -max_abs, max_abs));
    return 0;
}

static inline int xring_imu_hid_encode_accel_report(uint8_t out[XRING_HID_MOTION_REPORT_BYTES],
                                                    int32_t ax_mg, int32_t ay_mg, int32_t az_mg)
{
    return xring_imu_hid_encode_3axis_report(out, ax_mg, ay_mg, az_mg, XRING_IMU_MAX_ABS_MG);
}

static inline int xring_imu_hid_encode_gyro_report(uint8_t out[XRING_HID_MOTION_REPORT_BYTES],
                                                   int32_t gx_ddps, int32_t gy_ddps, int32_t gz_ddps)
{
    return xring_imu_hid_encode_3axis_report(out, gx_ddps, gy_ddps, gz_ddps, XRING_IMU_MAX_ABS_DDPS);
}

static inline int xring_imu_hid_encode_orient_report(uint8_t out[XRING_HID_MOTION_REPORT_BYTES],
                                                     int32_t tx_ddeg, int32_t ty_ddeg, int32_t tz_ddeg)
{
    return xring_imu_hid_encode_3axis_report(out, tx_ddeg, ty_ddeg, tz_ddeg, XRING_IMU_MAX_ABS_TILT_DDEG);
}

/*
 * Build 8-byte DeviceOrientation HID report (Report ID 2) matching XRING_HID_DESC_MOTION_ORIENT:
 *   [0]    = 0x02 (Report ID)
 *   [1]    = one-hot bitmask (bits 0..6 -> 0xFF0C usages 0x64..0x6A, bit 7 = 0)
 *   [2..3] = int16 LE TiltX (0.1 deg, clamped [-1800, 1800])
 *   [4..5] = int16 LE TiltY (0.1 deg, clamped [-1800, 1800])
 *   [6..7] = int16 LE TiltZ (0.1 deg, clamped [-1800, 1800])
 */
static inline int xring_imu_build_orient_report(uint8_t out[XRING_HID_ORIENT_CM_REPORT_BYTES],
                                                uint32_t cm_orient,
                                                int32_t tx_ddeg, int32_t ty_ddeg, int32_t tz_ddeg)
{
    if (out == NULL || cm_orient >= XRING_CM_ORIENT_COUNT) {
        return -1;
    }
    out[0] = (uint8_t)XRING_HID_MOTION_REPORT_ID_DATA;
    out[1] = xring_imu_cm_bitmask_from_orient(cm_orient);
    xring_imu_put_i16_le(&out[2], (int16_t)xring_imu_clamp_i32(tx_ddeg, -XRING_IMU_MAX_ABS_TILT_DDEG, XRING_IMU_MAX_ABS_TILT_DDEG));
    xring_imu_put_i16_le(&out[4], (int16_t)xring_imu_clamp_i32(ty_ddeg, -XRING_IMU_MAX_ABS_TILT_DDEG, XRING_IMU_MAX_ABS_TILT_DDEG));
    xring_imu_put_i16_le(&out[6], (int16_t)xring_imu_clamp_i32(tz_ddeg, -XRING_IMU_MAX_ABS_TILT_DDEG, XRING_IMU_MAX_ABS_TILT_DDEG));
    return 0;
}

static inline int xring_imu_hid_encode_timesync_payload(uint8_t out[XRING_HID_TIMESYNC_PAYLOAD_BYTES],
                                                        uint64_t mach_abs_time)
{
    if (out == NULL) {
        return -1;
    }
    for (unsigned i = 0U; i < 8U; ++i) {
        out[i] = (uint8_t)((mach_abs_time >> (i * 8U)) & 0xFFU);
    }
    return 0;
}

static inline bool xring_imu_hid_event_needs_timesync(uint32_t event_type)
{
    return (event_type == XRING_HID_EVENT_TYPE_ACCELEROMETER) ||
           (event_type == XRING_HID_EVENT_TYPE_GYRO) ||
           (event_type == XRING_HID_EVENT_TYPE_ORIENTATION);
}

/* =========================================================================
 * 4. ViolinHidInput Pre-Match / Post-Match Usage-Pair Stripping Policy
 *
 * Shared directly between ViolinHidInput.cpp (arm64e kernel) and Host TDD so
 * the premature-strip bug from v1.1 can never regress:
 *   - Inside ViolinHidInput::start() (event_driver_matched == false), NO role
 *     may strip {0x01, 0x06} because IOHIDInterface::matchPropertyTable()
 *     delegates directly to provider->matchPropertyTable() (this).
 *   - Once ensureEventDriver() confirms IOHIDEventDriver is attached
 *     (event_driver_matched == true), Motion roles and undocked Pogo strip
 *     {0x01, 0x06} from device, IOHIDInterface, and IOHIDEventDriver.
 * ========================================================================= */

typedef enum {
    XRING_HID_ROLE_TOUCH         = 0U,
    XRING_HID_ROLE_BUTTONS       = 1U,
    XRING_HID_ROLE_POGO          = 2U,
    XRING_HID_ROLE_MOTION_ACCEL  = 3U,
    XRING_HID_ROLE_MOTION_GYRO   = 4U,
    XRING_HID_ROLE_MOTION_ORIENT = 5U,
    XRING_HID_ROLE_COUNT         = 6U
} xring_hid_role_t;

typedef struct {
    uint32_t usage_page;
    uint32_t usage;
} xring_hid_usage_pair_t;

typedef struct {
    uint32_t               primary_page;
    uint32_t               primary_usage;
    uint32_t               pair_count;
    xring_hid_usage_pair_t pairs[4];
    bool                   strip_keyboard_props;
} xring_hid_role_usage_plan_t;

static inline bool xring_hid_should_strip_usage_in_start(xring_hid_role_t role)
{
    (void)role;
    /* NEVER strip {0x01, 0x06} inside ViolinHidInput::start() before IOHIDEventDriver matches! */
    return false;
}

static inline int xring_hid_compute_usage_plan(xring_hid_role_t role,
                                               bool event_driver_matched,
                                               bool pogo_docked,
                                               xring_hid_role_usage_plan_t *out)
{
    if (out == NULL || (uint32_t)role >= (uint32_t)XRING_HID_ROLE_COUNT) {
        return -1;
    }
    out->primary_page         = 0U;
    out->primary_usage        = 0U;
    out->pair_count           = 0U;
    out->strip_keyboard_props = false;
    for (unsigned i = 0U; i < 4U; ++i) {
        out->pairs[i].usage_page = 0U;
        out->pairs[i].usage      = 0U;
    }

    if (!event_driver_matched) {
        /* Pre-match state (ViolinHidInput::start()): keep {0x01, 0x06} intact for IOHIDEventDriver matching */
        switch (role) {
            case XRING_HID_ROLE_TOUCH:
                out->primary_page = XRING_HID_PAGE_DIGITIZER;
                out->primary_usage = XRING_HID_USAGE_DIG_TOUCHSCREEN;
                out->pairs[0].usage_page = XRING_HID_PAGE_DIGITIZER;
                out->pairs[0].usage      = XRING_HID_USAGE_DIG_TOUCHSCREEN;
                out->pairs[1].usage_page = XRING_HID_PAGE_GENERIC_DESKTOP;
                out->pairs[1].usage      = XRING_HID_USAGE_GD_KEYBOARD;
                out->pair_count = 2U;
                break;
            case XRING_HID_ROLE_BUTTONS:
                out->primary_page = XRING_HID_PAGE_CONSUMER;
                out->primary_usage = XRING_HID_USAGE_CSMR_CONTROL;
                out->pairs[0].usage_page = XRING_HID_PAGE_CONSUMER;
                out->pairs[0].usage      = XRING_HID_USAGE_CSMR_CONTROL;
                out->pairs[1].usage_page = XRING_HID_PAGE_GENERIC_DESKTOP;
                out->pairs[1].usage      = XRING_HID_USAGE_GD_KEYBOARD;
                out->pair_count = 2U;
                break;
            case XRING_HID_ROLE_POGO:
                out->primary_page = XRING_HID_PAGE_CONSUMER;
                out->primary_usage = XRING_HID_USAGE_CSMR_CONTROL;
                out->pairs[0].usage_page = XRING_HID_PAGE_CONSUMER;
                out->pairs[0].usage      = XRING_HID_USAGE_CSMR_CONTROL;
                out->pairs[1].usage_page = XRING_HID_PAGE_GENERIC_DESKTOP;
                out->pairs[1].usage      = XRING_HID_USAGE_GD_MOUSE;
                out->pairs[2].usage_page = XRING_HID_PAGE_GENERIC_DESKTOP;
                out->pairs[2].usage      = XRING_HID_USAGE_GD_KEYBOARD;
                out->pair_count = 3U;
                break;
            case XRING_HID_ROLE_MOTION_ACCEL:
                out->primary_page = XRING_HID_PAGE_SENSOR;
                out->primary_usage = XRING_HID_USAGE_SNSR_ACCEL_3D;
                out->pairs[0].usage_page = XRING_HID_PAGE_SENSOR;
                out->pairs[0].usage      = XRING_HID_USAGE_SNSR_ACCEL_3D;
                out->pairs[1].usage_page = XRING_HID_PAGE_GENERIC_DESKTOP;
                out->pairs[1].usage      = XRING_HID_USAGE_GD_KEYBOARD;
                out->pair_count = 2U;
                break;
            case XRING_HID_ROLE_MOTION_GYRO:
                out->primary_page = XRING_HID_PAGE_SENSOR;
                out->primary_usage = XRING_HID_USAGE_SNSR_GYRO_3D;
                out->pairs[0].usage_page = XRING_HID_PAGE_SENSOR;
                out->pairs[0].usage      = XRING_HID_USAGE_SNSR_GYRO_3D;
                out->pairs[1].usage_page = XRING_HID_PAGE_GENERIC_DESKTOP;
                out->pairs[1].usage      = XRING_HID_USAGE_GD_KEYBOARD;
                out->pair_count = 2U;
                break;
            case XRING_HID_ROLE_MOTION_ORIENT:
            default:
                out->primary_page = XRING_HID_PAGE_SENSOR;
                out->primary_usage = XRING_HID_USAGE_SNSR_DEV_ORIENT;
                out->pairs[0].usage_page = XRING_HID_PAGE_SENSOR;
                out->pairs[0].usage      = XRING_HID_USAGE_SNSR_DEV_ORIENT;
                out->pairs[1].usage_page = XRING_HID_PAGE_GENERIC_DESKTOP;
                out->pairs[1].usage      = XRING_HID_USAGE_GD_KEYBOARD;
                out->pair_count = 2U;
                break;
        }
        return 0;
    }

    /* Post-match state (ensureEventDriver() confirmed IOHIDEventDriver attached) */
    switch (role) {
        case XRING_HID_ROLE_TOUCH:
            out->primary_page = XRING_HID_PAGE_DIGITIZER;
            out->primary_usage = XRING_HID_USAGE_DIG_TOUCHSCREEN;
            out->pairs[0].usage_page = XRING_HID_PAGE_DIGITIZER;
            out->pairs[0].usage      = XRING_HID_USAGE_DIG_TOUCHSCREEN;
            out->pair_count = 1U;
            break;
        case XRING_HID_ROLE_BUTTONS:
            out->primary_page = XRING_HID_PAGE_CONSUMER;
            out->primary_usage = XRING_HID_USAGE_CSMR_CONTROL;
            out->pairs[0].usage_page = XRING_HID_PAGE_CONSUMER;
            out->pairs[0].usage      = XRING_HID_USAGE_CSMR_CONTROL;
            out->pair_count = 1U;
            break;
        case XRING_HID_ROLE_POGO:
            out->primary_page = XRING_HID_PAGE_CONSUMER;
            out->primary_usage = XRING_HID_USAGE_CSMR_CONTROL;
            out->pairs[0].usage_page = XRING_HID_PAGE_CONSUMER;
            out->pairs[0].usage      = XRING_HID_USAGE_CSMR_CONTROL;
            out->pairs[1].usage_page = XRING_HID_PAGE_GENERIC_DESKTOP;
            out->pairs[1].usage      = XRING_HID_USAGE_GD_MOUSE;
            out->pair_count = 2U;
            if (pogo_docked) {
                out->pairs[2].usage_page = XRING_HID_PAGE_GENERIC_DESKTOP;
                out->pairs[2].usage      = XRING_HID_USAGE_GD_KEYBOARD;
                out->pair_count = 3U;
            }
            break;
        case XRING_HID_ROLE_MOTION_ACCEL:
            out->primary_page = XRING_HID_PAGE_APPLE_VENDOR;
            out->primary_usage = XRING_HID_USAGE_APPLE_ACCEL;
            out->pairs[0].usage_page = XRING_HID_PAGE_APPLE_VENDOR;
            out->pairs[0].usage      = XRING_HID_USAGE_APPLE_ACCEL;
            out->pair_count = 1U;
            out->strip_keyboard_props = true;
            break;
        case XRING_HID_ROLE_MOTION_GYRO:
            out->primary_page = XRING_HID_PAGE_APPLE_VENDOR;
            out->primary_usage = XRING_HID_USAGE_APPLE_GYRO;
            out->pairs[0].usage_page = XRING_HID_PAGE_APPLE_VENDOR;
            out->pairs[0].usage      = XRING_HID_USAGE_APPLE_GYRO;
            out->pair_count = 1U;
            out->strip_keyboard_props = true;
            break;
        case XRING_HID_ROLE_MOTION_ORIENT:
        default:
            out->primary_page = XRING_HID_PAGE_SENSOR;
            out->primary_usage = XRING_HID_USAGE_SNSR_DEV_ORIENT;
            out->pairs[0].usage_page = XRING_HID_PAGE_SENSOR;
            out->pairs[0].usage      = XRING_HID_USAGE_SNSR_DEV_ORIENT;
            out->pair_count = 1U;
            out->strip_keyboard_props = true;
            break;
    }
    return 0;
}

static inline bool xring_hid_usage_plan_contains_pair(const xring_hid_role_usage_plan_t *plan,
                                                      uint32_t usage_page, uint32_t usage)
{
    if (plan == NULL) {
        return false;
    }
    for (uint32_t i = 0U; i < plan->pair_count && i < 4U; ++i) {
        if (plan->pairs[i].usage_page == usage_page && plan->pairs[i].usage == usage) {
            return true;
        }
    }
    return false;
}

/* =========================================================================
 * 5. Freestanding COM4 Command Parser:
 *      - "sensors.orient <0..3>"
 *      - "sensors.imu <x> <y> <z>"
 * ========================================================================= */

typedef enum {
    XRING_SENSORS_CMD_NONE   = 0U,
    XRING_SENSORS_CMD_ORIENT = 1U,
    XRING_SENSORS_CMD_IMU    = 2U
} xring_sensors_cmd_kind_t;

typedef struct {
    xring_sensors_cmd_kind_t kind;
    uint32_t                 orient;
    int32_t                  ax_mg;
    int32_t                  ay_mg;
    int32_t                  az_mg;
} xring_sensors_cmd_t;

static inline bool xring_imu_is_space(char c)
{
    return (c == ' ') || (c == '\t') || (c == '\r') || (c == '\n');
}

static inline const char *xring_imu_skip_ws(const char *p)
{
    while (*p != '\0' && xring_imu_is_space(*p)) {
        ++p;
    }
    return p;
}

static inline bool xring_imu_match_prefix(const char *s, const char *prefix, const char **rest)
{
    while (*prefix != '\0') {
        if (*s != *prefix) {
            return false;
        }
        ++s;
        ++prefix;
    }
    if (*s != '\0' && !xring_imu_is_space(*s)) {
        return false;
    }
    *rest = s;
    return true;
}

static inline bool xring_imu_parse_i32_token(const char *p, int32_t *val_out, const char **next_out)
{
    p = xring_imu_skip_ws(p);
    if (*p == '\0') {
        return false;
    }
    bool neg = false;
    if (*p == '-') {
        neg = true;
        ++p;
    } else if (*p == '+') {
        ++p;
    }
    if (*p < '0' || *p > '9') {
        return false;
    }
    uint32_t acc = 0U;
    while (*p >= '0' && *p <= '9') {
        uint32_t d = (uint32_t)(*p - '0');
        if (acc > 200000000U) {
            return false;
        }
        acc = acc * 10U + d;
        ++p;
    }
    if (*p != '\0' && !xring_imu_is_space(*p)) {
        return false;
    }
    if (acc > 100000U) {
        return false;
    }
    *val_out = neg ? -(int32_t)acc : (int32_t)acc;
    *next_out = p;
    return true;
}

static inline int xring_sensors_parse_cmd(const char *line, xring_sensors_cmd_t *out)
{
    if (line == NULL || out == NULL) {
        return -1;
    }
    out->kind   = XRING_SENSORS_CMD_NONE;
    out->orient = 0U;
    out->ax_mg  = 0;
    out->ay_mg  = 0;
    out->az_mg  = 0;

    const char *p = xring_imu_skip_ws(line);
    const char *rest = NULL;

    if (xring_imu_match_prefix(p, "sensors.orient", &rest)) {
        int32_t v = 0;
        if (!xring_imu_parse_i32_token(rest, &v, &rest)) {
            return -2;
        }
        rest = xring_imu_skip_ws(rest);
        if (*rest != '\0') {
            return -3;
        }
        if (v < 0 || v >= (int32_t)XRING_ORIENT_PRESET_COUNT) {
            return -4;
        }
        out->kind   = XRING_SENSORS_CMD_ORIENT;
        out->orient = (uint32_t)v;
        return 0;
    }

    if (xring_imu_match_prefix(p, "sensors.imu", &rest)) {
        int32_t x = 0, y = 0, z = 0;
        if (!xring_imu_parse_i32_token(rest, &x, &rest)) return -5;
        if (!xring_imu_parse_i32_token(rest, &y, &rest)) return -6;
        if (!xring_imu_parse_i32_token(rest, &z, &rest)) return -7;
        rest = xring_imu_skip_ws(rest);
        if (*rest != '\0') {
            return -8;
        }
        if (x < -XRING_IMU_MAX_ABS_MG || x > XRING_IMU_MAX_ABS_MG ||
            y < -XRING_IMU_MAX_ABS_MG || y > XRING_IMU_MAX_ABS_MG ||
            z < -XRING_IMU_MAX_ABS_MG || z > XRING_IMU_MAX_ABS_MG) {
            return -9;
        }
        out->kind  = XRING_SENSORS_CMD_IMU;
        out->ax_mg = x;
        out->ay_mg = y;
        out->az_mg = z;
        return 0;
    }

    return -10;
}

/* =========================================================================
 * 5b. Freestanding Motion Poll-Gate Policy (v2.2: Fix 10 Hz Idle Wakeups)
 *
 * Prevents permanent 200 ms Accel/Gyro/Orient HID repoll wakeups once
 * sensors.enable == 0 && sensors.shub == 0 (after toggling enable 1->0 or
 * shub 1->0, or after a one-shot sensors.orient / sensors.imu command).
 * Shared directly by ViolinHidInput.cpp, XringSensors.cpp, and Host TDD.
 * ========================================================================= */

#define XRING_HID_MOTION_MATCH_POLL_MS   200U
#define XRING_HID_MOTION_ACTIVE_POLL_MS  200U
#define XRING_HID_MOTION_STOP_POLL_MS    0U  /* 0 = do not re-arm timer when matched & idle */

typedef struct {
    bool     has_sample;
    bool     active;
    uint32_t published_seq; /* Even sequence number, incremented by 2 on every publish */
} xring_motion_poll_state_t;

typedef struct {
    bool     send_report;
    uint32_t next_timeout_ms; /* 0 = cancel / do not re-arm IOTimerEventSource */
} xring_motion_tick_decision_t;

static inline bool xring_motion_knobs_want_active(uint32_t sensors_enable,
                                                  uint32_t sensors_shub,
                                                  bool has_sample)
{
    return has_sample && ((sensors_enable != 0U) || (sensors_shub != 0U));
}

static inline void xring_motion_poll_state_init(xring_motion_poll_state_t *st)
{
    if (st == NULL) {
        return;
    }
    st->has_sample    = false;
    st->active        = false;
    st->published_seq = 0U;
}

static inline void xring_motion_poll_on_publish(xring_motion_poll_state_t *st,
                                                uint32_t sensors_enable,
                                                uint32_t sensors_shub)
{
    if (st == NULL) {
        return;
    }
    st->has_sample    = true;
    st->published_seq += 2U;
    st->active        = xring_motion_knobs_want_active(sensors_enable, sensors_shub, true);
}

static inline void xring_motion_poll_on_knob_update(xring_motion_poll_state_t *st,
                                                    uint32_t sensors_enable,
                                                    uint32_t sensors_shub)
{
    if (st == NULL) {
        return;
    }
    st->active = xring_motion_knobs_want_active(sensors_enable, sensors_shub, st->has_sample);
}

static inline xring_motion_tick_decision_t xring_motion_eval_tick(bool driver_matched,
                                                                  bool active,
                                                                  bool has_sample,
                                                                  uint32_t current_seq,
                                                                  uint32_t last_sent_seq)
{
    xring_motion_tick_decision_t d = { false, XRING_HID_MOTION_STOP_POLL_MS };
    if (!driver_matched) {
        /* Still waiting for IOHIDEventDriver attachment: keep 200 ms matching poll */
        d.send_report     = false;
        d.next_timeout_ms = XRING_HID_MOTION_MATCH_POLL_MS;
        return d;
    }
    if (active) {
        /* Enabled/streaming with a valid sample: emit report and keep 200 ms poll alive */
        d.send_report     = has_sample;
        d.next_timeout_ms = XRING_HID_MOTION_ACTIVE_POLL_MS;
        return d;
    }
    /* Matched and idle (enable == 0 && shub == 0):
     *   - Flush at most ONE pending unseen sample (e.g. one-shot sensors.orient issued
     *     before IOHIDEventDriver attached), then STOP re-arming timer (0 Hz wakeups). */
    if (has_sample && (current_seq != last_sent_seq)) {
        d.send_report = true;
    }
    d.next_timeout_ms = XRING_HID_MOTION_STOP_POLL_MS;
    return d;
}

static inline bool xring_motion_should_emit_on_notify(bool driver_matched,
                                                      bool force_even_if_same_seq,
                                                      bool active,
                                                      bool has_sample,
                                                      uint32_t current_seq,
                                                      uint32_t last_sent_seq)
{
    if (!driver_matched || !has_sample) {
        return false;
    }
    if (current_seq != last_sent_seq) {
        return true; /* Always deliver a newly published sample (incl. one-shot orient/imu) */
    }
    return force_even_if_same_seq && active;
}

/* =========================================================================
 * 5c. Freestanding Runtime Knob Arbitration (v2.3: Fresh-Boot SHUB Fix)
 *
 * Fixes two sensors@2.2 bugs in xring_sensors_apply_runtime_knob():
 *   1. On a fresh boot (orient=0, shub=0), lastAppliedOrient was 0xFFFFFFFFU,
 *      so calling `knob.set sensors.shub 1` directly triggered
 *      `ori (0) != 0xFFFFFFFFU -> xring_sensors_set_orient(0)`, which set
 *      `manualOverride = true` and silently dropped 100% of live SHUB samples!
 *   2. After `knob.set sensors.shub 1 -> 0` cleanup, lastAppliedOrient stayed 0,
 *      so a subsequent explicit `knob.set sensors.orient 0` could not restore
 *      preset 0 after physical SHUB had left the FSM in FaceUp/Landscape.
 * ========================================================================= */

typedef struct {
    uint32_t last_applied_orient;
    uint32_t last_applied_shub;
    bool     manual_override;
} xring_sensors_knob_arb_t;

typedef struct {
    bool     shub_changed;
    bool     start_shub_worker;
    bool     clear_lp_reset_tried;
    bool     apply_orient_preset;
    uint32_t orient_preset;
} xring_sensors_knob_plan_t;

static inline void xring_sensors_knob_arb_init(xring_sensors_knob_arb_t *arb,
                                               uint32_t initial_shub)
{
    if (arb == NULL) {
        return;
    }
    arb->last_applied_orient = 0U; /* Matches boot default violin_knob_sensors_orient == 0 */
    arb->last_applied_shub   = initial_shub;
    arb->manual_override     = false;
}

static inline void xring_sensors_knob_arb_note_manual_orient(xring_sensors_knob_arb_t *arb,
                                                             uint32_t preset)
{
    if (arb == NULL) {
        return;
    }
    arb->last_applied_orient = preset;
    arb->manual_override     = true;
}

static inline void xring_sensors_knob_arb_step(xring_sensors_knob_arb_t *arb,
                                               uint32_t shub,
                                               uint32_t ori,
                                               bool stopping,
                                               xring_sensors_knob_plan_t *plan)
{
    if (plan != NULL) {
        plan->shub_changed         = false;
        plan->start_shub_worker    = false;
        plan->clear_lp_reset_tried = false;
        plan->apply_orient_preset  = false;
        plan->orient_preset        = 0U;
    }
    if (arb == NULL || plan == NULL || stopping) {
        return;
    }

    if (shub != arb->last_applied_shub) {
        uint32_t prev_shub     = arb->last_applied_shub;
        arb->last_applied_shub = shub;
        plan->shub_changed     = true;
        if (shub != 0U) {
            arb->manual_override       = false;
            plan->clear_lp_reset_tried = true;
            plan->start_shub_worker    = true;
            if (prev_shub == 0U && ori < XRING_ORIENT_PRESET_COUNT) {
                /* Do not let an untouched/stale orient knob re-assert manual_override */
                arb->last_applied_orient = ori;
            }
        } else {
            /* Turning SHUB OFF emits 0 unsolicited reports, while allowing a
             * subsequent explicit `knob.set sensors.orient 0` to restore preset 0. */
            arb->last_applied_orient = 0xFFFFFFFFU;
        }
        return;
    }

    if (ori < XRING_ORIENT_PRESET_COUNT && ori != arb->last_applied_orient) {
        arb->last_applied_orient  = ori;
        plan->apply_orient_preset = true;
        plan->orient_preset       = ori;
    }
}

/* =========================================================================
 * 5d. Freestanding Boot-Default & Sleep-Safe Screen-Off Policy (v2.4)
 *
 * Daily-driver wave3.0 policy:
 *   - Default sensors.shub=1 on real silicon (!is_qemu), 0 on QEMU or when
 *     boot-arg `shub-disable=1` (or `xring-sensors-shub=0`) is passed.
 *   - While display is OFF (violin_backlight_power_state == 0), pause SHUB
 *     sensors (DISABLE + PM_SCREEN_OFF), drop HID timers to 0 Hz, and sleep
 *     250 ms with 0 PL320 MMIO polling; resume cleanly on display ON (<=250ms).
 *   - While display is ON, publish orientation transitions IMMEDIATELY (0 ms)
 *     and throttle stationary HID bridge pushes to <= 20 Hz (50 ms).
 * ========================================================================= */

#define XRING_SHUB_POLL_ACTIVE_MS       20U
#define XRING_SHUB_POLL_SCREEN_OFF_MS   250U
#define XRING_SHUB_HID_STATIONARY_NS    50000000ULL /* 50 ms -> <= 20 Hz stationary HID rate */

typedef enum {
    XRING_SHUB_PWR_ACT_NONE   = 0U,
    XRING_SHUB_PWR_ACT_PAUSE  = 1U, /* Display ON->OFF: DISABLE sensors + PM_SCREEN_OFF + 0 Hz HID */
    XRING_SHUB_PWR_ACT_RESUME = 2U  /* Display OFF->ON: PM_SCREEN_ON + ENABLE sensors */
} xring_shub_pwr_action_t;

static inline uint32_t xring_sensors_resolve_boot_shub(bool is_qemu,
                                                       bool has_disable,
                                                       uint32_t disable_val,
                                                       bool has_boot_shub,
                                                       uint32_t boot_shub_val)
{
    if (is_qemu) {
        return 0U;
    }
    if (has_disable && disable_val != 0U) {
        return 0U;
    }
    if (has_boot_shub) {
        return (boot_shub_val > 2U) ? 2U : boot_shub_val;
    }
    return 1U;
}

static inline xring_shub_pwr_action_t xring_shub_eval_screen_power(bool is_streaming,
                                                                   bool is_paused,
                                                                   bool display_on,
                                                                   uint32_t *next_poll_ms)
{
    if (!is_streaming) {
        if (next_poll_ms != NULL) {
            *next_poll_ms = XRING_SHUB_POLL_ACTIVE_MS;
        }
        return XRING_SHUB_PWR_ACT_NONE;
    }
    if (!display_on) {
        if (next_poll_ms != NULL) {
            *next_poll_ms = XRING_SHUB_POLL_SCREEN_OFF_MS;
        }
        return is_paused ? XRING_SHUB_PWR_ACT_NONE : XRING_SHUB_PWR_ACT_PAUSE;
    }
    if (next_poll_ms != NULL) {
        *next_poll_ms = XRING_SHUB_POLL_ACTIVE_MS;
    }
    return is_paused ? XRING_SHUB_PWR_ACT_RESUME : XRING_SHUB_PWR_ACT_NONE;
}

static inline bool xring_shub_should_publish_hid(bool display_on,
                                                 bool orient_changed,
                                                 uint64_t now_ns,
                                                 uint64_t last_pub_ns)
{
    if (!display_on) {
        return false;
    }
    if (orient_changed || last_pub_ns == 0ULL) {
        return true;
    }
    if (now_ns < last_pub_ns) {
        return true;
    }
    return (now_ns - last_pub_ns) >= XRING_SHUB_HID_STATIONARY_NS;
}

/* =========================================================================
 * 6. Deterministic Freestanding IMU/Orientation v2.4 Boot Selftest
 * ========================================================================= */

static inline int xring_imu_hid_core_selftest(void)
{
    /* 1. Verify Sensor-first + 0xFF0C discrete orientation descriptor markers */
    if (XRING_HID_DESC_MOTION_ACCEL[0] != 0x05U || XRING_HID_DESC_MOTION_ACCEL[1] != 0x20U ||
        XRING_HID_DESC_MOTION_ACCEL[3] != 0x73U) {
        return -1;
    }
    if (XRING_HID_DESC_MOTION_GYRO[0] != 0x05U || XRING_HID_DESC_MOTION_GYRO[1] != 0x20U ||
        XRING_HID_DESC_MOTION_GYRO[3] != 0x76U) {
        return -2;
    }
    if (XRING_HID_DESC_MOTION_ORIENT[0] != 0x05U || XRING_HID_DESC_MOTION_ORIENT[1] != 0x20U ||
        XRING_HID_DESC_MOTION_ORIENT[3] != 0x8AU ||
        XRING_HID_DESC_MOTION_ORIENT[8] != 0x06U ||
        XRING_HID_DESC_MOTION_ORIENT[9] != 0x0CU ||
        XRING_HID_DESC_MOTION_ORIENT[10] != 0xFFU ||
        XRING_HID_DESC_MOTION_ORIENT[11] != 0x19U ||
        XRING_HID_DESC_MOTION_ORIENT[12] != 0x64U ||
        XRING_HID_DESC_MOTION_ORIENT[13] != 0x29U ||
        XRING_HID_DESC_MOTION_ORIENT[14] != 0x6AU) {
        return -3;
    }

    /* 2. Verify all 4 presets -> 0xFF0C CMUsage + 8-byte report encoding */
    static const uint32_t kExpUsage[4] = {
        XRING_HID_USAGE_AVM_ORIENT_PORTRAIT,
        XRING_HID_USAGE_AVM_ORIENT_LANDSCAPE_L,
        XRING_HID_USAGE_AVM_ORIENT_PORTRAIT_UD,
        XRING_HID_USAGE_AVM_ORIENT_LANDSCAPE_R
    };
    static const uint8_t kExpMask[4] = { 0x02U, 0x08U, 0x04U, 0x10U };
    for (uint32_t p = 0U; p < XRING_ORIENT_PRESET_COUNT; ++p) {
        xring_imu_motion_sample_t s;
        uint8_t rpt[XRING_HID_ORIENT_CM_REPORT_BYTES];
        if (xring_imu_sample_from_preset(p, &s) != 0) return -4;
        if (xring_imu_cm_usage_from_orient(s.cm_orient) != kExpUsage[p]) return -5;
        if (xring_imu_build_orient_report(rpt, s.cm_orient, s.tilt_x_ddeg, s.tilt_y_ddeg, s.tilt_z_ddeg) != 0) {
            return -6;
        }
        if (rpt[0] != XRING_HID_MOTION_REPORT_ID_DATA || rpt[1] != kExpMask[p]) return -7;
    }

    /* 3. Verify pre-match retains {0x01,0x06} and post-match strips it for Motion & undocked Pogo */
    for (uint32_t r = 0U; r < (uint32_t)XRING_HID_ROLE_COUNT; ++r) {
        xring_hid_role_t role = (xring_hid_role_t)r;
        xring_hid_role_usage_plan_t pre, post;
        if (xring_hid_should_strip_usage_in_start(role)) return -8;
        if (xring_hid_compute_usage_plan(role, false, false, &pre) != 0) return -9;
        if (!xring_hid_usage_plan_contains_pair(&pre, XRING_HID_PAGE_GENERIC_DESKTOP, XRING_HID_USAGE_GD_KEYBOARD)) {
            return -10;
        }
        if (xring_hid_compute_usage_plan(role, true, false, &post) != 0) return -11;
        if (xring_hid_usage_plan_contains_pair(&post, XRING_HID_PAGE_GENERIC_DESKTOP, XRING_HID_USAGE_GD_KEYBOARD)) {
            return -12;
        }
    }

    /* 4. Verify v2.2 motion poll-gate: 0 Hz idle after enable/shub 1->0 and clean 0->1 resume */
    {
        xring_motion_poll_state_t ps;
        xring_motion_poll_state_init(&ps);
        xring_motion_tick_decision_t d = xring_motion_eval_tick(true, ps.active, ps.has_sample, ps.published_seq, 0xFFFFFFFFU);
        if (d.send_report || d.next_timeout_ms != XRING_HID_MOTION_STOP_POLL_MS) return -13;

        /* enable=1 + publish -> active (200 ms poll) */
        xring_motion_poll_on_publish(&ps, 1U, 0U);
        if (!ps.active || !ps.has_sample || ps.published_seq != 2U) return -14;
        d = xring_motion_eval_tick(true, ps.active, ps.has_sample, ps.published_seq, 2U);
        if (!d.send_report || d.next_timeout_ms != XRING_HID_MOTION_ACTIVE_POLL_MS) return -15;

        /* enable 1->0 -> idle (0 reports, 0 ms stopped timer) */
        xring_motion_poll_on_knob_update(&ps, 0U, 0U);
        if (ps.active) return -16;
        d = xring_motion_eval_tick(true, ps.active, ps.has_sample, ps.published_seq, 2U);
        if (d.send_report || d.next_timeout_ms != XRING_HID_MOTION_STOP_POLL_MS) return -17;

        /* enable 0->1 -> clean resume */
        xring_motion_poll_on_knob_update(&ps, 1U, 0U);
        if (!ps.active) return -18;
        d = xring_motion_eval_tick(true, ps.active, ps.has_sample, ps.published_seq, 2U);
        if (!d.send_report || d.next_timeout_ms != XRING_HID_MOTION_ACTIVE_POLL_MS) return -19;
    }

    /* 5. Verify v2.3 knob arbitration: fresh-boot sensors.shub 1 must NOT clobber manual_override */
    {
        xring_sensors_knob_arb_t arb;
        xring_sensors_knob_plan_t kp;
        xring_sensors_knob_arb_init(&arb, 0U);
        xring_sensors_knob_arb_step(&arb, 1U, 0U, false, &kp);
        if (!kp.start_shub_worker || kp.apply_orient_preset || arb.manual_override) return -20;
        xring_sensors_knob_arb_step(&arb, 1U, 1U, false, &kp);
        if (!kp.apply_orient_preset || kp.orient_preset != 1U) return -21;
        xring_sensors_knob_arb_note_manual_orient(&arb, 1U);
        xring_sensors_knob_arb_step(&arb, 0U, 1U, false, &kp);
        if (!kp.shub_changed || kp.apply_orient_preset) return -22;
        xring_sensors_knob_arb_step(&arb, 0U, 0U, false, &kp);
        if (!kp.apply_orient_preset || kp.orient_preset != 0U) return -23;
    }

    /* 6. Verify v2.4 boot-default resolver, screen-off pause/resume, and stationary <=20 Hz throttle */
    {
        if (xring_sensors_resolve_boot_shub(false, false, 0U, false, 0U) != 1U) return -24;
        if (xring_sensors_resolve_boot_shub(true,  false, 0U, true,  2U) != 0U) return -25;
        if (xring_sensors_resolve_boot_shub(false, true,  1U, true,  2U) != 0U) return -26;
        if (xring_sensors_resolve_boot_shub(false, false, 0U, true,  0U) != 0U) return -27;

        uint32_t poll_ms = 0U;
        if (xring_shub_eval_screen_power(true, false, false, &poll_ms) != XRING_SHUB_PWR_ACT_PAUSE ||
            poll_ms != XRING_SHUB_POLL_SCREEN_OFF_MS) return -28;
        if (xring_shub_eval_screen_power(true, true,  false, &poll_ms) != XRING_SHUB_PWR_ACT_NONE ||
            poll_ms != XRING_SHUB_POLL_SCREEN_OFF_MS) return -29;
        if (xring_shub_eval_screen_power(true, true,  true,  &poll_ms) != XRING_SHUB_PWR_ACT_RESUME ||
            poll_ms != XRING_SHUB_POLL_ACTIVE_MS) return -30;

        if (xring_shub_should_publish_hid(false, true, 100000000ULL, 0ULL)) return -31;
        if (!xring_shub_should_publish_hid(true, true, 10000000ULL, 10000000ULL)) return -32;
        if (xring_shub_should_publish_hid(true, false, 30000000ULL, 10000000ULL)) return -33;
        if (!xring_shub_should_publish_hid(true, false, 60000000ULL, 10000000ULL)) return -34;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_IMU_HID_CORE_H */
