/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringStylusCore.h — Pure C11 Freestanding Core for Xiaomi Focus Pen (O81A / violin)
 *
 * Clean-room implementation grounded in O81A NVT-36536 SPI9 THP + SC96231@0x38 I2C4 dock
 * and 24A446 IOHIDEventDriver 0x0D/0x02 Pen digitizer parsing:
 *   - NVT-36536 extended custom command codec (0xBF sub_cmd 0x01/0x04/0x05/0x27)
 *   - THP stylus frame type/length & 16-bit 2's-complement checksum verifier
 *   - Signed 16-bit Tip+Ring 2D sensing patch centroid & (Ring - Tip) tilt-angle solver
 *   - 6-Hall GPIO + SC96231@0x38 magnetic pen dock state machine (charge-TX safety interlock)
 *   - 24A446 IOHIDEventDriver-verified 0x0D/0x02 Pen (0x20 Stylus) HID descriptor & 12-byte report encoder
 *
 * Zero libc / zero floating-point / zero external symbols (-ffreestanding -nostdlib nm -u == empty).
 */
#ifndef XRING_STYLUS_CORE_H
#define XRING_STYLUS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringSensorCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Verified O81A NVT-36536 SPI9 THP Stylus Protocol Constants
 * ========================================================================= */

#define XRING_NVT_EVENT_MAP_HOST_CMD     0x50U
#define XRING_NVT_EXT_CUSTOM_OP          0xBFU
#define XRING_NVT_SUBCMD_OP_MODE         0x01U
#define XRING_NVT_SUBCMD_STYLUS_ENABLE   0x04U
#define XRING_NVT_SUBCMD_STYLUS_ONLY     0x05U
#define XRING_NVT_SUBCMD_STYLUS_PRESSURE 0x27U

#define XRING_NVT_THP_PKT_HDR_BYTES      64U     /* frame_data = frame_data_packet + 64 */
#define XRING_NVT_THP_CRC_START_OFF      20U     /* checksum covers frame_data_packet + 20 */
#define XRING_NVT_THP_PEN_DATA_OFF_V1    26U     /* frame_data_type 6/7/9 */
#define XRING_NVT_THP_PEN_DATA_OFF_V2    36U     /* frame_data_type 17/29 */
#define XRING_STYLUS_PRESSURE_MAX        8191U   /* 13-bit pressure */
#define XRING_STYLUS_COORD_MAX           32767U

/* Focus Pen HID flags matching 0x0D/0x02 Pen descriptor bit order */
#define XRING_STYLUS_FLAG_TIP            0x01U /* 0x0D/0x42 TipSwitch */
#define XRING_STYLUS_FLAG_BARREL1        0x02U /* 0x0D/0x44 BarrelSwitch */
#define XRING_STYLUS_FLAG_INVERT         0x04U /* 0x0D/0x3C Invert */
#define XRING_STYLUS_FLAG_ERASER         0x08U /* 0x0D/0x45 Eraser / Barrel2 */
#define XRING_STYLUS_FLAG_IN_RANGE       0x10U /* 0x0D/0x32 InRange (hover) */

#define XRING_HID_RPT_ID_STYLUS          7U
#define XRING_HID_STYLUS_REPORT_BYTES    12U

typedef enum {
    XRING_PEN_DOCK_UNDOCKED      = 0,
    XRING_PEN_DOCK_ATTACHED_IDLE = 1,
    XRING_PEN_DOCK_CHARGING      = 2,
    XRING_PEN_DOCK_FAULT         = 3
} xring_pen_dock_state_t;

typedef struct {
    uint16_t x;              /* 0..32767 normalized display X */
    uint16_t y;              /* 0..32767 normalized display Y */
    uint16_t pressure;       /* 0..8191 (13-bit) */
    int8_t   tilt_x_deg;     /* -90..+90 deg */
    int8_t   tilt_y_deg;     /* -90..+90 deg */
    uint8_t  flags;          /* XRING_STYLUS_FLAG_* bitmask */
    uint8_t  transducer_id;  /* 1..255 */
    uint8_t  battery_pct;    /* 0..100 */
} xring_stylus_sample_t;

