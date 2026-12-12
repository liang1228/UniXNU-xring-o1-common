/*
 * XringImuHidCore.h — Freestanding C11 IMU / Auto-Rotation HID Protocol Core
 *
 * Clean-room implementation for Xiaomi Pad 7S Pro ("violin", O81A, XRING O1)
 * targeting iPadOS 27.0.1 (24A446) arm64e IOHIDEventDriver -> locationd -> backboardd.
 *
 * Design verified against IOHIDFamily-f53ac321 (IOHIDEventDriver.cpp) and
 * UniXNU iPadOS 27 auto-rotation requirements:
 *   - 3 motion HID roles (all reusing ViolinHidInput's single IOHIDDevice OSMetaClass):
 *       1. Accelerometer     : UsagePage 0x20 / Usage 0x73 (stamped {0xFF00, 0x03})
 *       2. Gyrometer         : UsagePage 0x20 / Usage 0x76 (stamped {0xFF00, 0x09})
 *       3. DeviceOrientation : UsagePage 0x20 / Usage 0x8A (stamped {0x20, 0x8A})
 *   - Each descriptor is keyboard-first (Report ID 1: 0x01/0x06) so IOHIDEventDriver
 *     opens the device; ViolinHidInput then strips {0x01, 0x06} from DeviceUsagePairs
 *     so the iPadOS on-screen virtual keyboard is NEVER suppressed, and sets
 *     Built-In = true BEFORE IOHIDDevice::start(provider).
 *   - Motion events (kIOHIDEventTypeAccelerometer=13, Gyro=20, Orientation=10) receive
 *     an 8-byte LE mach_absolute_time vendorDefinedEvent child (0xFF15 / 0x02) so
 *     locationd never drops orientation updates as stale.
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
 * 1. Constants (24A446 IOHIDEventTypes & Apple Vendor Sensor Usages)
 * ========================================================================= */

#define XRING_HID_EVENT_TYPE_VENDOR_DEFINED 1U
#define XRING_HID_EVENT_TYPE_ORIENTATION    10U
#define XRING_HID_EVENT_TYPE_DIGITIZER      11U
#define XRING_HID_EVENT_TYPE_ALS            12U
#define XRING_HID_EVENT_TYPE_ACCELEROMETER  13U
#define XRING_HID_EVENT_TYPE_GYRO           20U

#define XRING_HID_PAGE_GENERIC_DESKTOP      0x0001U
#define XRING_HID_USAGE_GD_KEYBOARD         0x0006U

#define XRING_HID_PAGE_SENSOR               0x0020U
#define XRING_HID_USAGE_SNSR_ACCEL_3D       0x0073U
#define XRING_HID_USAGE_SNSR_GYRO_3D        0x0076U
#define XRING_HID_USAGE_SNSR_DEV_ORIENT     0x008AU

#define XRING_HID_PAGE_APPLE_VENDOR         0xFF00U
#define XRING_HID_USAGE_APPLE_ACCEL         0x0003U
#define XRING_HID_USAGE_APPLE_GYRO          0x0009U

#define XRING_HID_PAGE_APPLE_VENDOR_SENSOR  0xFF15U
#define XRING_HID_USAGE_APPLE_TIMESYNC_TS   0x0002U

#define XRING_HID_MOTION_REPORT_ID_KBD      1U
#define XRING_HID_MOTION_REPORT_ID_DATA     2U
#define XRING_HID_MOTION_REPORT_BYTES       7U /* [rid, i16_x, i16_y, i16_z] */
#define XRING_HID_TIMESYNC_PAYLOAD_BYTES    8U /* u64 LE mach_absolute_time */

#define XRING_IMU_MAX_ABS_MG                32000
#define XRING_IMU_MAX_ABS_DDPS              32000
#define XRING_IMU_MAX_ABS_TILT_DDEG         1800

/* 4-way iPadOS orientation presets (matches COM4 sensors.orient <0..3>) */
typedef enum {
    XRING_ORIENT_PRESET_PORTRAIT            = 0U, /* Home bottom:  (    0, -1000, 0) mg */
    XRING_ORIENT_PRESET_LANDSCAPE_LEFT      = 1U, /* Left edge dn: (-1000,     0, 0) mg */
    XRING_ORIENT_PRESET_PORTRAIT_UPSIDEDOWN = 2U, /* Top edge dn:  (    0, +1000, 0) mg */
    XRING_ORIENT_PRESET_LANDSCAPE_RIGHT     = 3U, /* Right edge dn:(+1000,     0, 0) mg */
    XRING_ORIENT_PRESET_COUNT               = 4U
} xring_orient_preset_t;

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
    uint8_t preset;
} xring_imu_motion_sample_t;

/* =========================================================================
 * 2. Keyboard-First Motion HID Report Descriptors
 * ========================================================================= */

/*
 * Accelerometer3D (Report ID 2, 7 bytes):
 *   Collection 1 (Report ID 1): Generic Desktop / Keyboard opener (stripped post-match)
 *   Collection 2 (Report ID 2): Sensor (0x20) / Accelerometer3D (0x73)
 *     0x0453 AccelX, 0x0454 AccelY, 0x0455 AccelZ, 16-bit signed, Unit Exponent -3 (milli-g)
 */