/* =========================================================================
 * 2. NVT-36536 Extended Custom Command (0xBF) SPI9 Packet Builders
 * ========================================================================= */

static inline void xring_nvt_build_ext_cmd_write(uint8_t out[6], uint8_t sub_cmd, int16_t value)
{
    if (out == NULL) {
        return;
    }
    uint16_t uval = (uint16_t)value;
    out[0] = XRING_NVT_EVENT_MAP_HOST_CMD;
    out[1] = XRING_NVT_EXT_CUSTOM_OP;
    out[2] = sub_cmd;
    out[3] = 0x00U; /* Write */
    out[4] = (uint8_t)(uval & 0xFFU);
    out[5] = (uint8_t)((uval >> 8U) & 0xFFU);
}

static inline void xring_nvt_build_ext_cmd_read(uint8_t out[4], uint8_t sub_cmd)
{
    if (out == NULL) {
        return;
    }
    out[0] = XRING_NVT_EVENT_MAP_HOST_CMD;
    out[1] = XRING_NVT_EXT_CUSTOM_OP;
    out[2] = sub_cmd;
    out[3] = 0x01U; /* Read */
}

static inline int xring_nvt_parse_ext_cmd_resp(const uint8_t in[6], int16_t *value_out)
{
    if (in == NULL || value_out == NULL) {
        return -1;
    }
    if (in[1] != 0x00U) {
        return -2; /* Firmware has not cleared HOST_CMD busy status */
    }
    uint16_t raw = (uint16_t)((uint16_t)in[4] | ((uint16_t)in[5] << 8U));
    *value_out = (int16_t)raw;
    return 0;
}

/* =========================================================================
 * 3. Exact NVT-36536 THP Stylus Wire Parser (nt36xxx.c:2559-2952) & Tilt Solver
 * ========================================================================= */

typedef struct {
    uint16_t head_cnt;
    uint16_t cur_frame_len;
    uint8_t  num_col;
    uint8_t  num_row;
    uint8_t  frame_data_type;
    uint16_t pen_drop_frame_no;
    uint16_t pen_frame_no;
    uint16_t pen_pressure;
    uint8_t  pen_btn1;
    uint8_t  pen_btn2;
    uint8_t  pen_battery;
    uint8_t  pen_hover_status;
    uint8_t  pen_num_col1;
    uint8_t  pen_num_row1;
    uint8_t  pen_num_col2;
    uint8_t  pen_num_row2;
    size_t   pen_data_offset; /* byte offset into frame_data_packet for Tip1/Tip2/Ring1/Ring2 */
} xring_nvt_thp_stylus_meta_t;

static inline bool xring_nvt_thp_is_stylus_type(uint8_t frame_type)
{
    return (frame_type == 6U || frame_type == 7U || frame_type == 9U ||
            frame_type == 17U || frame_type == 29U);
}

/* Exact nvt_xm_htc_cal_checksum (nt36xxx.c:2559): two's-complement of 16-bit LE word sum */
static inline uint16_t xring_nvt_thp_calc_checksum(const uint8_t *buf, size_t word16_count)
{
    if (buf == NULL) {
        return 0U;
    }
    uint32_t acc = 0U;
    for (size_t i = 0U; i < word16_count; ++i) {
        uint16_t w = (uint16_t)((uint16_t)buf[i * 2U] | ((uint16_t)buf[i * 2U + 1U] << 8U));
        acc += (uint32_t)w;
    }
    return (uint16_t)(((~acc) + 1U) & 0xFFFFU);
}

static inline uint16_t xring_nvt_rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8U));
}

static inline uint32_t xring_nvt_rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) |
           ((uint32_t)p[2] << 16U) | ((uint32_t)p[3] << 24U);
}

/* Parses & checksum-verifies an exact O81A NVT-36536 THP stylus frame (nt36xxx.c:2689-2923).
 * Returns:
 *   0  -> valid stylus THP frame (meta populated, both header checksum & pen checksum2 verified)
 *   1  -> valid non-stylus THP frame (finger/other type)
 *  <0  -> invalid length, bad checksum/complement, or out-of-bounds matrix geometry */
static inline int xring_nvt_thp_parse_stylus_frame(const uint8_t *pkt, size_t pkt_len,
                                                   xring_nvt_thp_stylus_meta_t *meta)
{
    if (pkt == NULL || meta == NULL || pkt_len < XRING_NVT_THP_PKT_HDR_BYTES + 36U) {
        return -1;
    }

    /* 1. Outer header CRC check (nt36xxx.c:2689-2700) */
    uint16_t csum      = xring_nvt_rd_u16(pkt + 4U);
    uint32_t crc_len   = xring_nvt_rd_u32(pkt + 8U); /* 32-bit word count */
    uint16_t csum_bar  = xring_nvt_rd_u16(pkt + 12U);
    uint32_t clen_bar  = xring_nvt_rd_u32(pkt + 16U);
    if (csum_bar != (uint16_t)(~csum) || clen_bar != ~crc_len) {
        return -2;
    }
    if (crc_len == 0U || crc_len > (pkt_len - XRING_NVT_THP_CRC_START_OFF) / 4U) {
        return -3;
    }
    uint16_t calc = xring_nvt_thp_calc_checksum(pkt + XRING_NVT_THP_CRC_START_OFF,
                                                (size_t)crc_len * 2U);
    if (calc != csum) {
        return -4;
    }

    uint8_t ftype = pkt[56];
    if (!xring_nvt_thp_is_stylus_type(ftype)) {
        return 1; /* Not a stylus frame */
    }

    const uint8_t *fd = pkt + XRING_NVT_THP_PKT_HDR_BYTES;
    uint8_t c1 = fd[7];
    uint8_t r1 = fd[8];
    uint8_t c2 = fd[9];
    uint8_t r2 = fd[10];
    size_t pen_hdr_off = (ftype == 17U || ftype == 29U) ? XRING_NVT_THP_PEN_DATA_OFF_V2
                                                        : XRING_NVT_THP_PEN_DATA_OFF_V1;
    size_t mat_bytes = ((size_t)c1 * (size_t)r1 + (size_t)c2 * (size_t)r2) * 4U; /* Tip + Ring, int16 */
    size_t tail_need = (ftype == 17U || ftype == 29U) ? 20U : 12U;

    if (XRING_NVT_THP_PKT_HDR_BYTES + pen_hdr_off + mat_bytes + tail_need > pkt_len) {
        return -5;
    }

    /* 2. Inner pen checksum2 verification (nt36xxx.c:2773-2785 & 2877-2889) */
    const uint8_t *ck_base = fd + pen_hdr_off + mat_bytes;
    uint16_t csum2 = xring_nvt_rd_u16(ck_base + 4U);
    uint16_t csum2_bar = 0U;
    uint32_t crc2_len = 0U;
    if (ftype == 17U || ftype == 29U) {
        crc2_len  = xring_nvt_rd_u32(ck_base + 8U);
        csum2_bar = xring_nvt_rd_u16(ck_base + 12U);
        uint32_t crc2_bar = xring_nvt_rd_u32(ck_base + 16U);
        if (crc2_bar != ~crc2_len) {
            return -6;
        }
    } else {
        csum2_bar = xring_nvt_rd_u16(ck_base + 8U);
        crc2_len  = (uint32_t)((44U + pen_hdr_off + mat_bytes + 4U) / 4U);
    }
    if (csum2_bar != (uint16_t)(~csum2)) {
        return -7;
    }
    if (crc2_len == 0U || crc2_len > (pkt_len - XRING_NVT_THP_CRC_START_OFF) / 4U) {
        return -8;
    }
    uint16_t calc2 = xring_nvt_thp_calc_checksum(pkt + XRING_NVT_THP_CRC_START_OFF,
                                                 (size_t)crc2_len * 2U);
    if (calc2 != csum2) {
        return -9;
    }

    meta->head_cnt          = xring_nvt_rd_u16(pkt + 2U);
    meta->cur_frame_len     = xring_nvt_rd_u16(pkt + 44U);
    meta->num_col           = pkt[48];
    meta->num_row           = pkt[49];
    meta->frame_data_type   = ftype;
    meta->pen_drop_frame_no = xring_nvt_rd_u16(fd + 0U);
    meta->pen_frame_no      = xring_nvt_rd_u16(fd + 2U);
    meta->pen_pressure      = xring_nvt_rd_u16(fd + 4U);
    meta->pen_btn1          = fd[6];
    meta->pen_num_col1      = c1;
    meta->pen_num_row1      = r1;
    meta->pen_num_col2      = c2;
    meta->pen_num_row2      = r2;
    meta->pen_btn2          = fd[14];
    meta->pen_battery       = fd[15];
    meta->pen_hover_status  = fd[16];
    meta->pen_data_offset   = XRING_NVT_THP_PKT_HDR_BYTES + pen_hdr_off;
    return 0;
}