static const uint8_t XRING_HID_DESC_MOTION_ACCEL[58] = {
    /* Collection 1: Keyboard opener (Report ID 1, 1 byte) */
    0x05U, 0x01U,       /* Usage Page (Generic Desktop) */
    0x09U, 0x06U,       /* Usage (Keyboard) */
    0xA1U, 0x01U,       /* Collection (Application) */
    0x85U, 0x01U,       /*   Report ID (1) */
    0x05U, 0x07U,       /*   Usage Page (Keyboard/Keypad) */
    0x19U, 0x00U,       /*   Usage Minimum (0) */
    0x29U, 0x07U,       /*   Usage Maximum (7) */
    0x15U, 0x00U,       /*   Logical Minimum (0) */
    0x25U, 0x01U,       /*   Logical Maximum (1) */
    0x75U, 0x01U,       /*   Report Size (1) */
    0x95U, 0x08U,       /*   Report Count (8) */
    0x81U, 0x02U,       /*   Input (Data,Var,Abs) */
    0xC0U,              /* End Collection */
    /* Collection 2: Sensor / Accelerometer3D (Report ID 2, 6 bytes payload) */
    0x05U, 0x20U,       /* Usage Page (Sensor) */
    0x09U, 0x73U,       /* Usage (Accelerometer3D) */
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
    0xC0U               /* End Collection */
};

/*
 * Gyrometer3D (Report ID 2, 7 bytes):
 *   Collection 1 (Report ID 1): Keyboard opener
 *   Collection 2 (Report ID 2): Sensor (0x20) / Gyrometer3D (0x76)
 *     0x0457 AngularVelX, 0x0458 AngularVelY, 0x0459 AngularVelZ, 16-bit signed, Unit Exponent -1 (0.1 dps)
 */
static const uint8_t XRING_HID_DESC_MOTION_GYRO[58] = {
    0x05U, 0x01U, 0x09U, 0x06U, 0xA1U, 0x01U,
    0x85U, 0x01U, 0x05U, 0x07U, 0x19U, 0x00U, 0x29U, 0x07U,
    0x15U, 0x00U, 0x25U, 0x01U, 0x75U, 0x01U, 0x95U, 0x08U, 0x81U, 0x02U,
    0xC0U,
    0x05U, 0x20U,       /* Usage Page (Sensor) */
    0x09U, 0x76U,       /* Usage (Gyrometer3D) */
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
    0xC0U               /* End Collection */
};

/*
 * DeviceOrientation (Report ID 2, 7 bytes):
 *   Collection 1 (Report ID 1): Keyboard opener
 *   Collection 2 (Report ID 2): Sensor (0x20) / DeviceOrientation (0x8A)
 *     0x047F TiltX, 0x0480 TiltY, 0x0481 TiltZ, 16-bit signed [-1800, 1800], Unit Exponent -1 (0.1 deg)
 */
static const uint8_t XRING_HID_DESC_MOTION_ORIENT[58] = {
    0x05U, 0x01U, 0x09U, 0x06U, 0xA1U, 0x01U,
    0x85U, 0x01U, 0x05U, 0x07U, 0x19U, 0x00U, 0x29U, 0x07U,
    0x15U, 0x00U, 0x25U, 0x01U, 0x75U, 0x01U, 0x95U, 0x08U, 0x81U, 0x02U,
    0xC0U,
    0x05U, 0x20U,       /* Usage Page (Sensor) */
    0x09U, 0x8AU,       /* Usage (DeviceOrientation) */
    0xA1U, 0x01U,       /* Collection (Application) */
    0x85U, 0x02U,       /*   Report ID (2) */
    0x16U, 0xF8U, 0xF8U,/*   Logical Minimum (-1800 = 0xF8F8) */
    0x26U, 0x08U, 0x07U,/*   Logical Maximum (+1800 = 0x0708) */
    0x55U, 0x0FU,       /*   Unit Exponent (-1, 0.1 deg) */
    0x75U, 0x10U,       /*   Report Size (16) */
    0x95U, 0x03U,       /*   Report Count (3) */
    0x0AU, 0x7FU, 0x04U,/*   Usage (Data: Orientation Tilt X = 0x047F) */
    0x0AU, 0x80U, 0x04U,/*   Usage (Data: Orientation Tilt Y = 0x0480) */
    0x0AU, 0x81U, 0x04U,/*   Usage (Data: Orientation Tilt Z = 0x0481) */
    0x81U, 0x02U,       /*   Input (Data,Var,Abs) */
    0xC0U               /* End Collection */
};

/* =========================================================================
 * 3. Pure Integer Helpers: Clamp, Preset Mapping, Report Encoding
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

static inline int xring_imu_sample_from_preset(uint32_t preset, xring_imu_motion_sample_t *out)
{
    if (out == NULL || preset >= XRING_ORIENT_PRESET_COUNT) {
        return -1;
    }
    out->gx_ddps = 0;
    out->gy_ddps = 0;
    out->gz_ddps = 0;
    out->preset  = (uint8_t)preset;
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
 * 4. Freestanding COM4 Command Parser:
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

#ifdef __cplusplus
}
#endif

#endif /* XRING_IMU_HID_CORE_H */