static inline int xring_stylus_solve_patch_centroid(const int16_t *patch,
                                                    uint32_t rows, uint32_t cols,
                                                    int16_t noise_floor,
                                                    int32_t origin_x, int32_t origin_y,
                                                    int32_t pitch_x, int32_t pitch_y,
                                                    int32_t *out_x, int32_t *out_y)
{
    if (patch == NULL || out_x == NULL || out_y == NULL ||
        rows == 0U || cols == 0U || rows > 32U || cols > 32U ||
        pitch_x <= 0 || pitch_y <= 0) {
        return -1;
    }
    int64_t sum_w = 0;
    int64_t sum_wx = 0;
    int64_t sum_wy = 0;

    for (uint32_t r = 0U; r < rows; ++r) {
        for (uint32_t c = 0U; c < cols; ++c) {
            int32_t v = (int32_t)patch[r * cols + c];
            if (v > (int32_t)noise_floor) {
                int64_t w = (int64_t)(v - (int32_t)noise_floor);
                sum_w  += w;
                sum_wx += w * (int64_t)c;
                sum_wy += w * (int64_t)r;
            }
        }
    }
    if (sum_w <= 0) {
        return -2;
    }
    int64_t cx = (int64_t)origin_x + (sum_wx * (int64_t)pitch_x) / sum_w;
    int64_t cy = (int64_t)origin_y + (sum_wy * (int64_t)pitch_y) / sum_w;
    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;
    if (cx > (int64_t)XRING_STYLUS_COORD_MAX) cx = (int64_t)XRING_STYLUS_COORD_MAX;
    if (cy > (int64_t)XRING_STYLUS_COORD_MAX) cy = (int64_t)XRING_STYLUS_COORD_MAX;
    *out_x = (int32_t)cx;
    *out_y = (int32_t)cy;
    return 0;
}

static inline int8_t xring_stylus_clamp_tilt_deg(int16_t ddeg)
{
    int32_t deg = (ddeg >= 0) ? ((int32_t)ddeg + 5) / 10 : ((int32_t)ddeg - 5) / 10;
    if (deg > 90) deg = 90;
    if (deg < -90) deg = -90;
    return (int8_t)deg;
}

static inline void xring_stylus_solve_tilt_deg(int32_t tip_x, int32_t tip_y,
                                               int32_t ring_x, int32_t ring_y,
                                               int32_t ring_height_units,
                                               int8_t *tilt_x_deg, int8_t *tilt_y_deg)
{
    int32_t h = (ring_height_units <= 0) ? 1 : ring_height_units;
    int32_t dx = ring_x - tip_x;
    int32_t dy = ring_y - tip_y;
    if (tilt_x_deg != NULL) {
        *tilt_x_deg = xring_stylus_clamp_tilt_deg(xring_sensor_atan2_ddeg(dx, h));
    }
    if (tilt_y_deg != NULL) {
        *tilt_y_deg = xring_stylus_clamp_tilt_deg(xring_sensor_atan2_ddeg(dy, h));
    }
}

/* =========================================================================
 * 4. Magnetic Pen Dock (6 Hall GPIOs + SC96231@0x38) State Decoder
 * ========================================================================= */

/* hall_mask bits [5:0]: hall3, hall4, hall3_s, hall4_s, ppe_n, ppe_s (active-high asserted).
 * sc96231_status: bit0=rx_present, bit1=tx_charging, bit7=fault.
 * Safety interlock: if hall_mask == 0 (pen not magnetically seated), NEVER report charging. */
static inline xring_pen_dock_state_t xring_stylus_decode_dock_state(uint8_t hall_mask,
                                                                    uint8_t sc96231_status,
                                                                    bool tx_charge_allowed)
{
    if ((sc96231_status & 0x80U) != 0U) {
        return XRING_PEN_DOCK_FAULT;
    }
    if ((hall_mask & 0x3FU) == 0U) {
        return XRING_PEN_DOCK_UNDOCKED;
    }
    if (tx_charge_allowed && ((sc96231_status & 0x02U) != 0U)) {
        return XRING_PEN_DOCK_CHARGING;
    }
    return XRING_PEN_DOCK_ATTACHED_IDLE;
}

/* =========================================================================
 * 5. 24A446 IOHIDEventDriver 0x0D/0x02 Pen HID Descriptor & Report Encoder
 * ========================================================================= */

static inline const uint8_t *xring_stylus_hid_descriptor(size_t *out_len)
{
    /* Matches 24A446 IOHIDEventDriver::parseDigitizerElement & handleDigitizerReport:
     * TipSwitch(0x42), BarrelSwitch(0x44), Invert(0x3C), Eraser(0x45), InRange(0x32),
     * X(0x01/0x30), Y(0x01/0x31), TipPressure(0x30), XTilt(0x3D), YTilt(0x3E),
     * TransducerIndex(0x38) -> exact 12-byte report with Report ID 7. */
    static const uint8_t kStylusHidDesc[] = {
        0x05, 0x0D,                    /* Usage Page (Digitizers) */
        0x09, 0x02,                    /* Usage (Pen) */
        0xA1, 0x01,                    /* Collection (Application) */
        0x85, XRING_HID_RPT_ID_STYLUS, /*   Report ID (7) */
        0x09, 0x20,                    /*   Usage (Stylus) */
        0xA1, 0x00,                    /*   Collection (Physical) */
        /* 5 switch bits + 3 pad bits = 1 byte */
        0x09, 0x42,                    /*     Usage (Tip Switch) */
        0x09, 0x44,                    /*     Usage (Barrel Switch) */
        0x09, 0x3C,                    /*     Usage (Invert) */
        0x09, 0x45,                    /*     Usage (Eraser) */
        0x09, 0x32,                    /*     Usage (In Range) */
        0x15, 0x00,                    /*     Logical Minimum (0) */
        0x25, 0x01,                    /*     Logical Maximum (1) */
        0x75, 0x01,                    /*     Report Size (1) */
        0x95, 0x05,                    /*     Report Count (5) */
        0x81, 0x02,                    /*     Input (Data, Var, Abs) */
        0x95, 0x03,                    /*     Report Count (3) */
        0x81, 0x03,                    /*     Input (Const, Var, Abs) */
        /* Absolute X, Y (0..32767) = 4 bytes */
        0x05, 0x01,                    /*     Usage Page (Generic Desktop) */
        0x09, 0x30,                    /*     Usage (X) */
        0x09, 0x31,                    /*     Usage (Y) */
        0x15, 0x00,                    /*     Logical Minimum (0) */
        0x26, 0xFF, 0x7F,              /*     Logical Maximum (32767) */
        0x75, 0x10,                    /*     Report Size (16) */
        0x95, 0x02,                    /*     Report Count (2) */
        0x81, 0x02,                    /*     Input (Data, Var, Abs) */
        /* Tip Pressure (0..8191, 13-bit calibrated) = 2 bytes */
        0x05, 0x0D,                    /*     Usage Page (Digitizers) */
        0x09, 0x30,                    /*     Usage (Tip Pressure) */
        0x15, 0x00,                    /*     Logical Minimum (0) */
        0x26, 0xFF, 0x1F,              /*     Logical Maximum (8191) */
        0x75, 0x10,                    /*     Report Size (16) */
        0x95, 0x01,                    /*     Report Count (1) */
        0x81, 0x02,                    /*     Input (Data, Var, Abs) */
        /* X Tilt, Y Tilt (-90..+90 deg physical) = 2 bytes */
        0x09, 0x3D,                    /*     Usage (X Tilt) */
        0x09, 0x3E,                    /*     Usage (Y Tilt) */
        0x65, 0x14,                    /*     Unit (Degrees) */
        0x55, 0x00,                    /*     Unit Exponent (0) */
        0x15, 0xA6,                    /*     Logical Minimum (-90) */
        0x25, 0x5A,                    /*     Logical Maximum (+90) */
        0x35, 0xA6,                    /*     Physical Minimum (-90) */
        0x45, 0x5A,                    /*     Physical Maximum (+90) */
        0x75, 0x08,                    /*     Report Size (8) */
        0x95, 0x02,                    /*     Report Count (2) */
        0x81, 0x02,                    /*     Input (Data, Var, Abs) */
        /* Transducer Index (0..255) = 1 byte */
        0x65, 0x00,                    /*     Unit (None) */
        0x09, 0x38,                    /*     Usage (Transducer Index) */
        0x15, 0x00,                    /*     Logical Minimum (0) */
        0x26, 0xFF, 0x00,              /*     Logical Maximum (255) */
        0x75, 0x08,                    /*     Report Size (8) */
        0x95, 0x01,                    /*     Report Count (1) */
        0x81, 0x02,                    /*     Input (Data, Var, Abs) */
        /* Battery Strength (0..100%) = 1 byte */
        0x05, 0x06,                    /*     Usage Page (Generic Device Controls) */
        0x09, 0x20,                    /*     Usage (Battery Strength) */
        0x15, 0x00,                    /*     Logical Minimum (0) */
        0x25, 0x64,                    /*     Logical Maximum (100) */
        0x75, 0x08,                    /*     Report Size (8) */
        0x95, 0x01,                    /*     Report Count (1) */
        0x81, 0x02,                    /*     Input (Data, Var, Abs) */
        0xC0,                          /*   End Collection */
        0xC0                           /* End Collection */
    };
    if (out_len != NULL) {
        *out_len = sizeof(kStylusHidDesc);
    }
    return kStylusHidDesc;
}

static inline size_t xring_stylus_encode_hid_report(uint8_t *out, size_t out_cap,
                                                    const xring_stylus_sample_t *s)
{
    if (out == NULL || s == NULL || out_cap < XRING_HID_STYLUS_REPORT_BYTES) {
        return 0U;
    }
    uint16_t x = (s->x > XRING_STYLUS_COORD_MAX) ? XRING_STYLUS_COORD_MAX : s->x;
    uint16_t y = (s->y > XRING_STYLUS_COORD_MAX) ? XRING_STYLUS_COORD_MAX : s->y;
    uint16_t p = (s->pressure > XRING_STYLUS_PRESSURE_MAX) ? XRING_STYLUS_PRESSURE_MAX : s->pressure;
    int8_t tx  = s->tilt_x_deg;
    int8_t ty  = s->tilt_y_deg;
    if (tx > 90) tx = 90;
    if (tx < -90) tx = -90;
    if (ty > 90) ty = 90;
    if (ty < -90) ty = -90;
    uint8_t bat = (s->battery_pct > 100U) ? 100U : s->battery_pct;

    out[0]  = XRING_HID_RPT_ID_STYLUS;
    out[1]  = (uint8_t)(s->flags & 0x1FU);
    out[2]  = (uint8_t)(x & 0xFFU);
    out[3]  = (uint8_t)((x >> 8U) & 0xFFU);
    out[4]  = (uint8_t)(y & 0xFFU);
    out[5]  = (uint8_t)((y >> 8U) & 0xFFU);
    out[6]  = (uint8_t)(p & 0xFFU);
    out[7]  = (uint8_t)((p >> 8U) & 0xFFU);
    out[8]  = (uint8_t)tx;
    out[9]  = (uint8_t)ty;
    out[10] = s->transducer_id;
    out[11] = bat;
    return XRING_HID_STYLUS_REPORT_BYTES;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_STYLUS_CORE_H */
