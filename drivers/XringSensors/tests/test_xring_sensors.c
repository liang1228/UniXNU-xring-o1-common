/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Strict Host TDD Suite for XringSensorCore.h and XringStylusCore.h
 * Target: Xiaomi Pad 7S Pro (violin / O81A / XRING O1 / iPadOS 27.0.1 24A446)
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "XringSensorCore.h"
#include "XringShubCore.h"
#include "XringImuHidCore.h"
#include "XringStylusCore.h"

static int g_tests_run = 0;

#define RUN_TEST(fn)                     \
    do {                                 \
        fn();                            \
        g_tests_run++;                   \
    } while (0)

static void test_ns_mmio_and_pmic_fences(void)
{
    /* Allowed NS windows + strict ARMv9.2 Device-MMIO vs Normal-DRAM separation */
    assert(xring_sensor_dev_mmio_is_ns_safe(XRING_LPIS_CRG_BASE + 0x0028ULL, 4u));
    assert(xring_sensor_dev_mmio_is_ns_safe(XRING_LPIS_ACTRL_BASE + 0x0088ULL, 4u));
    assert(xring_sensor_dev_mmio_is_ns_safe(XRING_LPIS_ACTRL_BASE + 0x07C4ULL, 4u));
    assert(xring_sensor_dev_mmio_is_ns_safe(XRING_LPIS_IPC_NS_BASE + 0x0000ULL, 4u));
    assert(xring_sensor_dev_mmio_is_ns_safe(XRING_LPIS_IPC_NS_BASE + 0x0FE0ULL, 16u));
    assert(xring_sensor_dev_mmio_is_ns_safe(XRING_PERI_IPC0_NS_BASE + 0x0000ULL, 4u));
    assert(xring_sensor_dev_mmio_is_ns_safe(XRING_PERI_IPC0_NS_BASE + 0x0FE0ULL, 16u));
    assert(xring_sensor_dev_mmio_is_ns_safe(XRING_FIRQ_BASE + 0x0800ULL, 4u));
    assert(xring_sensor_dev_mmio_is_ns_safe(XRING_I2C4_BASE + 0x0000ULL, 4u));
    assert(!xring_sensor_dev_mmio_is_ns_safe(XRING_SHUB_NS_DDR_IPC_SH2AP, 4u)); /* DRAM MUST NOT map as Device */

    assert(xring_sensor_dram_is_ns_safe(XRING_SHUB_NS_DDR_IPC_AP2SH, 64u));
    assert(xring_sensor_dram_is_ns_safe(XRING_SHUB_NS_DDR_IPC_SH2AP, 64u));
    assert(!xring_sensor_dram_is_ns_safe(XRING_LPIS_ACTRL_BASE, 4u)); /* MMIO MUST NOT map as WB DRAM */
    assert(!xring_sensor_dram_is_ns_safe(XRING_SHUB_SEC_DDR_BASE, 4u));

    assert(xring_sensor_mmio_is_ns_safe(XRING_SHUB_NS_DDR_IPC_AP2SH, 64u));
    assert(xring_sensor_mmio_is_ns_safe(XRING_LPIS_ACTRL_BASE + 0x0088ULL, 4u));

    /* Forbidden / TZ-firewalled red-line regions MUST be hard-rejected */
    assert(!xring_sensor_mmio_is_ns_safe(XRING_LPIS_CRG_BASE + 0x0800ULL, 4u));
    assert(!xring_sensor_mmio_is_ns_safe(XRING_LPIS_CRG_BASE + 0x07FCULL, 8u));
    assert(!xring_sensor_mmio_is_ns_safe(XRING_LPIS_ACTRL_BASE + 0x0800ULL, 4u));
    assert(!xring_sensor_mmio_is_ns_safe(XRING_SPI10_TZPC_BASE, 4u));
    assert(!xring_sensor_mmio_is_ns_safe(XRING_SHUB_SEC_DDR_BASE, 4u));
    assert(!xring_sensor_mmio_is_ns_safe(0x0ULL, 4u));
    assert(!xring_sensor_mmio_is_ns_safe(XRING_LPIS_ACTRL_BASE, 0u));
    assert(!xring_sensor_mmio_is_ns_safe(UINT64_MAX - 2ULL, 8u));

    /* PMIC NS (< 0x2000) vs Secure (>= 0x2000, including MLDO5=0x246B) */
    assert(xring_sensor_pmic_is_ns_safe(XRING_PMIC_LLDO3_PWR_REG));
    assert(xring_sensor_pmic_is_ns_safe(XRING_PMIC_MLDO4_PWR_REG));
    assert(xring_sensor_pmic_is_ns_safe(XRING_PMIC_HLDO6_PWR_REG));
    assert(xring_sensor_pmic_is_ns_safe(XRING_PMIC_RTC_TIME_0_REG));
    assert(xring_sensor_pmic_is_ns_safe(XRING_PMIC_AUXADC_START_REG));
    assert(!xring_sensor_pmic_is_ns_safe(0x2000u));
    assert(!xring_sensor_pmic_is_ns_safe(XRING_PMIC_MLDO5_FORBIDDEN_REG));

    /* I2C4 allowed SC96231@0x38 vs physically disabled CS40L26@0x43 */
    assert(xring_sensor_i2c4_addr_is_allowed(XRING_SC96231_I2C_ADDR));
    assert(!xring_sensor_i2c4_addr_is_allowed(XRING_CS40L26_DISABLED_ADDR));
    assert(!xring_sensor_i2c4_addr_is_allowed(0x00u));
    assert(!xring_sensor_i2c4_addr_is_allowed(0x7Fu));
}

static void test_pl320_ipc_and_shub_shm_codec(void)
{
    /* PL320 register offset checks for VC 0x40 / 0x42 (24 mboxes, DR_NEW=0x0A00 stride 0x20) */
    assert(xring_pl320_mbox_reg_offset(0u, XRING_PL320_REG_SEND) == 0x0020u);
    assert(xring_pl320_mbox_reg_offset(7u, XRING_PL320_REG_SOURCE) == 0x01C0u);
    assert(xring_pl320_mbox_reg_offset(9u, XRING_PL320_REG_DR0) == 0x0264u);
    assert(xring_pl320_mbox_reg_offset(23u, XRING_PL320_REG_SOURCE) == 0x05C0u);
    assert(xring_pl320_dr_new_offset(0u, 0u) == 0x0A00u);
    assert(xring_pl320_dr_new_offset(7u, 7u) == 0x0AFCu);
    assert(xring_pl320_dr_new_offset(9u, 0u) == 0x0B20u);
    assert(xring_pl320_dr_new_offset(23u, 7u) == 0x0CFCu);
    assert(xring_pl320_mbox_reg_offset(24u, 0u) == UINT32_MAX);
    assert(xring_pl320_dr_new_offset(24u, 0u) == UINT32_MAX);
    assert(xring_pl320_dr_new_offset(0u, 8u) == UINT32_MAX);

    /* Short PL320 packet encode/decode roundtrip (exact ipc_protocol.h wire layout) */
    xring_ipc_pkt_hdr_t hdr = {
        .seqid    = 0x34u,
        .control  = xring_ipc_make_control(2u, true, true, XRING_IPC_PKT_TYPE_SHORT),
        .tag      = XRING_SH_TAG_SENSOR_FRAMEWORK,
        .cmd      = XRING_SH_CMD_BOOT_STATE,
        .rsvd     = 0u,
        .data_len = 6u,
    };
    const uint8_t payload[6] = { 0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u };
    uint8_t wire[XRING_IPC_MAX_PKT_BYTES];
    size_t wire_len = 0u;
    assert(xring_ipc_encode_pkt(wire, sizeof(wire), &hdr, payload, sizeof(payload), &wire_len) == 0);
    assert(wire_len == XRING_IPC_PKT_HDR_BYTES + sizeof(payload));
    /* Verify exact ipc_protocol.h wire byte positions */
    assert(wire[0] == 0x34u);
    assert(wire[1] == hdr.control);
    assert((uint16_t)(wire[2] | ((uint16_t)wire[3] << 8u)) == XRING_SH_TAG_SENSOR_FRAMEWORK);
    assert(wire[4] == XRING_SH_CMD_BOOT_STATE);
    assert(wire[5] == 0u);
    assert((uint16_t)(wire[6] | ((uint16_t)wire[7] << 8u)) == 6u);

    xring_ipc_pkt_hdr_t dec_hdr;
    const uint8_t *dec_payload = NULL;
    size_t dec_len = 0u;
    assert(xring_ipc_decode_pkt(wire, wire_len, &dec_hdr, &dec_payload, &dec_len) == 0);
    assert(dec_hdr.seqid == hdr.seqid);
    assert(dec_hdr.control == hdr.control);
    assert(dec_hdr.tag == hdr.tag);
    assert(dec_hdr.cmd == hdr.cmd);
    assert(dec_len == sizeof(payload));
    assert(memcmp(dec_payload, payload, sizeof(payload)) == 0);

    /* Oversized payload (> 52 B) must be rejected */
    uint8_t too_big[60];
    memset(too_big, 0xAA, sizeof(too_big));
    assert(xring_ipc_encode_pkt(wire, sizeof(wire), &hdr, too_big, sizeof(too_big), &wire_len) != 0);

    /* Exact ipc_protocol_sh.h 16-byte ipc_shm_pkt + 4-byte struct ipc_shm (0x55AA) */
    uint8_t shm_pkt_wire[XRING_SHUB_SHM_PKT_BYTES];
    assert(xring_ipc_encode_shm_pkt(shm_pkt_wire, sizeof(shm_pkt_wire),
                                    42u, XRING_SH_TAG_SENSOR_FRAMEWORK, XRING_SH_CMD_BOOT_STATE,
                                    false, 0x1000u, 10u, XRING_SHUB_SHM_AP2SH_SIZE) == 0);
    xring_ipc_shm_pkt_t dec_shm_pkt;
    assert(xring_ipc_decode_shm_pkt(shm_pkt_wire, sizeof(shm_pkt_wire),
                                    XRING_SHUB_SHM_AP2SH_SIZE, &dec_shm_pkt) == 0);
    assert(dec_shm_pkt.header.seqid == 42u);
    assert(dec_shm_pkt.shm_addr_offset == 0x1000u && dec_shm_pkt.shm_len == 10u);
    /* Out-of-window offset MUST reject */
    assert(xring_ipc_encode_shm_pkt(shm_pkt_wire, sizeof(shm_pkt_wire),
                                    42u, XRING_SH_TAG_SENSOR_FRAMEWORK, 1u,
                                    false, XRING_SHUB_SHM_AP2SH_SIZE, 16u, XRING_SHUB_SHM_AP2SH_SIZE) != 0);

    uint8_t shm_buf[128];
    size_t shm_len = 0u;
    assert(xring_shub_shm_encode(shm_buf, sizeof(shm_buf), 1u, payload, sizeof(payload), &shm_len) == 0);
    assert(shm_len == XRING_SHUB_SHM_HDR_BYTES + sizeof(payload));

    xring_shub_shm_hdr_t shm_hdr;
    const uint8_t *shm_pl = NULL;
    size_t shm_pl_len = 0u;
    assert(xring_shub_shm_decode(shm_buf, shm_len, &shm_hdr, &shm_pl, &shm_pl_len) == 0);
    assert(shm_hdr.bf == 1u);
    assert(shm_hdr.magic == XRING_SHUB_SHM_MAGIC);
    assert(shm_pl_len == sizeof(payload));
    assert(memcmp(shm_pl, payload, sizeof(payload)) == 0);

    /* Corrupt magic bit -> MUST reject */
    shm_buf[1] ^= 0x80u;
    assert(xring_shub_shm_decode(shm_buf, shm_len, &shm_hdr, &shm_pl, &shm_pl_len) != 0);
}

static void test_bmi3xy_axis_remap_and_orientation_fsm(void)
{
    /* O81A amg1: [2, 4, 5] = (-X, -Y, +Z), right-handed det=+1 */
    const uint8_t o81a_amg[3] = XRING_O81A_AMG1_ORIENTATION;
    const uint8_t o81a_mag[3] = XRING_O81A_MAG1_ORIENTATION;
    const int32_t raw[3] = { 120, -340, 980 };
    int32_t out[3] = { 0, 0, 0 };

    assert(xring_sensor_remap_axes(raw, o81a_amg, out) == 0);
    assert(out[0] == -120 && out[1] == 340 && out[2] == 980);

    assert(xring_sensor_remap_axes(raw, o81a_mag, out) == 0);
    assert(out[0] == 120 && out[1] == -340 && out[2] == 980);

    /* Degenerate orientation (duplicate Z axis: [2, 5, 6]) MUST be rejected */
    const uint8_t bad_orient[3] = { 2u, 5u, 6u };
    assert(xring_sensor_remap_axes(raw, bad_orient, out) != 0);
    const uint8_t zero_orient[3] = { 0u, 3u, 5u };
    assert(xring_sensor_remap_axes(raw, zero_orient, out) != 0);

    /* Orientation FSM with hysteresis, dwell debounce, shock rejection, and face-up hold */
    xring_orientation_fsm_t fsm;
    xring_orientation_fsm_init(&fsm, 3u);
    assert(fsm.current == XRING_ORIENT_UNKNOWN);

    /* Feed 3 portrait samples (gravity along -Y: ay = -1000 mg) */
    assert(xring_orientation_fsm_update(&fsm, 0, -1000, 0) == XRING_ORIENT_UNKNOWN);
    assert(xring_orientation_fsm_update(&fsm, 0, -1000, 0) == XRING_ORIENT_UNKNOWN);
    assert(xring_orientation_fsm_update(&fsm, 0, -1000, 0) == XRING_ORIENT_PORTRAIT);
    assert(fsm.last_upright == XRING_ORIENT_PORTRAIT);

    /* Diagonal 45-degree deadzone (ax=-707, ay=-707) MUST hold current Portrait (hysteresis!) */
    for (int i = 0; i < 6; ++i) {
        assert(xring_orientation_fsm_update(&fsm, -707, -707, 0) == XRING_ORIENT_PORTRAIT);
    }

    /* Rotate decisively to Landscape Left (ax = -980, ay = -150) -> commits after 3 dwell samples */
    assert(xring_orientation_fsm_update(&fsm, -980, -150, 0) == XRING_ORIENT_PORTRAIT);
    assert(xring_orientation_fsm_update(&fsm, -980, -150, 0) == XRING_ORIENT_PORTRAIT);
    assert(xring_orientation_fsm_update(&fsm, -980, -150, 0) == XRING_ORIENT_LANDSCAPE_LEFT);
    assert(fsm.last_upright == XRING_ORIENT_LANDSCAPE_LEFT);

    /* Free-fall (0,0,0) and high-G impact (2500,0,0) MUST NOT corrupt orientation */
    for (int i = 0; i < 5; ++i) {
        assert(xring_orientation_fsm_update(&fsm, 0, 0, 0) == XRING_ORIENT_LANDSCAPE_LEFT);
        assert(xring_orientation_fsm_update(&fsm, 2500, 0, 0) == XRING_ORIENT_LANDSCAPE_LEFT);
    }

    /* Lay flat face-up (CoreMotion +Z out of screen -> gravity -Z: az = -1000) -> enters FACE_UP while preserving last_upright */
    xring_orientation_fsm_update(&fsm, 0, 0, -1000);
    xring_orientation_fsm_update(&fsm, 0, 0, -1000);
    assert(xring_orientation_fsm_update(&fsm, 0, 0, -1000) == XRING_ORIENT_FACE_UP);
    assert(fsm.last_upright == XRING_ORIENT_LANDSCAPE_LEFT);

    /* Remaining orientations: Portrait Upside Down (+Y), Landscape Right (+X), Face Down (+Z) */
    xring_orientation_fsm_update(&fsm, 0, 990, 0);
    xring_orientation_fsm_update(&fsm, 0, 990, 0);
    assert(xring_orientation_fsm_update(&fsm, 0, 990, 0) == XRING_ORIENT_PORTRAIT_UPSIDE_DOWN);

    xring_orientation_fsm_update(&fsm, 990, 0, 0);
    xring_orientation_fsm_update(&fsm, 990, 0, 0);
    assert(xring_orientation_fsm_update(&fsm, 990, 0, 0) == XRING_ORIENT_LANDSCAPE_RIGHT);

    xring_orientation_fsm_update(&fsm, 0, 0, 1000);
    xring_orientation_fsm_update(&fsm, 0, 0, 1000);
    assert(xring_orientation_fsm_update(&fsm, 0, 0, 1000) == XRING_ORIENT_FACE_DOWN);
    assert(fsm.last_upright == XRING_ORIENT_LANDSCAPE_RIGHT);

    /* Tilt angle computation sanity (in 0.1 deg): flat face-up -> tiltX ~ 0, tiltY ~ 0 */
    int16_t tx = 0, ty = 0, tz = 0;
    xring_sensor_accel_to_tilt_ddeg(0, 0, 1000, &tx, &ty, &tz);
    assert(tx >= -5 && tx <= 5);
    assert(ty >= -5 && ty <= 5);
    /* Portrait upright (0, -1000, 0) -> tiltY ~ -900 (-90.0 deg) */
    xring_sensor_accel_to_tilt_ddeg(0, -1000, 0, &tx, &ty, &tz);
    assert(ty <= -880 && ty >= -910);
}

static void test_als_smoothing_and_backlight_curve(void)
{
    /* Curve monotonicity and KTZ8866A [2, 500] nits bounds */
    int32_t n0 = xring_als_lux_to_nits1616(0u);
    int32_t n50 = xring_als_lux_to_nits1616(50u);
    int32_t n500 = xring_als_lux_to_nits1616(500u);
    int32_t n20000 = xring_als_lux_to_nits1616(20000u);
    assert(n0 >= (2 << 16) && n0 < n50);
    assert(n50 < n500 && n500 < n20000);
    assert(n20000 == (500 << 16));

    /* ALS hysteresis filter: small jitter must NOT trigger update */
    xring_als_state_t als;
    xring_als_init(&als);
    assert(xring_als_update(&als, 200u, 400u, 100u) == true); /* initial sample commits */
    uint32_t base_lux = als.committed_lux;
    assert(base_lux == 200u);

    /* +/- 10% noise stays within hysteresis band -> no backlight churn */
    assert(xring_als_update(&als, 215u, 430u, 105u) == false);
    assert(xring_als_update(&als, 185u, 370u, 95u) == false);
    assert(als.committed_lux == 200u);

    /* Large bright step (200 -> 1500 lux) commits after debounce */
    bool changed = false;
    for (int i = 0; i < 6; ++i) {
        if (xring_als_update(&als, 1500u, 3000u, 600u)) {
            changed = true;
            break;
        }
    }
    assert(changed);
    assert(als.committed_lux > 400u);
    assert(als.target_nits1616 > xring_als_lux_to_nits1616(200u));

    /* Large dim step back to dark room (10 lux) commits after dim dwell (3 samples) */
    bool dimmed = false;
    for (int i = 0; i < 8; ++i) {
        if (xring_als_update(&als, 10u, 20u, 5u)) {
            dimmed = true;
            break;
        }
    }
    assert(dimmed);
    assert(als.committed_lux < 400u);
}

static void test_sensor_hid_descriptors_and_reports(void)
{
    size_t desc_len = 0u;
    const uint8_t *desc = xring_sensor_hid_descriptor(&desc_len);
    assert(desc != NULL && desc_len >= 64u);
    /* Descriptor must start with Usage Page (Sensor = 0x20): 0x05, 0x20 */
    assert(desc[0] == 0x05u && desc[1] == 0x20u);

    /* Accel HID report (7 B): Report ID 1 + signed int16 LE x, y, z */
    uint8_t rpt[16];
    assert(xring_sensor_encode_accel_report(rpt, sizeof(rpt), -1000, 500, 999) == XRING_HID_ACCEL_REPORT_BYTES);
    assert(rpt[0] == XRING_HID_RPT_ID_ACCEL);
    assert((int16_t)(rpt[1] | ((uint16_t)rpt[2] << 8)) == -1000);
    assert((int16_t)(rpt[3] | ((uint16_t)rpt[4] << 8)) == 500);
    assert((int16_t)(rpt[5] | ((uint16_t)rpt[6] << 8)) == 999);

    /* Gyro HID report (7 B): Report ID 2, clamped to int16 */
    assert(xring_sensor_encode_gyro_report(rpt, sizeof(rpt), 50000, -50000, 123) == XRING_HID_GYRO_REPORT_BYTES);
    assert(rpt[0] == XRING_HID_RPT_ID_GYRO);
    assert((int16_t)(rpt[1] | ((uint16_t)rpt[2] << 8)) == 32767);
    assert((int16_t)(rpt[3] | ((uint16_t)rpt[4] << 8)) == -32768);
    assert((int16_t)(rpt[5] | ((uint16_t)rpt[6] << 8)) == 123);

    /* Orientation Tilt HID report (7 B): Report ID 3 */
    assert(xring_sensor_encode_orient_report(rpt, sizeof(rpt), 0, -900, 0) == XRING_HID_ORIENT_REPORT_BYTES);
    assert(rpt[0] == XRING_HID_RPT_ID_ORIENT);

    /* ALS HID report (5 B): Report ID 5 + uint32 LE lux */
    assert(xring_sensor_encode_als_report(rpt, sizeof(rpt), 12345u) == XRING_HID_ALS_REPORT_BYTES);
    assert(rpt[0] == XRING_HID_RPT_ID_ALS);
    uint32_t dec_lux = (uint32_t)rpt[1] | ((uint32_t)rpt[2] << 8) |
                       ((uint32_t)rpt[3] << 16) | ((uint32_t)rpt[4] << 24);
    assert(dec_lux == 12345u);
}

static void test_nvt36536_focus_pen_thp_and_dock(void)
{
    /* Extended custom command SPI9 builder (0xBF sub_cmd=0x04 stylus_enable=1) */
    uint8_t wcmd[6] = { 0 };
    xring_nvt_build_ext_cmd_write(wcmd, XRING_NVT_SUBCMD_STYLUS_ENABLE, 1);
    assert(wcmd[0] == XRING_NVT_EVENT_MAP_HOST_CMD);
    assert(wcmd[1] == XRING_NVT_EXT_CUSTOM_OP);
    assert(wcmd[2] == XRING_NVT_SUBCMD_STYLUS_ENABLE);
    assert(wcmd[3] == 0x00u);
    assert(wcmd[4] == 0x01u && wcmd[5] == 0x00u);

    uint8_t rresp[6] = { 0x50u, 0x00u, 0x04u, 0x01u, 0x2Au, 0x00u };
    int16_t val = 0;
    assert(xring_nvt_parse_ext_cmd_resp(rresp, &val) == 0);
    assert(val == 42);
    rresp[1] = 0xBFu; /* still busy */
    assert(xring_nvt_parse_ext_cmd_resp(rresp, &val) != 0);

    /* Exact NVT-36536 THP stylus frame wire parser (nt36xxx.c:2559-2923): type=6 AND type=17 */
    assert(xring_nvt_thp_is_stylus_type(6u));
    assert(xring_nvt_thp_is_stylus_type(17u));
    assert(xring_nvt_thp_is_stylus_type(29u));
    assert(!xring_nvt_thp_is_stylus_type(0u));

    /* Helper lambda-like loop: build & verify real wire frames for type=6 (V1) and type=17 (V2) */
    const uint8_t ftypes[2] = { 6u, 17u };
    for (int t = 0; t < 2; ++t) {
        uint8_t ftype = ftypes[t];
        uint8_t pkt[256];
        memset(pkt, 0, sizeof(pkt));
        pkt[2] = 0x05u; /* head_cnt = 5 */
        pkt[44] = 200u; /* cur_frame_len */
        pkt[48] = 32u;  /* numCol */
        pkt[49] = 48u;  /* numRow */
        pkt[56] = ftype;

        uint8_t *fd = pkt + XRING_NVT_THP_PKT_HDR_BYTES;
        fd[0]  = 1u;                 /* pen_drop_frame_no */
        fd[2]  = 10u;                /* pen_frame_no */
        fd[4]  = (uint8_t)(4096u & 0xFFu);
        fd[5]  = (uint8_t)(4096u >> 8u);
        fd[6]  = 1u;                 /* pen_btn1 */
        fd[7]  = 3u; fd[8] = 3u;     /* c1=3, r1=3 */
        fd[9]  = 1u; fd[10] = 1u;    /* c2=1, r2=1 */
        fd[14] = 0u;                 /* pen_btn2 */
        fd[15] = 87u;                /* pen_battery */
        fd[16] = 1u;                 /* pen_hover_status */

        size_t pen_off = (ftype == 17u) ? XRING_NVT_THP_PEN_DATA_OFF_V2 : XRING_NVT_THP_PEN_DATA_OFF_V1;
        size_t mat_bytes = (3u * 3u + 1u * 1u) * 4u; /* 40 B */
        uint8_t *ck_base = fd + pen_off + mat_bytes;

        /* Inner checksum2 covers (pkt + 20) for crc2_len*4 bytes */
        uint32_t crc2_len = (uint32_t)((44u + pen_off + mat_bytes + 4u) / 4u);
        uint16_t csum2 = xring_nvt_thp_calc_checksum(pkt + 20u, (size_t)crc2_len * 2u);
        uint16_t csum2_bar = (uint16_t)(~csum2);
        ck_base[4] = (uint8_t)(csum2 & 0xFFu);
        ck_base[5] = (uint8_t)(csum2 >> 8u);
        if (ftype == 17u) {
            uint32_t crc2_bar = ~crc2_len;
            ck_base[8]  = (uint8_t)(crc2_len & 0xFFu);
            ck_base[9]  = (uint8_t)((crc2_len >> 8u) & 0xFFu);
            ck_base[10] = (uint8_t)((crc2_len >> 16u) & 0xFFu);
            ck_base[11] = (uint8_t)((crc2_len >> 24u) & 0xFFu);
            ck_base[12] = (uint8_t)(csum2_bar & 0xFFu);
            ck_base[13] = (uint8_t)(csum2_bar >> 8u);
            ck_base[16] = (uint8_t)(crc2_bar & 0xFFu);
            ck_base[17] = (uint8_t)((crc2_bar >> 8u) & 0xFFu);
            ck_base[18] = (uint8_t)((crc2_bar >> 16u) & 0xFFu);
            ck_base[19] = (uint8_t)((crc2_bar >> 24u) & 0xFFu);
        } else {
            ck_base[8] = (uint8_t)(csum2_bar & 0xFFu);
            ck_base[9] = (uint8_t)(csum2_bar >> 8u);
        }

        /* Outer header checksum covers (pkt + 20) for crc_len*4 bytes */
        uint32_t crc_len = 40u; /* 160 B */
        uint32_t crc_bar = ~crc_len;
        uint16_t csum = xring_nvt_thp_calc_checksum(pkt + 20u, (size_t)crc_len * 2u);
        uint16_t csum_bar = (uint16_t)(~csum);
        pkt[4]  = (uint8_t)(csum & 0xFFu);
        pkt[5]  = (uint8_t)(csum >> 8u);
        pkt[8]  = (uint8_t)(crc_len & 0xFFu);
        pkt[9]  = (uint8_t)((crc_len >> 8u) & 0xFFu);
        pkt[10] = (uint8_t)((crc_len >> 16u) & 0xFFu);
        pkt[11] = (uint8_t)((crc_len >> 24u) & 0xFFu);
        pkt[12] = (uint8_t)(csum_bar & 0xFFu);
        pkt[13] = (uint8_t)(csum_bar >> 8u);
        pkt[16] = (uint8_t)(crc_bar & 0xFFu);
        pkt[17] = (uint8_t)((crc_bar >> 8u) & 0xFFu);
        pkt[18] = (uint8_t)((crc_bar >> 16u) & 0xFFu);
        pkt[19] = (uint8_t)((crc_bar >> 24u) & 0xFFu);

        xring_nvt_thp_stylus_meta_t meta;
        assert(xring_nvt_thp_parse_stylus_frame(pkt, sizeof(pkt), &meta) == 0);
        assert(meta.frame_data_type == ftype);
        assert(meta.pen_pressure == 4096u);
        assert(meta.pen_btn1 == 1u && meta.pen_btn2 == 0u);
        assert(meta.pen_battery == 87u && meta.pen_hover_status == 1u);
        assert(meta.pen_data_offset == XRING_NVT_THP_PKT_HDR_BYTES + pen_off);

        /* Corrupt 1 bit in pen header -> checksum rejection MUST fire */
        pkt[XRING_NVT_THP_PKT_HDR_BYTES + 4u] ^= 0x01u;
        assert(xring_nvt_thp_parse_stylus_frame(pkt, sizeof(pkt), &meta) < 0);
    }

    /* 2D Tip + Ring centroid & tilt solver */
    const int16_t tip_patch[9] = {
        10,  40, 10,
        40, 400, 40,
        10,  40, 10
    };
    const int16_t ring_patch[9] = {
        10,  20, 40,
        20,  80, 350,
        10,  20, 40
    };
    int32_t tip_x = 0, tip_y = 0, ring_x = 0, ring_y = 0;
    assert(xring_stylus_solve_patch_centroid(tip_patch, 3u, 3u, 50, 1000, 2000, 100, 100, &tip_x, &tip_y) == 0);
    assert(tip_x == 1100 && tip_y == 2100);
    assert(xring_stylus_solve_patch_centroid(ring_patch, 3u, 3u, 50, 1000, 2000, 100, 100, &ring_x, &ring_y) == 0);
    assert(ring_x > tip_x);

    /* Non-square patch (3 rows x 5 cols) with distinct pitch_x=100, pitch_y=250 */
    const int16_t rect_patch[15] = {
        0,   0,   0,   0, 0,
        0,   0,   0,   0, 0,
        0,   0,   0, 500, 0 /* row=2, col=3 */
    };
    int32_t rx = 0, ry = 0;
    assert(xring_stylus_solve_patch_centroid(rect_patch, 3u, 5u, 50, 0, 0, 100, 250, &rx, &ry) == 0);
    assert(rx == 300 && ry == 500);

    int8_t tx_deg = 0, ty_deg = 0;
    xring_stylus_solve_tilt_deg(tip_x, tip_y, ring_x, ring_y, 100, &tx_deg, &ty_deg);
    assert(tx_deg >= 30 && tx_deg <= 60);
    assert(ty_deg >= -5 && ty_deg <= 5);

    /* 0x0D/0x02 Pen HID report (12 B) + descriptor check */
    size_t pdesc_len = 0u;
    const uint8_t *pdesc = xring_stylus_hid_descriptor(&pdesc_len);
    assert(pdesc != NULL && pdesc_len >= 64u);
    assert(pdesc[0] == 0x05u && pdesc[1] == 0x0Du && pdesc[2] == 0x09u && pdesc[3] == 0x02u);

    xring_stylus_sample_t samp = {
        .x = 16384u,
        .y = 8192u,
        .pressure = 4096u,
        .tilt_x_deg = 25,
        .tilt_y_deg = -15,
        .flags = XRING_STYLUS_FLAG_TIP | XRING_STYLUS_FLAG_BARREL1 | XRING_STYLUS_FLAG_IN_RANGE,
        .transducer_id = 1u,
        .battery_pct = 88u,
    };
    uint8_t pen_rpt[16];
    assert(xring_stylus_encode_hid_report(pen_rpt, sizeof(pen_rpt), &samp) == XRING_HID_STYLUS_REPORT_BYTES);
    assert(pen_rpt[0] == XRING_HID_RPT_ID_STYLUS);
    assert(pen_rpt[1] == (XRING_STYLUS_FLAG_TIP | XRING_STYLUS_FLAG_BARREL1 | XRING_STYLUS_FLAG_IN_RANGE));
    assert((uint16_t)(pen_rpt[2] | ((uint16_t)pen_rpt[3] << 8)) == 16384u);
    assert((uint16_t)(pen_rpt[6] | ((uint16_t)pen_rpt[7] << 8)) == 4096u);
    assert((int8_t)pen_rpt[8] == 25 && (int8_t)pen_rpt[9] == -15);
    assert(pen_rpt[11] == 88u);

    /* Pen magnetic dock Hall + SC96231 state decoder */
    assert(xring_stylus_decode_dock_state(0x00u, 0u, false) == XRING_PEN_DOCK_UNDOCKED);
    assert(xring_stylus_decode_dock_state(0x03u, 0x01u, false) == XRING_PEN_DOCK_ATTACHED_IDLE);
    assert(xring_stylus_decode_dock_state(0x03u, 0x03u, true) == XRING_PEN_DOCK_CHARGING);
    /* Safety interlock: if dock hall says detached, charging MUST NEVER be reported/allowed */
    assert(xring_stylus_decode_dock_state(0x00u, 0x03u, true) == XRING_PEN_DOCK_UNDOCKED);
}

static void test_diag_format_and_core_selftest(void)
{
    uint32_t passed = 0u;
    assert(xring_sensors_core_selftest(&passed) == 0);
    assert(passed == XRING_SENSORS_SELFTEST_COUNT);

    xring_sensors_diag_snapshot_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.enabled = 1u;
    snap.autobrightness = 0u;
    snap.qemu = 1u;
    snap.selftest_ok = 1u;
    snap.shub_status = XRING_SH_FLAG_ALL_READY;
    snap.pl320_id = XRING_PL320_PERIPHID;
    snap.orient = XRING_ORIENT_LANDSCAPE_LEFT;
    snap.ax_mg = -980;
    snap.ay_mg = -120;
    snap.az_mg = 45;
    snap.lux = 320u;
    snap.nits1616 = 215 << 16;
    snap.pen_dock = XRING_PEN_DOCK_ATTACHED_IDLE;
    snap.imu_reports = 12u;
    snap.als_reports = 4u;
    snap.stylus_reports = 7u;

    char line[384];
    size_t n = xring_sensors_format_diag_line(line, sizeof(line), &snap);
    assert(n > 40u && n < sizeof(line));
    assert(strchr(line, '\r') == NULL);
    assert(strchr(line, '\n') == NULL);
    assert(strstr(line, "sensors ") == line);
    assert(strstr(line, "en=1") != NULL);
    assert(strstr(line, "st=1") != NULL);
    assert(strstr(line, "orient=3") != NULL);
    assert(strstr(line, "lux=320") != NULL);
    assert(strstr(line, "nits=215") != NULL);
}

static void test_imu_rotation_hid_and_com4_cmd(void)
{
    /* 1. Sensor-first HID descriptors for Accel (0x20/0x73), Gyro (0x20/0x76), Orient (0x20/0x8A) */
    assert(sizeof(XRING_HID_DESC_MOTION_ACCEL) == 65u);
    assert(sizeof(XRING_HID_DESC_MOTION_GYRO) == 65u);
    assert(sizeof(XRING_HID_DESC_MOTION_ORIENT) == 92u);
    /* Every descriptor MUST start with Sensor (0x20) Collection (Report ID 2) and end with Keyboard opener (0x01/0x06, Report ID 1) */
    const uint8_t *descs[3] = {
        XRING_HID_DESC_MOTION_ACCEL,
        XRING_HID_DESC_MOTION_GYRO,
        XRING_HID_DESC_MOTION_ORIENT,
    };
    const size_t lens[3] = {
        sizeof(XRING_HID_DESC_MOTION_ACCEL),
        sizeof(XRING_HID_DESC_MOTION_GYRO),
        sizeof(XRING_HID_DESC_MOTION_ORIENT),
    };
    const uint8_t usages[3] = { 0x73u, 0x76u, 0x8Au };
    for (int i = 0; i < 3; ++i) {
        assert(descs[i][0] == 0x05u && descs[i][1] == 0x20u);
        assert(descs[i][2] == 0x09u && descs[i][3] == usages[i]);
        assert(descs[i][4] == 0xA1u && descs[i][5] == 0x01u);
        assert(descs[i][6] == 0x85u && descs[i][7] == 0x02u);
        /* Tail 33 bytes are the Keyboard opener (0x01/0x06, Report ID 1, usages 0x00..0x03) */
        const uint8_t *tail = descs[i] + (lens[i] - 33u);
        assert(tail[0] == 0x05u && tail[1] == 0x01u);
        assert(tail[2] == 0x09u && tail[3] == 0x06u);
        assert(tail[6] == 0x85u && tail[7] == 0x01u);
        assert(tail[10] == 0x19u && tail[11] == 0x00u);
        assert(tail[12] == 0x29u && tail[13] == 0x03u);
    }

    /* 2. 4-way orientation presets (including cm_orient -> 0xFF0C usage mapping) */
    xring_imu_motion_sample_t s;
    assert(xring_imu_sample_from_preset(0u, &s) == 0);
    assert(s.ax_mg == 0 && s.ay_mg == -1000 && s.az_mg == 0 && s.tilt_y_ddeg == -900);
    assert(s.cm_orient == XRING_CM_ORIENT_PORTRAIT);
    assert(xring_imu_cm_usage_from_orient(s.cm_orient) == XRING_HID_USAGE_AVM_ORIENT_PORTRAIT);

    assert(xring_imu_sample_from_preset(1u, &s) == 0);
    assert(s.ax_mg == -1000 && s.ay_mg == 0 && s.tilt_x_ddeg == -900);
    assert(s.cm_orient == XRING_CM_ORIENT_LANDSCAPE_LEFT);
    assert(xring_imu_cm_usage_from_orient(s.cm_orient) == XRING_HID_USAGE_AVM_ORIENT_LANDSCAPE_L);

    assert(xring_imu_sample_from_preset(2u, &s) == 0);
    assert(s.ax_mg == 0 && s.ay_mg == 1000 && s.tilt_y_ddeg == 900);
    assert(s.cm_orient == XRING_CM_ORIENT_PORTRAIT_UPSIDEDOWN);
    assert(xring_imu_cm_usage_from_orient(s.cm_orient) == XRING_HID_USAGE_AVM_ORIENT_PORTRAIT_UD);

    assert(xring_imu_sample_from_preset(3u, &s) == 0);
    assert(s.ax_mg == 1000 && s.ay_mg == 0 && s.tilt_x_ddeg == 900);
    assert(s.cm_orient == XRING_CM_ORIENT_LANDSCAPE_RIGHT);
    assert(xring_imu_cm_usage_from_orient(s.cm_orient) == XRING_HID_USAGE_AVM_ORIENT_LANDSCAPE_R);

    assert(xring_imu_sample_from_preset(4u, &s) < 0);
    assert(xring_imu_sample_from_preset(0u, NULL) < 0);

    /* 3. Arbitrary accel -> tilt + preset + cm_orient + clamping */
    assert(xring_imu_sample_from_accel_mg(950, 50, -100, &s) == 0);
    assert(s.preset == XRING_ORIENT_PRESET_LANDSCAPE_RIGHT);
    assert(s.cm_orient == XRING_CM_ORIENT_LANDSCAPE_RIGHT);
    assert(s.tilt_x_ddeg == 855 && s.tilt_y_ddeg == 45 && s.tilt_z_ddeg == -90);
    assert(xring_imu_sample_from_accel_mg(50000, -50000, 0, &s) == 0);
    assert(s.ax_mg == XRING_IMU_MAX_ABS_MG && s.ay_mg == -XRING_IMU_MAX_ABS_MG);
    assert(s.tilt_x_ddeg == XRING_IMU_MAX_ABS_TILT_DDEG && s.tilt_y_ddeg == -XRING_IMU_MAX_ABS_TILT_DDEG);
    assert(xring_imu_cm_orient_from_accel_mg(0, 0, -1000) == XRING_CM_ORIENT_FACE_UP);
    assert(xring_imu_cm_orient_from_accel_mg(0, 0, 1000) == XRING_CM_ORIENT_FACE_DOWN);
    assert(xring_imu_cm_orient_from_accel_mg(0, 0, 0) == XRING_CM_ORIENT_AMBIGUOUS);

    /* 4. HID report encoders (7 bytes for Accel/Gyro/legacy orient) */
    uint8_t rpt[XRING_HID_MOTION_REPORT_BYTES];
    assert(xring_imu_hid_encode_accel_report(rpt, -1000, 500, -250) == 0);
    assert(rpt[0] == XRING_HID_MOTION_REPORT_ID_DATA);
    assert(xring_imu_get_i16_le(&rpt[1]) == -1000);
    assert(xring_imu_get_i16_le(&rpt[3]) == 500);
    assert(xring_imu_get_i16_le(&rpt[5]) == -250);

    assert(xring_imu_hid_encode_gyro_report(rpt, 120, -340, 0) == 0);
    assert(rpt[0] == XRING_HID_MOTION_REPORT_ID_DATA);
    assert(xring_imu_get_i16_le(&rpt[1]) == 120);
    assert(xring_imu_get_i16_le(&rpt[3]) == -340);

    assert(xring_imu_hid_encode_orient_report(rpt, -2500, 2500, 450) == 0);
    assert(xring_imu_get_i16_le(&rpt[1]) == -1800);
    assert(xring_imu_get_i16_le(&rpt[3]) == 1800);
    assert(xring_imu_get_i16_le(&rpt[5]) == 450);

    /* 5. 0xFF15/0x02 mach_absolute_time 8-byte LE payload & event type filter */
    uint8_t ts_buf[XRING_HID_TIMESYNC_PAYLOAD_BYTES];
    assert(xring_imu_hid_encode_timesync_payload(ts_buf, 0x0123456789ABCDEFULL) == 0);
    assert(ts_buf[0] == 0xEFu && ts_buf[7] == 0x01u);
    assert(xring_imu_hid_event_needs_timesync(XRING_HID_EVENT_TYPE_ACCELEROMETER));
    assert(xring_imu_hid_event_needs_timesync(XRING_HID_EVENT_TYPE_GYRO));
    assert(xring_imu_hid_event_needs_timesync(XRING_HID_EVENT_TYPE_ORIENTATION));
    assert(!xring_imu_hid_event_needs_timesync(XRING_HID_EVENT_TYPE_DIGITIZER));
    assert(!xring_imu_hid_event_needs_timesync(XRING_HID_EVENT_TYPE_VENDOR_DEFINED));

    /* 6. COM4 command parser: sensors.orient <0..3> & sensors.imu <x> <y> <z> */
    xring_sensors_cmd_t cmd;
    assert(xring_sensors_parse_cmd("sensors.orient 0", &cmd) == 0);
    assert(cmd.kind == XRING_SENSORS_CMD_ORIENT && cmd.orient == 0u);
    assert(xring_sensors_parse_cmd("  sensors.orient\t3\r\n", &cmd) == 0);
    assert(cmd.kind == XRING_SENSORS_CMD_ORIENT && cmd.orient == 3u);
    assert(xring_sensors_parse_cmd("sensors.orient 4", &cmd) < 0);
    assert(xring_sensors_parse_cmd("sensors.orient -1", &cmd) < 0);
    assert(xring_sensors_parse_cmd("sensors.orient 1 extra", &cmd) < 0);
    assert(xring_sensors_parse_cmd("sensors.orient abc", &cmd) < 0);

    assert(xring_sensors_parse_cmd("sensors.imu -1000 0 250", &cmd) == 0);
    assert(cmd.kind == XRING_SENSORS_CMD_IMU && cmd.ax_mg == -1000 && cmd.ay_mg == 0 && cmd.az_mg == 250);
    assert(xring_sensors_parse_cmd("sensors.imu +1000 -500 0\n", &cmd) == 0);
    assert(cmd.kind == XRING_SENSORS_CMD_IMU && cmd.ax_mg == 1000 && cmd.ay_mg == -500 && cmd.az_mg == 0);
    assert(xring_sensors_parse_cmd("sensors.imu 1000 0", &cmd) < 0);
    assert(xring_sensors_parse_cmd("sensors.imu 1000 0 0 1", &cmd) < 0);
    assert(xring_sensors_parse_cmd("sensors.imu 99999 0 0", &cmd) < 0);
    assert(xring_sensors_parse_cmd("sensors.unknown 1", &cmd) < 0);
}

/* Minimal USB HID 1.11 structural descriptor verifier for Host TDD */
typedef struct {
    uint32_t report_bits[16];
    uint32_t top_pages[8];
    uint32_t top_usages[8];
    uint32_t top_count;
    uint32_t cm_orient_bits;
    uint32_t tilt_axes_found;
    uint32_t kbd_usages_ge_a;
    int32_t  cm_unit_exp;
    int32_t  tilt_unit_exp;
    int32_t  kbd_unit_exp;
} hid_desc_parse_result_t;

static void parse_hid_descriptor_strict(const uint8_t *buf, size_t len, hid_desc_parse_result_t *res)
{
    memset(res, 0, sizeof(*res));
    res->cm_unit_exp = -99;
    res->tilt_unit_exp = -99;
    res->kbd_unit_exp = -99;

    uint32_t usage_page = 0u;
    uint32_t report_id = 0u;
    uint32_t report_size = 0u;
    uint32_t report_count = 0u;
    int32_t  unit_exp = 0;
    uint32_t local_usages[16];
    uint32_t local_usage_cnt = 0u;
    uint32_t usage_min = 0u, usage_max = 0u;
    bool     has_min = false, has_max = false;
    int      depth = 0;

    size_t i = 0u;
    while (i < len) {
        uint8_t b = buf[i++];
        assert(b != 0xFEu); /* No long items expected */
        uint32_t sz_code = b & 0x03u;
        uint32_t sz = (sz_code == 3u) ? 4u : sz_code;
        uint32_t type = (b >> 2u) & 0x03u;
        uint32_t tag = (b >> 4u) & 0x0Fu;
        assert(i + sz <= len);
        uint32_t uval = 0u;
        for (uint32_t k = 0u; k < sz; ++k) {
            uval |= ((uint32_t)buf[i + k]) << (k * 8u);
        }
        i += sz;

        if (type == 1u) { /* Global */
            if (tag == 0u) usage_page = uval;
            else if (tag == 5u) {
                /* 4-bit two's complement nibble */
                uint32_t nib = uval & 0x0Fu;
                unit_exp = (nib >= 8u) ? (int32_t)nib - 16 : (int32_t)nib;
            }
            else if (tag == 7u) report_size = uval;
            else if (tag == 8u) { assert(uval < 16u); report_id = uval; }
            else if (tag == 9u) report_count = uval;
        } else if (type == 2u) { /* Local */
            if (tag == 0u) {
                assert(local_usage_cnt < 16u);
                local_usages[local_usage_cnt++] = uval;
            } else if (tag == 1u) {
                usage_min = uval;
                has_min = true;
            } else if (tag == 2u) {
                usage_max = uval;
                has_max = true;
            }
        } else if (type == 0u) { /* Main */
            if (tag == 0xAu) { /* Collection */
                if (depth == 0) {
                    assert(res->top_count < 8u);
                    res->top_pages[res->top_count] = usage_page;
                    res->top_usages[res->top_count] = (local_usage_cnt > 0u) ? local_usages[0] : 0u;
                    res->top_count++;
                }
                depth++;
            } else if (tag == 0xCu) { /* End Collection */
                assert(depth > 0);
                depth--;
            } else if (tag == 0x8u) { /* Input */
                bool is_const = (uval & 0x01u) != 0u;
                res->report_bits[report_id] += report_size * report_count;
                if (!is_const) {
                    if (usage_page == XRING_HID_PAGE_APPLE_VENDOR_MOTION && has_min && has_max) {
                        assert(usage_min == XRING_HID_USAGE_AVM_ORIENT_AMBIGUOUS);
                        assert(usage_max == XRING_HID_USAGE_AVM_ORIENT_FACE_DOWN);
                        assert(report_size == 1u && report_count == 7u);
                        res->cm_orient_bits += report_count;
                        res->cm_unit_exp = unit_exp;
                    } else if (usage_page == XRING_HID_PAGE_SENSOR && local_usage_cnt == 3u &&
                               local_usages[0] == 0x047Fu && local_usages[1] == 0x0480u &&
                               local_usages[2] == 0x0481u) {
                        res->tilt_axes_found = 3u;
                        res->tilt_unit_exp = unit_exp;
                    } else if (usage_page == 0x07u) {
                        res->kbd_unit_exp = unit_exp;
                        if (has_min && has_max) {
                            for (uint32_t u = usage_min; u <= usage_max; ++u) {
                                if (u >= 0x04u) res->kbd_usages_ge_a++;
                            }
                        }
                    }
                }
            }
            /* Main items reset local state per USB HID 1.11 section 6.2.2.8 */
            local_usage_cnt = 0u;
            has_min = false;
            has_max = false;
        }
    }
    assert(depth == 0);
}

/* Exact simulation of 24A446 IOHIDEventDriver::handleDeviceOrientationReport CMUsage loop */
static uint32_t sim_iohid_cm_orient_dispatch(uint8_t prev_bits, uint8_t cur_bits)
{
    for (uint32_t idx = 0u; idx < XRING_HID_AVM_ORIENT_USAGE_COUNT; ++idx) {
        bool pre_val = ((prev_bits >> idx) & 1u) != 0u;
        bool cur_val = ((cur_bits >> idx) & 1u) != 0u;
        if (cur_val && !pre_val) {
            return XRING_HID_USAGE_AVM_ORIENT_AMBIGUOUS + idx;
        }
    }
    return 0u; /* No rising edge -> no kIOHIDOrientationTypeCMUsage event */
}

static void test_0xff0c_discrete_orient_hid_and_edge_sim(void)
{
    /* 1. Structural HID 1.11 parse of all 3 motion descriptors */
    hid_desc_parse_result_t acc_p, gyr_p, ori_p;
    parse_hid_descriptor_strict(XRING_HID_DESC_MOTION_ACCEL, sizeof(XRING_HID_DESC_MOTION_ACCEL), &acc_p);
    parse_hid_descriptor_strict(XRING_HID_DESC_MOTION_GYRO, sizeof(XRING_HID_DESC_MOTION_GYRO), &gyr_p);
    parse_hid_descriptor_strict(XRING_HID_DESC_MOTION_ORIENT, sizeof(XRING_HID_DESC_MOTION_ORIENT), &ori_p);

    assert(acc_p.top_count == 2u && acc_p.top_pages[0] == 0x20u && acc_p.top_usages[0] == 0x73u);
    assert(acc_p.top_pages[1] == 0x01u && acc_p.top_usages[1] == 0x06u);
    assert(acc_p.report_bits[1] == 8u && acc_p.report_bits[2] == 48u);
    assert(acc_p.kbd_usages_ge_a == 0u && acc_p.kbd_unit_exp == 0);

    assert(gyr_p.top_count == 2u && gyr_p.top_pages[0] == 0x20u && gyr_p.top_usages[0] == 0x76u);
    assert(gyr_p.top_pages[1] == 0x01u && gyr_p.top_usages[1] == 0x06u);
    assert(gyr_p.report_bits[1] == 8u && gyr_p.report_bits[2] == 48u);
    assert(gyr_p.kbd_usages_ge_a == 0u && gyr_p.kbd_unit_exp == 0);

    /* DeviceOrientation: Report ID 2 MUST be 56 bits (7 bytes payload -> 8 bytes w/ Report ID) */
    assert(ori_p.top_count == 2u && ori_p.top_pages[0] == 0x20u && ori_p.top_usages[0] == 0x8Au);
    assert(ori_p.top_pages[1] == 0x01u && ori_p.top_usages[1] == 0x06u);
    assert(ori_p.report_bits[1] == 8u && ori_p.report_bits[2] == 56u);
    assert(ori_p.cm_orient_bits == 7u && ori_p.cm_unit_exp == 0);
    assert(ori_p.tilt_axes_found == 3u && ori_p.tilt_unit_exp == -1);
    assert(ori_p.kbd_usages_ge_a == 0u && ori_p.kbd_unit_exp == 0);

    /* 2. Exhaustive 8-byte xring_imu_build_orient_report() check for all 7 discrete 0xFF0C usages */
    uint8_t rpt[XRING_HID_ORIENT_CM_REPORT_BYTES];
    for (uint32_t cm = 0u; cm < XRING_CM_ORIENT_COUNT; ++cm) {
        assert(xring_imu_build_orient_report(rpt, cm, -2000, 2000, (int32_t)(cm * 100u)) == 0);
        assert(rpt[0] == XRING_HID_MOTION_REPORT_ID_DATA);
        assert(rpt[1] == (uint8_t)(1u << cm));
        assert((rpt[1] & 0x80u) == 0u); /* Pad bit MUST stay 0 */
        assert(xring_imu_get_i16_le(&rpt[2]) == -XRING_IMU_MAX_ABS_TILT_DDEG);
        assert(xring_imu_get_i16_le(&rpt[4]) == XRING_IMU_MAX_ABS_TILT_DDEG);
        assert(xring_imu_get_i16_le(&rpt[6]) == (int16_t)(cm * 100u));
        assert(xring_imu_cm_usage_from_orient(cm) == 0x64u + cm);
    }
    assert(xring_imu_build_orient_report(rpt, XRING_CM_ORIENT_COUNT, 0, 0, 0) < 0);
    assert(xring_imu_build_orient_report(NULL, XRING_CM_ORIENT_PORTRAIT, 0, 0, 0) < 0);

    /* 3. Simulate IOHIDEventDriver::handleDeviceOrientationReport() rising-edge transitions */
    uint8_t prev = 0x00u; /* All IOHIDElements start at 0 at boot */
    xring_imu_motion_sample_t s;

    /* Preset 0 (Portrait) -> 0x65 */
    assert(xring_imu_sample_from_preset(0u, &s) == 0);
    assert(xring_imu_build_orient_report(rpt, s.cm_orient, s.tilt_x_ddeg, s.tilt_y_ddeg, s.tilt_z_ddeg) == 0);
    assert(sim_iohid_cm_orient_dispatch(prev, rpt[1]) == 0x65u);
    prev = rpt[1];

    /* 200ms keepalive repeat with same Portrait -> MUST emit 0 (no duplicate CMUsage spam!) */
    assert(sim_iohid_cm_orient_dispatch(prev, rpt[1]) == 0u);

    /* Preset 1 (LandscapeLeft) -> 0x67 */
    assert(xring_imu_sample_from_preset(1u, &s) == 0);
    assert(xring_imu_build_orient_report(rpt, s.cm_orient, s.tilt_x_ddeg, s.tilt_y_ddeg, s.tilt_z_ddeg) == 0);
    assert(sim_iohid_cm_orient_dispatch(prev, rpt[1]) == 0x67u);
    prev = rpt[1];

    /* Preset 2 (PortraitUpsideDown) -> 0x66 */
    assert(xring_imu_sample_from_preset(2u, &s) == 0);
    assert(xring_imu_build_orient_report(rpt, s.cm_orient, s.tilt_x_ddeg, s.tilt_y_ddeg, s.tilt_z_ddeg) == 0);
    assert(sim_iohid_cm_orient_dispatch(prev, rpt[1]) == 0x66u);
    prev = rpt[1];

    /* Preset 3 (LandscapeRight) -> 0x68 */
    assert(xring_imu_sample_from_preset(3u, &s) == 0);
    assert(xring_imu_build_orient_report(rpt, s.cm_orient, s.tilt_x_ddeg, s.tilt_y_ddeg, s.tilt_z_ddeg) == 0);
    assert(sim_iohid_cm_orient_dispatch(prev, rpt[1]) == 0x68u);
    prev = rpt[1];

    /* Return to Preset 0 (Portrait) -> 0x65 */
    assert(xring_imu_sample_from_preset(0u, &s) == 0);
    assert(xring_imu_build_orient_report(rpt, s.cm_orient, s.tilt_x_ddeg, s.tilt_y_ddeg, s.tilt_z_ddeg) == 0);
    assert(sim_iohid_cm_orient_dispatch(prev, rpt[1]) == 0x65u);
    prev = rpt[1];

    /* FaceUp (0x69), FaceDown (0x6A), Ambiguous (0x64) */
    assert(xring_imu_build_orient_report(rpt, XRING_CM_ORIENT_FACE_UP, 0, 0, 900) == 0);
    assert(sim_iohid_cm_orient_dispatch(prev, rpt[1]) == 0x69u);
    prev = rpt[1];
    assert(xring_imu_build_orient_report(rpt, XRING_CM_ORIENT_FACE_DOWN, 0, 0, -900) == 0);
    assert(sim_iohid_cm_orient_dispatch(prev, rpt[1]) == 0x6Au);
    prev = rpt[1];
    assert(xring_imu_build_orient_report(rpt, XRING_CM_ORIENT_AMBIGUOUS, 0, 0, 0) == 0);
    assert(sim_iohid_cm_orient_dispatch(prev, rpt[1]) == 0x64u);
}

static void test_post_match_usage_stripping_policy(void)
{
    assert(xring_imu_hid_core_selftest() == 0);

    /* 1. NO role may strip {0x01, 0x06} inside ViolinHidInput::start() */
    for (uint32_t r = 0u; r < (uint32_t)XRING_HID_ROLE_COUNT; ++r) {
        xring_hid_role_t role = (xring_hid_role_t)r;
        assert(!xring_hid_should_strip_usage_in_start(role));

        /* Pre-match plan MUST keep {0x01, 0x06} so IOHIDInterface->provider->matchPropertyTable succeeds */
        xring_hid_role_usage_plan_t pre;
        assert(xring_hid_compute_usage_plan(role, false, false, &pre) == 0);
        assert(xring_hid_usage_plan_contains_pair(&pre, XRING_HID_PAGE_GENERIC_DESKTOP, XRING_HID_USAGE_GD_KEYBOARD));
        assert(!(pre.primary_page == XRING_HID_PAGE_GENERIC_DESKTOP && pre.primary_usage == XRING_HID_USAGE_GD_KEYBOARD));
        assert(!pre.strip_keyboard_props);

        /* Post-match plan (undocked) MUST strip {0x01, 0x06} so iPadOS virtual keyboard stays visible */
        xring_hid_role_usage_plan_t post;
        assert(xring_hid_compute_usage_plan(role, true, false, &post) == 0);
        assert(!xring_hid_usage_plan_contains_pair(&post, XRING_HID_PAGE_GENERIC_DESKTOP, XRING_HID_USAGE_GD_KEYBOARD));
    }

    /* 2. Exact post-match primary/pair verification for Motion & Pogo roles */
    xring_hid_role_usage_plan_t p;
    assert(xring_hid_compute_usage_plan(XRING_HID_ROLE_MOTION_ACCEL, true, false, &p) == 0);
    assert(p.primary_page == 0xFF00u && p.primary_usage == 0x03u && p.pair_count == 1u && p.strip_keyboard_props);
    assert(xring_hid_usage_plan_contains_pair(&p, 0xFF00u, 0x03u));

    assert(xring_hid_compute_usage_plan(XRING_HID_ROLE_MOTION_GYRO, true, false, &p) == 0);
    assert(p.primary_page == 0xFF00u && p.primary_usage == 0x09u && p.pair_count == 1u && p.strip_keyboard_props);
    assert(xring_hid_usage_plan_contains_pair(&p, 0xFF00u, 0x09u));

    assert(xring_hid_compute_usage_plan(XRING_HID_ROLE_MOTION_ORIENT, true, false, &p) == 0);
    assert(p.primary_page == 0x20u && p.primary_usage == 0x8Au && p.pair_count == 1u && p.strip_keyboard_props);
    assert(xring_hid_usage_plan_contains_pair(&p, 0x20u, 0x8Au));

    /* Pogo undocked: Consumer + Mouse only (no Keyboard) */
    assert(xring_hid_compute_usage_plan(XRING_HID_ROLE_POGO, true, false, &p) == 0);
    assert(p.primary_page == 0x0Cu && p.primary_usage == 0x01u && p.pair_count == 2u && !p.strip_keyboard_props);
    assert(xring_hid_usage_plan_contains_pair(&p, 0x0Cu, 0x01u));
    assert(xring_hid_usage_plan_contains_pair(&p, 0x01u, 0x02u));
    assert(!xring_hid_usage_plan_contains_pair(&p, 0x01u, 0x06u));

    /* Pogo docked: Consumer + Mouse + Keyboard */
    assert(xring_hid_compute_usage_plan(XRING_HID_ROLE_POGO, true, true, &p) == 0);
    assert(p.pair_count == 3u && !p.strip_keyboard_props);
    assert(xring_hid_usage_plan_contains_pair(&p, 0x01u, 0x06u));

    /* Invalid args */
    assert(xring_hid_compute_usage_plan((xring_hid_role_t)99u, true, false, &p) < 0);
    assert(xring_hid_compute_usage_plan(XRING_HID_ROLE_TOUCH, true, false, NULL) < 0);
}

typedef struct {
    uint32_t regs[1024];
    uint8_t  auto_ack_tx_mbox;
    uint8_t  capture_tx_count;
    uint8_t  captured_tx[8][XRING_IPC_MAX_PKT_BYTES];
    uint32_t fail_second_read_off;
    uint32_t read_hits;
} mock_pl320_hw_t;

static uint32_t mock_hw_rd32(void *ctx, uint32_t off)
{
    mock_pl320_hw_t *m = (mock_pl320_hw_t *)ctx;
    assert((off & 3u) == 0u && (off >> 2u) < 1024u);
    m->read_hits++;
    if (m->fail_second_read_off == off && m->read_hits == 2u) {
        return 0u; /* Simulate transient glitch on second double-read */
    }
    return m->regs[off >> 2u];
}

static void mock_hw_wr32(void *ctx, uint32_t off, uint32_t val)
{
    mock_pl320_hw_t *m = (mock_pl320_hw_t *)ctx;
    assert((off & 3u) == 0u && (off >> 2u) < 1024u);
    m->regs[off >> 2u] = val;
    uint32_t tx_send = xring_pl320_mbox_reg_offset(m->auto_ack_tx_mbox, XRING_PL320_REG_SEND);
    if (off == tx_send && val == XRING_PL320_SEND_MSG2DST) {
        if (m->capture_tx_count < 8u) {
            xring_pl320_io_t ro = { mock_hw_rd32, NULL, NULL, m };
            assert(xring_pl320_read_frame_words(&ro, m->auto_ack_tx_mbox,
                                                m->captured_tx[m->capture_tx_count]) == 0);
            m->capture_tx_count++;
        }
        m->regs[off >> 2u] = XRING_PL320_SEND_MSG2SRC;
    }
}

static void mock_hw_delay(void *ctx, uint32_t us)
{
    (void)ctx;
    (void)us;
}

static void test_stage2_pl320_tx_rx_and_long_shm_reasm(void)
{
    static xring_shub_selftest_mock_t st_mock;
    static xring_ipc_rx_reasm_t st_reasm;
    assert(xring_shub_core_selftest_with_scratch(&st_mock, &st_reasm) == 0);

    static mock_pl320_hw_t hw;
    memset(&hw, 0, sizeof(hw));
    xring_pl320_io_t io = { mock_hw_rd32, mock_hw_wr32, mock_hw_delay, &hw };
    xring_pl320_vc_cfg_t vc40 = xring_shub_vc_cfg_data();
    hw.auto_ack_tx_mbox = vc40.tx_mbox;

    /* 1. Send 130-byte LONG packet (splits into 52 + 52 + 26 = 3 PL320 transfers across DR + DR_NEW) */
    uint8_t big_tx[130];
    for (size_t i = 0u; i < sizeof(big_tx); ++i) {
        big_tx[i] = (uint8_t)((i * 7u + 3u) & 0xFFu);
    }
    uint8_t seq = 11u;
    assert(xring_ipc_tx_send_msg(&io, &vc40, &seq, XRING_SH_TAG_SENSOR_FRAMEWORK, 0u,
                                 big_tx, sizeof(big_tx), 1000u, 1000u) == 0);
    assert(seq == 12u);
    assert(hw.capture_tx_count == 3u);
    /* Fix #1: ALL 3 IPC_LONG_PKT chunks MUST have resp=0 (0x40, 0x41, 0x52 — NOT 0x60/0x61/0x72!) */
    assert(hw.captured_tx[0][1] == 0x40u);
    assert(hw.captured_tx[1][1] == 0x41u);
    assert(hw.captured_tx[2][1] == 0x52u);
    /* Verify TX mailbox was cleanly released (SEND=0, SOURCE=0) */
    assert(mock_hw_rd32(&hw, xring_pl320_mbox_reg_offset(vc40.tx_mbox, XRING_PL320_REG_SEND)) == 0u);
    assert(mock_hw_rd32(&hw, xring_pl320_mbox_reg_offset(vc40.tx_mbox, XRING_PL320_REG_SOURCE)) == 0u);

    /* Feed all 3 captured PL320 frames through RX mailbox 7 + reassembler */
    xring_ipc_rx_reasm_t reasm;
    xring_ipc_rx_reasm_init(&reasm);
    xring_ipc_rx_msg_t msg;
    for (uint8_t c = 0u; c < 3u; ++c) {
        assert(xring_pl320_write_frame_words(&io, vc40.rx_mbox, hw.captured_tx[c], XRING_IPC_MAX_PKT_BYTES) == 0);
        io.wr32(io.ctx, xring_pl320_mbox_reg_offset(vc40.rx_mbox, XRING_PL320_REG_MODE), XRING_PL320_MODE_MANUAL_ACK);
        io.wr32(io.ctx, xring_pl320_mbox_reg_offset(vc40.rx_mbox, XRING_PL320_REG_SEND), XRING_PL320_SEND_MSG2DST);
        uint8_t polled[XRING_IPC_MAX_PKT_BYTES];
        assert(xring_pl320_rx_poll(&io, &vc40, polled) == 1);
        /* RX manual ACK must be written */
        assert(mock_hw_rd32(&hw, xring_pl320_mbox_reg_offset(vc40.rx_mbox, XRING_PL320_REG_SEND)) == XRING_PL320_SEND_MSG2SRC);
        int rc = xring_ipc_rx_feed_frame(&reasm, polled, &msg);
        if (c < 2u) {
            assert(rc == 0);
        } else {
            assert(rc == 1);
            assert(msg.pkt_type == XRING_IPC_PKT_TYPE_LONG);
            assert(msg.payload_len == sizeof(big_tx));
            assert(memcmp(msg.payload, big_tx, sizeof(big_tx)) == 0);
        }
    }

    /* 2. SHM packet decode & out-of-window rejection */
    uint8_t shm_wire[XRING_IPC_MAX_PKT_BYTES];
    memset(shm_wire, 0, sizeof(shm_wire));
    assert(xring_ipc_encode_shm_pkt(shm_wire, sizeof(shm_wire), 12u, XRING_SH_TAG_SENSOR_FRAMEWORK, 0u,
                                    false, 0x2000u, 64u, XRING_SHUB_SHM_SH2AP_SIZE) == 0);
    assert(xring_ipc_rx_feed_frame(&reasm, shm_wire, &msg) == 1);
    assert(msg.pkt_type == XRING_IPC_PKT_TYPE_SHM);
    assert(msg.shm_offset == 0x2000u && msg.shm_len == 64u);

    /* Corrupt shm_offset beyond 256 KiB SH2AP window -> MUST reject */
    xring_shub_wr_u32_le(shm_wire + XRING_IPC_PKT_HDR_BYTES, XRING_SHUB_SHM_SH2AP_SIZE - 16u);
    assert(xring_ipc_rx_feed_frame(&reasm, shm_wire, &msg) < 0);
}

static void test_stage2_shub_boot_and_o81a_dts_staging(void)
{
    /* 1. Double-read LPIS_ACTRL + 0x0080 bit 29 (shub_boot_core.c:54-57) */
    static mock_pl320_hw_t actrl;
    memset(&actrl, 0, sizeof(actrl));
    xring_pl320_io_t io = { mock_hw_rd32, mock_hw_wr32, mock_hw_delay, &actrl };
    actrl.regs[XRING_LPIS_ACTRL_SH_DFX_SYS_STATUS >> 2u] = XRING_SH_SYS_STATUS_READY_MASK;
    uint32_t raw = 0u;
    assert(xring_shub_check_sys_status_ready(&io, &raw) == true);
    assert(raw == XRING_SH_SYS_STATUS_READY_MASK);

    /* Glitch on 2nd read MUST return false */
    actrl.read_hits = 0u;
    actrl.fail_second_read_off = XRING_LPIS_ACTRL_SH_DFX_SYS_STATUS;
    assert(xring_shub_check_sys_status_ready(&io, &raw) == false);

    /* Bit 29 == 0 -> false */
    actrl.fail_second_read_off = 0xFFFFu;
    actrl.regs[XRING_LPIS_ACTRL_SH_DFX_SYS_STATUS >> 2u] = 0x1FFFFFFFu;
    assert(xring_shub_check_sys_status_ready(&io, &raw) == false);

    /* 2. Decode BOARD_APP_INIT_END (0xCB12) + FLAG_SH_ALL_READY (0x01 << 24) */
    uint8_t pl[4];
    xring_shub_wr_u32_le(pl, 0x0100CB12u);
    xring_ipc_rx_msg_t rmsg;
    memset(&rmsg, 0, sizeof(rmsg));
    rmsg.header.tag = XRING_SH_TAG_PM_AP_SR;
    rmsg.header.cmd = XRING_SH_CMD_BOOT_STATE;
    rmsg.payload = pl;
    rmsg.payload_len = 4u;
    xring_shub_boot_msg_t bmsg;
    assert(xring_shub_decode_boot_state_pkt(&rmsg, &bmsg) == 0);
    assert(bmsg.valid == 1u && bmsg.boot_state == 0xCB12u && bmsg.recovery_state == 0x01u);

    /* 3. Stage full Android 17 O81A SHUB DTS (0x45300000) and verify exact shub_sensor.ko offsets */
    static uint8_t dts_mem[8192];
    size_t written = xring_shub_build_o81a_dts(dts_mem, sizeof(dts_mem), 0u,
                                               111111ULL, 222222ULL, 333333ULL, 0u);
    assert(written == XRING_SH_DTS_O81A_A17_TOTAL); /* 4672 B */
    assert(xring_shub_rd_u32_le(dts_mem + 0u) == XRING_SH_BSP_DTS_SIZE_A17); /* 0x1058 */
    assert(xring_shub_rd_u16_le(dts_mem + XRING_SH_BSP_OFF_I3C) == 1u);
    assert(xring_shub_rd_u16_le(dts_mem + XRING_SH_BSP_OFF_I3C + 8u) == 3u); /* i3c3 */
    assert(xring_shub_rd_u16_le(dts_mem + XRING_SH_BSP_OFF_CONN) == 1u);
    assert(xring_shub_rd_u64_le(dts_mem + XRING_SH_BSP_OFF_TIMESYNC) == 111111ULL);
    assert(xring_shub_rd_u64_le(dts_mem + XRING_SH_BSP_OFF_TIMESYNC + 8u) == 222222ULL);
    assert(xring_shub_rd_u64_le(dts_mem + XRING_SH_BSP_OFF_TIMESYNC + 16u) == 333333ULL);

    /* Fix #3: sh_app_dts at +0x1058: +0x00 app_dts_start==0, +0x04 app_dts_size==0,
     * excluded_types[0..20] at +0x08..+0x5B (shub_sensor.ko:0x112c add x19, x0, #0x8) */
    const uint8_t *app = dts_mem + XRING_SH_BSP_DTS_SIZE_A17;
    assert(XRING_SH_APP_OFF_EXCLUDED_A17 == 8u);
    assert(xring_shub_rd_u32_le(app + 0u) == 0u);
    assert(xring_shub_rd_u32_le(app + 4u) == 0u);
    assert(xring_shub_rd_u32_le(app + XRING_SH_APP_OFF_EXCLUDED_A17) == 0x01FA2653u);
    assert(xring_shub_rd_u32_le(app + XRING_SH_APP_OFF_EXCLUDED_A17 + 20u * 4u) == 0x00000086u);
    assert(xring_shub_app_dts_header_is_valid(app, 128u) == true);
    /* Simulate old wave2.9m corrupted warm DDR (0x01FA2653 at +0x00) -> MUST detect invalid! */
    uint8_t bad_app[16];
    memset(bad_app, 0, sizeof(bad_app));
    xring_shub_wr_u32_le(bad_app + 0u, 0x01FA2653u);
    xring_shub_wr_u32_le(bad_app + 4u, 0x01FA2656u);
    assert(xring_shub_app_dts_header_is_valid(bad_app, sizeof(bad_app)) == false);

    /* flicker category (hdr 8B + 4 * 32B) -> amg category (hdr 8B + 48B) */
    const uint8_t *flk_hdr = app + XRING_SH_APP_DTS_HDR_A17;
    assert(flk_hdr[0] == XRING_SH_SENSOR_IDX_FLICKER && flk_hdr[1] == 4u);
    const uint8_t *amg_hdr = flk_hdr + XRING_SH_DTS_CAT_HDR_SIZE + (4u * XRING_SH_DTS_COMMON_A17_SIZE);
    assert(amg_hdr[0] == XRING_SH_SENSOR_IDX_AMG && amg_hdr[1] == 1u);
    const uint8_t *amg1 = amg_hdr + XRING_SH_DTS_CAT_HDR_SIZE;
    assert(xring_shub_rd_u16_le(amg1 + 0u) == 8000u); /* bus_speed_khz */
    assert(xring_shub_rd_u16_le(amg1 + 2u) == 0x0000u); /* chip_id_addr */
    assert(amg1[4] == 0x41u);                           /* chip_id_val = BMI323 */
    assert(amg1[5] == XRING_SH_BUS_SPI);
    assert(amg1[6] == 0x0Au);                           /* SPI10 */
    assert(memcmp(amg1 + 8u, "bmi3xy", 6u) == 0);
    assert(amg1[0x17u] == 0u);                          /* A17 preset */
    assert(amg1[0x18u] == XRING_SH_SENSOR_IDX_AMG);     /* A17 index */
    assert(amg1[0x2Au] == 2u && amg1[0x2Bu] == 4u && amg1[0x2Cu] == 5u);
    assert(amg1[0x2Du] == 13u);                         /* irq_num */

    /* End sentinel (add_parse_end_info): 8B hdr[0]=0x0E + 32B common[0x18]=0x0E */
    const uint8_t *end_hdr = dts_mem + written - (XRING_SH_DTS_CAT_HDR_SIZE + XRING_SH_DTS_COMMON_A17_SIZE);
    assert(end_hdr[0] == XRING_SH_SENSOR_IDX_END_A17);
    assert(end_hdr[XRING_SH_DTS_CAT_HDR_SIZE + 0x18u] == XRING_SH_SENSOR_IDX_END_A17);
}

typedef struct {
    uint32_t count;
    uint8_t  types[8];
    uint8_t  flags[8];
    uint16_t lens[8];
} adt_collect_t;

static void adt_collect_cb(const xring_adt_pkt_view_t *pkt, void *ctx)
{
    adt_collect_t *c = (adt_collect_t *)ctx;
    assert(c->count < 8u);
    c->types[c->count] = pkt->type;
    c->flags[c->count] = pkt->bit_flag;
    c->lens[c->count]  = pkt->data_len;
    c->count++;
}

static void test_stage2_adt_framing_and_cmd_padding(void)
{
    uint8_t stream[64];
    const uint8_t p1[4] = { 1u, 2u, 3u, 4u };
    const uint8_t p2[8] = { 9u, 8u, 7u, 6u, 5u, 4u, 3u, 2u };

    /* Unaligned data_len (not multiple of 4) MUST be rejected per shub_adt.c:343 */
    size_t out_len = 0u;
    assert(xring_adt_encode_packet(stream, sizeof(stream), XRING_ADT_TYPE_NORMAL, false, 0x01u, p1, 3u, &out_len) < 0);

    /* Test all 4 alignment pads (0..3) with concatenated CONNECT + NORMAL + RSP + DISCARD */
    for (uint8_t pad = 0u; pad <= 3u; ++pad) {
        memset(stream, 0xCC, sizeof(stream));
        size_t pos = pad;
        size_t n = 0u;
        assert(xring_adt_encode_packet(stream + pos, sizeof(stream) - pos,
                                       XRING_ADT_TYPE_CONNECT, false, 0x01u, NULL, 0u, &n) == 0);
        pos += n;
        assert(xring_adt_encode_packet(stream + pos, sizeof(stream) - pos,
                                       XRING_ADT_TYPE_NORMAL, true, 0x01u, p1, 4u, &n) == 0);
        pos += n;
        assert(xring_adt_encode_packet(stream + pos, sizeof(stream) - pos,
                                       XRING_ADT_TYPE_RSP, false, 0x01u, p2, 8u, &n) == 0);
        pos += n;
        assert(xring_adt_encode_packet(stream + pos, sizeof(stream) - pos,
                                       XRING_ADT_TYPE_DISCARD, false, 0x00u, NULL, 0u, &n) == 0);
        pos += n;

        adt_collect_t col;
        memset(&col, 0, sizeof(col));
        assert(xring_adt_parse_ipc_stream(stream, pos, pad, adt_collect_cb, &col) == 3);
        assert(col.count == 3u);
        assert(col.types[0] == XRING_ADT_TYPE_CONNECT && col.lens[0] == 0u);
        assert(col.types[1] == XRING_ADT_TYPE_NORMAL && col.lens[1] == 4u);
        assert(col.types[2] == XRING_ADT_TYPE_RSP && col.lens[2] == 8u);
    }
    assert(xring_adt_parse_ipc_stream(stream, 10u, 4u, adt_collect_cb, NULL) < 0);
}

static void test_stage2_f32_integer_math_and_android_to_apple_no_double_remap(void)
{
    int32_t v = 0;
    /* Exact IEEE-754 binary32 constants */
    assert(xring_shub_mps2_f32_to_mg(0x00000000u, &v) && v == 0);                 /* +0.0 */
    assert(xring_shub_mps2_f32_to_mg(0x80000000u, &v) && v == 0);                 /* -0.0 */
    assert(xring_shub_mps2_f32_to_mg(0x411CE80Au, &v) && v == 1000);              /* +9.80665 m/s^2 */
    assert(xring_shub_mps2_f32_to_mg(0xC11CE80Au, &v) && v == -1000);             /* -9.80665 m/s^2 */
    assert(xring_shub_mps2_f32_to_mg(0x409CE80Au, &v) && v == 500);               /* +4.903325 m/s^2 */
    assert(xring_shub_mps2_f32_to_mg(0x419CE80Au, &v) && v == 2000);              /* +19.6133 m/s^2 */
    assert(xring_shub_mps2_f32_to_mg(0x00000001u, &v) && v == 0);                 /* subnormal */
    assert(!xring_shub_mps2_f32_to_mg(0x7F800000u, &v));                          /* +Inf rejected */
    assert(!xring_shub_mps2_f32_to_mg(0x7FC00000u, &v));                          /* NaN rejected */
    assert(xring_shub_rads_f32_to_ddps(0x3F800000u, &v) && v == 573);             /* +1.0 rad/s */
    assert(xring_shub_rads_f32_to_ddps(0xC0490FDBu, &v) && v >= -1801 && v <= -1799); /* -pi rad/s */

    /* Android device-frame (SHUB already applied [02 04 05]!) -> Apple CoreMotion HID + Orientation FSM:
     * MUST NOT re-apply [02 04 05]; only negate (proper accel -> gravity reaction) + optional planar_rot. */
    int32_t ax = 0, ay = 0, az = 0;
    /* Android Portrait = (0, +1000 mg, 0) -> Apple Portrait = (0, -1000 mg, 0) -> 0x65 */
    xring_shub_android_to_apple_accel_mg(0, 1000, 0, 0u, &ax, &ay, &az);
    assert(ax == 0 && ay == -1000 && az == 0);
    xring_orientation_fsm_t fsm;
    xring_orientation_fsm_init(&fsm, 2u);
    (void)xring_orientation_fsm_update(&fsm, ax, ay, az);
    assert(xring_orientation_fsm_update(&fsm, ax, ay, az) == XRING_ORIENT_PORTRAIT);

    /* Android FaceUp = (0, 0, +1000 mg) -> Apple FaceUp = (0, 0, -1000 mg) -> 0x69 */
    xring_shub_android_to_apple_accel_mg(0, 0, 1000, 0u, &ax, &ay, &az);
    assert(ax == 0 && ay == 0 && az == -1000);
    (void)xring_orientation_fsm_update(&fsm, ax, ay, az);
    assert(xring_orientation_fsm_update(&fsm, ax, ay, az) == XRING_ORIENT_FACE_UP);
    assert(fsm.last_upright == XRING_ORIENT_PORTRAIT);

    /* Verify planar_rot=1 (90 deg CW around Z): Android (0, +1000, 0) -> Apple (-1000, 0, 0) (LandscapeLeft) */
    xring_shub_android_to_apple_accel_mg(0, 1000, 0, 1u, &ax, &ay, &az);
    assert(ax == -1000 && ay == 0 && az == 0);

    /* Verify planar_rot=4 (PROTOCOL.md §6.2 swapped planar (-y, -x, -z)): (+859, +4, +495) -> (-4, -859, -495) */
    xring_shub_android_to_apple_accel_mg(859, 4, 495, 4u, &ax, &ay, &az);
    assert(ax == -4 && ay == -859 && az == -495);
}

/* Mock SPMI Ch1 controller for LLDO3/MLDO4/HLDO6 allowlist & handshake TDD */
typedef struct {
    uint8_t  pmic_regs[0x2000];
    uint32_t data0;
    uint32_t cmd_state;
    uint32_t pending_done;
    uint32_t write_count;
} mock_spmi_ch1_t;

static uint32_t mock_spmi_rd32(void *ctx, uint32_t off)
{
    mock_spmi_ch1_t *m = (mock_spmi_ch1_t *)ctx;
    if (off == XRING_SPMI_CH1_DATA0) return m->data0;
    if (off == XRING_SPMI_CH1_CMD) {
        if (m->pending_done > 0u) {
            m->pending_done--;
            return XRING_SPMI_TRANS_DONE; /* 1st read: DONE=1; 2nd read: DONE=0, FAIL=0 */
        }
        return 0u;
    }
    return 0u;
}

static void mock_spmi_wr32(void *ctx, uint32_t off, uint32_t val)
{
    mock_spmi_ch1_t *m = (mock_spmi_ch1_t *)ctx;
    if (off == XRING_SPMI_CH1_DATA0) {
        m->data0 = val;
        return;
    }
    if (off == XRING_SPMI_CH1_CMD && (val & XRING_SPMI_CMD_EN) != 0u) {
        uint8_t usid = (uint8_t)((val >> XRING_SPMI_SLAVEID_SHIFT) & 0x0Fu);
        uint16_t addr = (uint16_t)((val >> XRING_SPMI_SLAVEADDR_SHIFT) & 0xFFFFu);
        uint8_t opc = (uint8_t)(val & 0xFFu);
        assert(usid == XRING_PMIC_MAIN_USID);
        assert(addr < 0x2000u);
        if (opc == XRING_SPMI_OPC_EXT_READL) {
            m->data0 = m->pmic_regs[addr];
        } else if (opc == XRING_SPMI_OPC_EXT_WRITEL) {
            uint8_t b = (uint8_t)(m->data0 & 0xFFu);
            /* Hardware latches VR_EN (bit 7) whenever SW_EN (bit 0) is set on PWR_REG */
            if ((addr == XRING_PMIC_LLDO3_PWR_REG || addr == XRING_PMIC_MLDO4_PWR_REG ||
                 addr == XRING_PMIC_HLDO6_PWR_REG) && (b & 0x01u) != 0u) {
                b |= 0x80u;
            }
            m->pmic_regs[addr] = b;
            m->write_count++;
        }
        m->pending_done = 1u;
    }
}

typedef struct {
    uint32_t rsp_seen;
    uint32_t info_seen;
    uint32_t accel_seen;
    uint32_t orient_seen;
    uint32_t discovered_acc_id;
    int32_t  last_ax;
    int32_t  last_ay;
    int32_t  last_az;
    int8_t   last_dev_orient;
} hal_rx_check_t;

static void hal_rx_check_cb(const xring_adt_pkt_view_t *pkt, void *ctx)
{
    hal_rx_check_t *c = (hal_rx_check_t *)ctx;
    if (pkt->type == XRING_ADT_TYPE_RSP) {
        xring_xrs_rsp_t rsp;
        assert(xring_xrs_decode_rsp(pkt->data, pkt->data_len, &rsp) == 0);
        assert(rsp.sensor_id == 89u && rsp.req_action == 1u && rsp.status == 0);
        c->rsp_seen++;
    } else if (pkt->type == XRING_ADT_TYPE_NORMAL) {
        xring_xrs_event_view_t evt;
        assert(xring_xrs_decode_event_hdr(pkt->data, pkt->data_len, &evt) == 0);
        if (evt.event_type == XRING_XRS_EVT_SENSOR_INFO_RSP) {
            uint32_t xid = 0u;
            assert(xring_xrs_find_sensor_id_in_info_list(evt.data, evt.data_len, 1, &xid));
            c->discovered_acc_id = xid;
            c->info_seen++;
        } else if (evt.event_type == XRING_XRS_EVT_DATA_NON_WAKEUP && evt.sensor_id == 89u) {
            xring_xrs_imu_decoded_t im;
            assert(xring_xrs_decode_imu_sample(evt.data, evt.data_len, false, &im) == 0);
            assert(im.timestamp_ns == 11191527452LL);
            c->last_ax = im.x;
            c->last_ay = im.y;
            c->last_az = im.z;
            c->accel_seen++;
        } else if (evt.event_type == XRING_XRS_EVT_DATA_NON_WAKEUP && evt.sensor_id == 101u) {
            xring_xrs_dev_orient_decoded_t dori;
            assert(xring_xrs_decode_device_orient_sample(evt.data, evt.data_len, &dori) == 0);
            c->last_dev_orient = dori.orientation;
            c->orient_seen++;
        }
    }
}

static void test_stage2_protocol_md_hex_vectors_and_pmic_rails(void)
{
    /* 1. Verify EVERY AP->SH TX hex vector in outputs/sensors-stage2-shub/PROTOCOL.md §5 byte-for-byte */
    xring_shub_selftest_mock_t hw;
    memset(&hw, 0, sizeof(hw));
    xring_pl320_io_t io = { xring_shub_st_rd32, xring_shub_st_wr32, xring_shub_st_delay, &hw };
    xring_pl320_vc_cfg_t vc42 = xring_shub_vc_cfg_default();
    xring_pl320_vc_cfg_t vc40 = xring_shub_vc_cfg_data();
    hw.auto_ack_tx_mbox = 0u;
    uint8_t wire[XRING_IPC_MAX_PKT_BYTES];

    /* Step 0a: TimeSync (VC 0x42, seq=2, resp=0): 02 10 08 00 01 00 00 00 */
    uint8_t seq42 = 2u;
    assert(xring_ipc_tx_send_msg(&io, &vc42, &seq42, XRING_SH_TAG_TIME_SYNC, XRING_SH_CMD_TIME_UPDATE,
                                 NULL, 0u, 1000u, 1000u) == 0);
    assert(xring_pl320_read_frame_words(&io, 0u, wire) == 0);
    static const uint8_t kExpTs[8] = { 0x02u, 0x10u, 0x08u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u };
    assert(memcmp(wire, kExpTs, sizeof(kExpTs)) == 0);

    /* Step 0b: A17 Boot Probe (VC 0x42, seq=1, resp=0): 01 10 17 00 05 00 00 00 */
    seq42 = 1u;
    assert(xring_ipc_tx_send_msg(&io, &vc42, &seq42, XRING_SH_TAG_A17_BOOT_PROBE, XRING_SH_CMD_A17_BOOT_PROBE,
                                 NULL, 0u, 1000u, 1000u) == 0);
    assert(xring_pl320_read_frame_words(&io, 0u, wire) == 0);
    static const uint8_t kExpProbe[8] = { 0x01u, 0x10u, 0x17u, 0x00u, 0x05u, 0x00u, 0x00u, 0x00u };
    assert(memcmp(wire, kExpProbe, sizeof(kExpProbe)) == 0);

    /* Step 1a: getSensorInfo(1) (VC 0x40, seq=1, resp=0, 24 B) */
    uint8_t adt[40];
    size_t adt_len = 0u;
    uint8_t seq40 = 1u;
    assert(xring_xrs_encode_get_info_adt(adt, sizeof(adt), 1u, &adt_len) == 0 && adt_len == 16u);
    assert(xring_ipc_tx_send_msg(&io, &vc40, &seq40, XRING_SH_TAG_SENSOR_FRAMEWORK, 0u,
                                 adt, adt_len, 1000u, 1000u) == 0);
    assert(xring_pl320_read_frame_words(&io, 0u, wire) == 0);
    static const uint8_t kExpInfo1[24] = {
        0x01u, 0x10u, 0x05u, 0x00u, 0x00u, 0x00u, 0x10u, 0x00u,
        0xA3u, 0x01u, 0x0Cu, 0x00u,
        0x51u, 0x00u, 0x00u, 0x00u, 0x02u, 0x00u, 0x04u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u
    };
    assert(memcmp(wire, kExpInfo1, sizeof(kExpInfo1)) == 0);

    /* Step 1b: getSensorInfo(27) (VC 0x40, seq=2, resp=0, 24 B) */
    assert(xring_xrs_encode_get_info_adt(adt, sizeof(adt), 27u, &adt_len) == 0 && adt_len == 16u);
    assert(xring_ipc_tx_send_msg(&io, &vc40, &seq40, XRING_SH_TAG_SENSOR_FRAMEWORK, 0u,
                                 adt, adt_len, 1000u, 1000u) == 0);
    assert(xring_pl320_read_frame_words(&io, 0u, wire) == 0);
    static const uint8_t kExpInfo27[24] = {
        0x02u, 0x10u, 0x05u, 0x00u, 0x00u, 0x00u, 0x10u, 0x00u,
        0xA3u, 0x01u, 0x0Cu, 0x00u,
        0x51u, 0x00u, 0x00u, 0x00u, 0x02u, 0x00u, 0x04u, 0x00u, 0x1Bu, 0x00u, 0x00u, 0x00u
    };
    assert(memcmp(wire, kExpInfo27, sizeof(kExpInfo27)) == 0);

    /* Step 2a: ENABLE bmi3xy_acc id=89 @ 50Hz (VC 0x40, seq=3, resp=0, wkup=0, 40 B) */
    assert(xring_xrs_encode_request_adt(adt, sizeof(adt), 89u, XRING_XRS_ACT_ENABLE, 0u,
                                        XRING_XRS_PERIOD_50HZ_NS, 0LL, &adt_len) == 0 && adt_len == 32u);
    assert(xring_ipc_tx_send_msg(&io, &vc40, &seq40, XRING_SH_TAG_SENSOR_FRAMEWORK, 0u,
                                 adt, adt_len, 1000u, 1000u) == 0);
    assert(xring_pl320_read_frame_words(&io, 0u, wire) == 0);
    static const uint8_t kExpEn89_50Hz[40] = {
        0x03u, 0x10u, 0x05u, 0x00u, 0x00u, 0x00u, 0x20u, 0x00u,
        0xA3u, 0x01u, 0x1Cu, 0x00u,
        0x59u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x14u, 0x00u,
        0x01u, 0x00u, 0x10u, 0x00u, 0x00u, 0x2Du, 0x31u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u,
        0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    assert(memcmp(wire, kExpEn89_50Hz, sizeof(kExpEn89_50Hz)) == 0);

    /* Step 2b: ENABLE bmi3xy_acc id=89 @ 5Hz (VC 0x40, seq=4, resp=0, wkup=0, 40 B) */
    assert(xring_xrs_encode_request_adt(adt, sizeof(adt), 89u, XRING_XRS_ACT_ENABLE, 0u,
                                        XRING_XRS_PERIOD_5HZ_NS, 0LL, &adt_len) == 0 && adt_len == 32u);
    assert(xring_ipc_tx_send_msg(&io, &vc40, &seq40, XRING_SH_TAG_SENSOR_FRAMEWORK, 0u,
                                 adt, adt_len, 1000u, 1000u) == 0);
    assert(xring_pl320_read_frame_words(&io, 0u, wire) == 0);
    static const uint8_t kExpEn89_5Hz[40] = {
        0x04u, 0x10u, 0x05u, 0x00u, 0x00u, 0x00u, 0x20u, 0x00u,
        0xA3u, 0x01u, 0x1Cu, 0x00u,
        0x59u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x14u, 0x00u,
        0x01u, 0x00u, 0x10u, 0x00u, 0x00u, 0xC2u, 0xEBu, 0x0Bu, 0x00u, 0x00u, 0x00u, 0x00u,
        0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    assert(memcmp(wire, kExpEn89_5Hz, sizeof(kExpEn89_5Hz)) == 0);

    /* Step 3 (Fix #4): ENABLE device_orient id=101 @ 15Hz WITH wakeup=1 (VC 0x40, seq=5, resp=0, 40 B) */
    assert(xring_xrs_encode_request_adt(adt, sizeof(adt), 101u, XRING_XRS_ACT_ENABLE, 1u,
                                        XRING_XRS_PERIOD_15HZ_NS, 0LL, &adt_len) == 0 && adt_len == 32u);
    assert(xring_ipc_tx_send_msg(&io, &vc40, &seq40, XRING_SH_TAG_SENSOR_FRAMEWORK, 0u,
                                 adt, adt_len, 1000u, 1000u) == 0);
    assert(xring_pl320_read_frame_words(&io, 0u, wire) == 0);
    static const uint8_t kExpEn101[40] = {
        0x05u, 0x10u, 0x05u, 0x00u, 0x00u, 0x00u, 0x20u, 0x00u,
        0xA3u, 0x01u, 0x1Cu, 0x00u,
        0x65u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x14u, 0x00u,
        0x01u, 0x01u, 0x10u, 0x00u, 0xF8u, 0x41u, 0xF9u, 0x03u, 0x00u, 0x00u, 0x00u, 0x00u,
        0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    assert(memcmp(wire, kExpEn101, sizeof(kExpEn101)) == 0);

    /* Step 5: DISABLE bmi3xy_acc id=89 (VC 0x40, seq=6, resp=0, 40 B) */
    assert(xring_xrs_encode_request_adt(adt, sizeof(adt), 89u, XRING_XRS_ACT_DISABLE, 0u,
                                        XRING_XRS_PERIOD_50HZ_NS, 0LL, &adt_len) == 0 && adt_len == 32u);
    assert(xring_ipc_tx_send_msg(&io, &vc40, &seq40, XRING_SH_TAG_SENSOR_FRAMEWORK, 0u,
                                 adt, adt_len, 1000u, 1000u) == 0);
    assert(xring_pl320_read_frame_words(&io, 0u, wire) == 0);
    static const uint8_t kExpDis89[40] = {
        0x06u, 0x10u, 0x05u, 0x00u, 0x00u, 0x00u, 0x20u, 0x00u,
        0xA3u, 0x01u, 0x1Cu, 0x00u,
        0x59u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x14u, 0x00u,
        0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
        0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    assert(memcmp(wire, kExpDis89, sizeof(kExpDis89)) == 0);

    /* 2. Step 4 RX: RSP OK + live 60B IPC_SHORT_PKT (8.42, 0.04, 4.85) + device_orient + 5-frag LONG info */
    hal_rx_check_t rxchk;
    memset(&rxchk, 0, sizeof(rxchk));

    static const uint8_t kRxRsp[16] = {
        0xA4u, 0x01u, 0x0Cu, 0x00u, 0x59u, 0x00u, 0x00u, 0x00u,
        0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    assert(xring_adt_parse_ipc_stream(kRxRsp, sizeof(kRxRsp), 0u, hal_rx_check_cb, &rxchk) == 1);
    assert(rxchk.rsp_seen == 1u);

    static const uint8_t kRxLive60[60] = {
        0x07u, 0x10u, 0x05u, 0x00u, 0x00u, 0x00u, 0x34u, 0x00u,
        0xA2u, 0x01u, 0x30u, 0x00u,
        0x01u, 0x00u, 0x28u, 0x00u, 0x59u, 0x00u, 0x00u, 0x00u,
        0x1Cu, 0x28u, 0x11u, 0x9Bu, 0x02u, 0x00u, 0x00u, 0x00u,
        0x52u, 0xB8u, 0x06u, 0x41u,
        0x0Au, 0xD7u, 0x23u, 0x3Du,
        0x33u, 0x33u, 0x9Bu, 0x40u,
        0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0
    };
    xring_ipc_rx_reasm_t reasm;
    xring_ipc_rx_reasm_init(&reasm);
    xring_ipc_rx_msg_t rmsg;
    assert(xring_ipc_rx_feed_frame(&reasm, kRxLive60, &rmsg) == 1);
    assert(xring_adt_parse_ipc_stream(rmsg.payload, rmsg.payload_len, rmsg.header.cmd, hal_rx_check_cb, &rxchk) == 1);
    assert(rxchk.accel_seen == 1u);
    assert(rxchk.last_ax == 859 && rxchk.last_ay == 4 && rxchk.last_az == 495);

    /* Feed live desk-stand sample through Android->Apple (imu-orient=0) -> LandscapeLeft (0x67) */
    int32_t ax = 0, ay = 0, az = 0;
    xring_shub_android_to_apple_accel_mg(rxchk.last_ax, rxchk.last_ay, rxchk.last_az, 0u, &ax, &ay, &az);
    xring_orientation_fsm_t fsm;
    xring_orientation_fsm_init(&fsm, 2u);
    (void)xring_orientation_fsm_update(&fsm, ax, ay, az);
    assert(xring_orientation_fsm_update(&fsm, ax, ay, az) == XRING_ORIENT_LANDSCAPE_LEFT);

    static const uint8_t kRxDevOrient[28] = {
        0xA2u, 0x01u, 0x18u, 0x00u,
        0x01u, 0x00u, 0x10u, 0x00u, 0x65u, 0x00u, 0x00u, 0x00u,
        0x1Cu, 0x28u, 0x11u, 0x9Bu, 0x02u, 0x00u, 0x00u, 0x00u,
        0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    assert(xring_adt_parse_ipc_stream(kRxDevOrient, sizeof(kRxDevOrient), 0u, hal_rx_check_cb, &rxchk) == 1);
    assert(rxchk.orient_seen == 1u && rxchk.last_dev_orient == 1);
    assert(xring_xrs_device_orient_to_cm(rxchk.last_dev_orient, 0u) == XRING_ORIENT_LANDSCAPE_LEFT);

    /* 5-fragment IPC_LONG_PKT carrying 212 B XR_EVT_SENSOR_INFO_RSP (200 B bmi3xy_acc id=89) */
    uint8_t info_adt[212];
    memset(info_adt, 0, sizeof(info_adt));
    info_adt[0] = 0xA2u; info_adt[1] = 0x01u;
    xring_shub_wr_u16_le(info_adt + 2u, 208u);
    info_adt[4] = XRING_XRS_EVT_SENSOR_INFO_RSP;
    xring_shub_wr_u16_le(info_adt + 6u, 200u);
    xring_shub_wr_u32_le(info_adt + 8u, XRING_XRS_ID_INFO_QUERY);
    xring_shub_wr_u32_le(info_adt + 12u + 0x00u, 89u);
    memcpy(info_adt + 12u + 0x04u, "bmi3xy_acc", 11u);
    xring_shub_wr_u32_le(info_adt + 12u + 0x8Cu, XRING_ANDROID_SENSOR_TYPE_ACCEL);
    xring_ipc_rx_reasm_init(&reasm);
    for (uint8_t sub = 0u; sub < 5u; ++sub) {
        uint8_t lf[XRING_IPC_MAX_PKT_BYTES];
        memset(lf, 0, sizeof(lf));
        lf[0] = 0x22u;
        lf[1] = xring_ipc_make_control(sub, sub == 4u, false, XRING_IPC_PKT_TYPE_LONG);
        xring_shub_wr_u16_le(lf + 2u, XRING_SH_TAG_SENSOR_FRAMEWORK);
        xring_shub_wr_u16_le(lf + 6u, (uint16_t)sizeof(info_adt));
        size_t off = (size_t)sub * XRING_IPC_MAX_PAYLOAD_BYTES;
        size_t clen = sizeof(info_adt) - off;
        if (clen > XRING_IPC_MAX_PAYLOAD_BYTES) clen = XRING_IPC_MAX_PAYLOAD_BYTES;
        memcpy(lf + XRING_IPC_PKT_HDR_BYTES, info_adt + off, clen);
        int frc = xring_ipc_rx_feed_frame(&reasm, lf, &rmsg);
        assert(frc == (sub == 4u ? 1 : 0));
    }
    assert(xring_adt_parse_ipc_stream(rmsg.payload, rmsg.payload_len, rmsg.header.cmd, hal_rx_check_cb, &rxchk) == 1);
    assert(rxchk.info_seen == 1u && rxchk.discovered_acc_id == 89u);

    /* 3. Allowlisted NS PMIC Sensor Rail SPMI Ch1 Enabler (LLDO3/MLDO4/HLDO6 + hard MLDO5 reject) */
    mock_spmi_ch1_t spmi;
    memset(&spmi, 0, sizeof(spmi));
    spmi.pmic_regs[XRING_PMIC_LLDO3_VSET_REG] = 0x80u; /* upper bit 7 must be preserved! */
    spmi.pmic_regs[XRING_PMIC_MLDO4_VSET_REG] = 0xE0u; /* upper bits 7..5 must be preserved! */
    spmi.pmic_regs[XRING_PMIC_HLDO6_VSET_REG] = 0xC0u;
    xring_pl320_io_t sio = { mock_spmi_rd32, mock_spmi_wr32, NULL, &spmi };
    uint8_t after = 0u;
    assert(xring_shub_spmi_ch1_enable_sensor_rail(&sio, XRING_PMIC_LLDO3_PWR_REG,
                                                  XRING_PMIC_LLDO3_VSET_REG, XRING_PMIC_LLDO3_VSET_MASK,
                                                  XRING_PMIC_LLDO3_VSET_1V2, &after) == 0);
    assert(after == 0x81u && spmi.pmic_regs[XRING_PMIC_LLDO3_VSET_REG] == (0x80u | XRING_PMIC_LLDO3_VSET_1V2));
    assert(xring_shub_spmi_ch1_enable_sensor_rail(&sio, XRING_PMIC_MLDO4_PWR_REG,
                                                  XRING_PMIC_MLDO4_VSET_REG, XRING_PMIC_MLDO4_VSET_MASK,
                                                  XRING_PMIC_MLDO4_VSET_1V8, &after) == 0);
    assert(after == 0x81u && spmi.pmic_regs[XRING_PMIC_MLDO4_VSET_REG] == (0xE0u | XRING_PMIC_MLDO4_VSET_1V8));
    assert(xring_shub_spmi_ch1_enable_sensor_rail(&sio, XRING_PMIC_HLDO6_PWR_REG,
                                                  XRING_PMIC_HLDO6_VSET_REG, XRING_PMIC_HLDO6_VSET_MASK,
                                                  XRING_PMIC_HLDO6_VSET_3V3, &after) == 0);
    assert(after == 0x81u && spmi.pmic_regs[XRING_PMIC_HLDO6_VSET_REG] == (0xC0u | XRING_PMIC_HLDO6_VSET_3V3));
    /* Hard fence MUST reject secure MLDO5 (0x246B) and non-allowlisted registers */
    assert(xring_shub_spmi_ch1_write8_fenced(&sio, XRING_PMIC_MLDO5_FORBIDDEN_REG, 0x01u) < 0);
    assert(xring_shub_spmi_ch1_write8_fenced(&sio, 0x0A1Cu, 0x01u) < 0);
}

/* Mock delayed-chunk PL320 RX mailbox to verify v2.1 micro-poll 5-fragment IPC_LONG_PKT drain */
typedef struct {
    uint32_t regs[1024];
    uint8_t  rx_mbox;
    uint8_t  frames[5][XRING_IPC_MAX_PKT_BYTES];
    uint8_t  total_frames;
    uint8_t  next_frame;
    uint32_t idle_polls_before_next;
    uint32_t cur_idle_polls;
    uint32_t delay_calls;
} delayed_long_rx_mock_t;

static void delayed_rx_load_frame(delayed_long_rx_mock_t *m, uint8_t idx)
{
    for (uint8_t w = 0u; w < XRING_PL320_TOTAL_WORDS; ++w) {
        uint32_t off = xring_pl320_word_reg_offset(m->rx_mbox, w);
        assert((off & 3u) == 0u && (off >> 2u) < 1024u);
        m->regs[off >> 2u] = xring_shub_rd_u32_le(m->frames[idx] + ((size_t)w * 4u));
    }
    uint32_t mode_off = xring_pl320_mbox_reg_offset(m->rx_mbox, XRING_PL320_REG_MODE);
    uint32_t send_off = xring_pl320_mbox_reg_offset(m->rx_mbox, XRING_PL320_REG_SEND);
    assert((mode_off & 3u) == 0u && (mode_off >> 2u) < 1024u);
    assert((send_off & 3u) == 0u && (send_off >> 2u) < 1024u);
    m->regs[mode_off >> 2u] = XRING_PL320_MODE_MANUAL_ACK;
    m->regs[send_off >> 2u] = XRING_PL320_SEND_MSG2DST;
}

static uint32_t delayed_rx_rd32(void *ctx, uint32_t off)
{
    delayed_long_rx_mock_t *m = (delayed_long_rx_mock_t *)ctx;
    assert((off & 3u) == 0u && (off >> 2u) < 1024u);
    uint32_t send_off = xring_pl320_mbox_reg_offset(m->rx_mbox, XRING_PL320_REG_SEND);
    if (off == send_off && m->regs[off >> 2u] != XRING_PL320_SEND_MSG2DST &&
        m->next_frame < m->total_frames) {
        if (m->cur_idle_polls >= m->idle_polls_before_next) {
            delayed_rx_load_frame(m, m->next_frame++);
            m->cur_idle_polls = 0u;
        } else {
            m->cur_idle_polls++;
        }
    }
    return m->regs[off >> 2u];
}

static void delayed_rx_wr32(void *ctx, uint32_t off, uint32_t val)
{
    delayed_long_rx_mock_t *m = (delayed_long_rx_mock_t *)ctx;
    assert((off & 3u) == 0u && (off >> 2u) < 1024u);
    m->regs[off >> 2u] = val;
}

static void test_v21_serial_discovery_probe_bitmap_and_nuttx_log_tail(void)
{
    /* 1. Serial getSensorInfo + 5-fragment IPC_LONG_PKT with inter-chunk delay (Fix #2 micro-poll) */
    const uint32_t q_types[3] = {
        XRING_ANDROID_SENSOR_TYPE_ACCEL,
        XRING_ANDROID_SENSOR_TYPE_DEVICE_ORIENT,
        XRING_ANDROID_SENSOR_TYPE_GYRO,
    };
    const uint32_t q_ids[3]   = { 89u, 101u, 90u };
    const uint32_t q_flags[3] = { 0x00u, 0x01u, 0x00u };

    for (unsigned q = 0u; q < 3u; ++q) {
        uint8_t info_adt[212];
        memset(info_adt, 0, sizeof(info_adt));
        info_adt[0] = 0xA2u;
        info_adt[1] = 0x01u;
        xring_shub_wr_u16_le(info_adt + 2u, 208u);
        info_adt[4] = XRING_XRS_EVT_SENSOR_INFO_RSP;
        xring_shub_wr_u16_le(info_adt + 6u, 200u);
        xring_shub_wr_u32_le(info_adt + 8u, XRING_XRS_ID_INFO_QUERY);
        xring_shub_wr_u32_le(info_adt + 12u + 0x00u, q_ids[q]);
        xring_shub_wr_u32_le(info_adt + 12u + 0x8Cu, q_types[q]);
        xring_shub_wr_u32_le(info_adt + 12u + 0xC0u, q_flags[q]);

        static delayed_long_rx_mock_t dmock;
        memset(&dmock, 0, sizeof(dmock));
        xring_pl320_vc_cfg_t vc40 = xring_shub_vc_cfg_data();
        dmock.rx_mbox = vc40.rx_mbox;
        dmock.total_frames = 5u;
        dmock.idle_polls_before_next = 3u; /* 3 idle polls between chunks -> old drainShubRxMailboxes would break! */
        for (uint8_t sub = 0u; sub < 5u; ++sub) {
            dmock.frames[sub][0] = (uint8_t)(0x30u + q);
            dmock.frames[sub][1] = xring_ipc_make_control(sub, sub == 4u, false, XRING_IPC_PKT_TYPE_LONG);
            xring_shub_wr_u16_le(dmock.frames[sub] + 2u, XRING_SH_TAG_SENSOR_FRAMEWORK);
            xring_shub_wr_u16_le(dmock.frames[sub] + 6u, (uint16_t)sizeof(info_adt));
            size_t off = (size_t)sub * XRING_IPC_MAX_PAYLOAD_BYTES;
            size_t clen = sizeof(info_adt) - off;
            if (clen > XRING_IPC_MAX_PAYLOAD_BYTES) clen = XRING_IPC_MAX_PAYLOAD_BYTES;
            memcpy(dmock.frames[sub] + XRING_IPC_PKT_HDR_BYTES, info_adt + off, clen);
        }
        /* Pre-load chunk 0 as if SHUB already posted it */
        delayed_rx_load_frame(&dmock, 0u);
        dmock.next_frame = 1u;

        xring_pl320_io_t io = { delayed_rx_rd32, delayed_rx_wr32, NULL, &dmock };
        xring_ipc_rx_reasm_t reasm;
        xring_ipc_rx_reasm_init(&reasm);
        xring_ipc_rx_msg_t rmsg;
        bool completed = false;
        unsigned burst = 0u;
        unsigned long_wait = 0u;
        uint8_t frame[XRING_IPC_MAX_PKT_BYTES];
        while (burst < 32u) {
            if (xring_pl320_rx_poll(&io, &vc40, frame) == 1) {
                burst++;
                int frc = xring_ipc_rx_feed_frame(&reasm, frame, &rmsg);
                assert(frc >= 0);
                if (frc == 1) {
                    completed = true;
                    break;
                }
                continue;
            }
            if (reasm.in_long != 0u && long_wait < 400u) {
                long_wait++;
                continue;
            }
            break;
        }
        assert(completed);
        assert(long_wait == 12u); /* 4 remaining chunks * 3 idle polls each */
        assert(rmsg.payload_len == sizeof(info_adt));
        uint32_t out_id = 0u, out_flags = 0xFFu;
        assert(xring_xrs_find_sensor_info_in_list(rmsg.payload + 12u, 200u,
                                                  (int32_t)q_types[q], &out_id, &out_flags));
        assert(out_id == q_ids[q] && out_flags == q_flags[q]);
    }

    /* 2. Empty SENSOR_INFO_RSP (data_len == 0) decodes cleanly instead of failing */
    static const uint8_t kEmptyInfoEvt[8] = {
        XRING_XRS_EVT_SENSOR_INFO_RSP, 0x00u, 0x00u, 0x00u,
        0x51u, 0x00u, 0x00u, 0x00u
    };
    xring_xrs_event_view_t empty_evt;
    assert(xring_xrs_decode_event_hdr(kEmptyInfoEvt, sizeof(kEmptyInfoEvt), &empty_evt) == 0);
    assert(empty_evt.event_type == XRING_XRS_EVT_SENSOR_INFO_RSP);
    assert(empty_evt.data_len == 0u && empty_evt.data == NULL);

    /* 3. VC 0x42 / TAG 0x13 (XRING_SH_TAG_SENSOR_PROBE) 14-byte hardware probe bitmap */
    uint8_t probe_frame[XRING_IPC_MAX_PKT_BYTES];
    memset(probe_frame, 0, sizeof(probe_frame));
    xring_ipc_pkt_hdr_t phdr = {
        .seqid    = 1u,
        .control  = xring_ipc_make_control(0u, true, false, XRING_IPC_PKT_TYPE_SHORT),
        .tag      = XRING_SH_TAG_SENSOR_PROBE,
        .cmd      = 0u,
        .rsvd     = 0u,
        .data_len = 14u,
    };
    const uint8_t probe_bitmap[14] = { 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0 };
    size_t plen = 0u;
    assert(xring_ipc_encode_pkt(probe_frame, sizeof(probe_frame), &phdr,
                                probe_bitmap, sizeof(probe_bitmap), &plen) == 0);
    xring_ipc_rx_reasm_t reasm42;
    xring_ipc_rx_reasm_init(&reasm42);
    xring_ipc_rx_msg_t pmsg;
    assert(xring_ipc_rx_feed_frame(&reasm42, probe_frame, &pmsg) == 1);
    assert(pmsg.header.tag == XRING_SH_TAG_SENSOR_PROBE && pmsg.payload_len == 14u);
    assert(memcmp(pmsg.payload, probe_bitmap, sizeof(probe_bitmap)) == 0);

    /* 4. CMD_SH_DFX_LOGFLUSH (VC 0x42 TAG 0x02 CMD 0x03, resp=0 -> 0x10) wire vector */
    xring_shub_selftest_mock_t hw;
    memset(&hw, 0, sizeof(hw));
    xring_pl320_io_t lio = { xring_shub_st_rd32, xring_shub_st_wr32, xring_shub_st_delay, &hw };
    xring_pl320_vc_cfg_t vc42 = xring_shub_vc_cfg_default();
    hw.auto_ack_tx_mbox = 0u;
    uint8_t seq42 = 9u;
    uint8_t fw[XRING_IPC_MAX_PKT_BYTES];
    assert(xring_ipc_tx_send_msg(&lio, &vc42, &seq42, XRING_SH_TAG_DFX, XRING_SH_CMD_DFX_LOGFLUSH,
                                 NULL, 0u, 1000u, 1000u) == 0);
    assert(xring_pl320_read_frame_words(&lio, 0u, fw) == 0);
    static const uint8_t kExpFlush[8] = { 0x09u, 0x10u, 0x02u, 0x00u, 0x03u, 0x00u, 0x00u, 0x00u };
    assert(memcmp(fw, kExpFlush, sizeof(kExpFlush)) == 0);

    /* 5. NuttX 0x45000000 circular log-tail extractor & sanitizer (non-wrap, wrap, OOB, non-ASCII) */
    uint8_t ring[64];
    char out[128];
    memset(ring, 0, sizeof(ring));

    /* 5a. Empty zeroed ring -> 0 chars */
    assert(xring_shub_extract_log_tail(ring, sizeof(ring), 0u, 32u, out, sizeof(out)) == 0u);
    assert(out[0] == '\0');

    /* 5b. Out-of-bounds wr_ptr -> safely rejected (0, no ASan OOB) */
    assert(xring_shub_extract_log_tail(ring, sizeof(ring), 65u, 32u, out, sizeof(out)) == 0u);
    assert(xring_shub_extract_log_tail(ring, sizeof(ring), 0xFFFFFFFFu, 32u, out, sizeof(out)) == 0u);

    /* 5c. Non-wrapped boot log with leading NULs, CR/LF, tab, and non-ASCII bytes */
    const uint8_t boot_msg[] = { 0x00, 0x00, 'b', 'm', 'i', '\t', 'O', 'K', '\r', '\n', '\r', '\n', 0x01, 0xFF, '!' };
    memcpy(ring, boot_msg, sizeof(boot_msg));
    size_t n1 = xring_shub_extract_log_tail(ring, sizeof(ring), (uint32_t)sizeof(boot_msg), 32u, out, sizeof(out));
    assert(n1 == strlen("bmi OK|..!"));
    assert(strcmp(out, "bmi OK|..!") == 0);
    assert(strchr(out, '\r') == NULL && strchr(out, '\n') == NULL);

    /* 5d. Wrapped circular ring: end of ring holds "TAIL\n", start holds "HEAD\r\n" */
    memset(ring, 'z', sizeof(ring));
    memcpy(ring + sizeof(ring) - 5u, "TAIL\n", 5u);
    memcpy(ring, "HEAD\r\n", 6u);
    xring_shub_log_spans_t sp;
    assert(xring_shub_log_tail_spans(sizeof(ring), 6u, 11u, true, &sp));
    assert(sp.off1 == sizeof(ring) - 5u && sp.len1 == 5u && sp.off2 == 0u && sp.len2 == 6u);
    size_t n2 = xring_shub_extract_log_tail(ring, sizeof(ring), 6u, 11u, out, sizeof(out));
    assert(n2 == strlen("TAIL|HEAD|"));
    assert(strcmp(out, "TAIL|HEAD|") == 0);

    /* 5e. Exact wrap boundary (wr_ptr == 0, ring[last] != 0) + small out_cap truncation */
    size_t n3 = xring_shub_extract_log_tail(ring, sizeof(ring), 0u, 5u, out, 4u);
    assert(n3 == 3u && strcmp(out, "IL|") == 0);
    /* 5f. wr_ptr == ring_size (end of buffer before wrap) */
    size_t n4 = xring_shub_extract_log_tail(ring, sizeof(ring), (uint32_t)sizeof(ring), 5u, out, sizeof(out));
    assert(n4 == 5u && strcmp(out, "TAIL|") == 0);
}

/* =========================================================================
 * Test Group 17 (sensors@2.2): 10 Hz Idle Accel/Gyro Wakeup Fix Regression
 *   Proves:
 *     - Boot idle (enable=0, shub=0) keeps 200 ms matching poll until driver
 *       attaches, then transitions to 0 reports & 0 ms stopped timer (0 Hz).
 *     - enable=1 + sample publish activates 200 ms polling cleanly.
 *     - enable 1->0 (and shub 1->0) immediately clears active flag -> 0 emitted
 *       Accel/Gyro/Orient reports and 0 ms stopped timer (0 Hz idle wakeups).
 *     - Re-enabling 0->1 cleanly resumes reporting without needing a new boot.
 *     - Dual knobs (enable=1, shub=1): disabling only one stays active until both==0.
 *     - One-shot sensors.orient/imu while enable=0 & shub=0 delivers exactly 1
 *       report (including when issued pre-match!) and then stays 0 Hz idle.
 * ========================================================================= */
static void test_v22_motion_idle_wakeup_gate_and_resume(void)
{
    xring_motion_poll_state_t ps;
    xring_motion_poll_state_init(&ps);
    uint32_t last_sent_accel = 0xFFFFFFFFU;
    uint32_t last_sent_gyro  = 0xFFFFFFFFU;
    uint32_t accel_emitted   = 0U;
    uint32_t gyro_emitted    = 0U;

    /* 1. Boot default (enable=0, shub=0): pre-match keeps 200 ms matching poll, 0 reports */
    assert(!ps.has_sample && !ps.active && ps.published_seq == 0U);
    xring_motion_tick_decision_t d = xring_motion_eval_tick(false, ps.active, ps.has_sample, ps.published_seq, last_sent_accel);
    assert(!d.send_report && d.next_timeout_ms == XRING_HID_MOTION_MATCH_POLL_MS);

    /* 2. Driver matches while enable=0 & shub=0: 0 reports, timer stops (0 Hz) */
    d = xring_motion_eval_tick(true, ps.active, ps.has_sample, ps.published_seq, last_sent_accel);
    assert(!d.send_report && d.next_timeout_ms == XRING_HID_MOTION_STOP_POLL_MS);

    /* 3. Enable sensors.enable=1 BEFORE any sample: still 0 unsolicited fake reports */
    xring_motion_poll_on_knob_update(&ps, 1U, 0U);
    assert(!ps.active && !ps.has_sample);
    assert(!xring_motion_should_emit_on_notify(true, true, ps.active, ps.has_sample, ps.published_seq, last_sent_accel));

    /* 4. First sample published while sensors.enable=1 -> active, immediate emit + 200 ms ticks */
    xring_motion_poll_on_publish(&ps, 1U, 0U);
    assert(ps.has_sample && ps.active && ps.published_seq == 2U);
    if (xring_motion_should_emit_on_notify(true, false, ps.active, ps.has_sample, ps.published_seq, last_sent_accel)) {
        last_sent_accel = ps.published_seq;
        accel_emitted++;
    }
    if (xring_motion_should_emit_on_notify(true, false, ps.active, ps.has_sample, ps.published_seq, last_sent_gyro)) {
        last_sent_gyro = ps.published_seq;
        gyro_emitted++;
    }
    assert(accel_emitted == 1U && gyro_emitted == 1U);
    /* Simulate 3 active 200 ms ticks */
    for (unsigned t = 0U; t < 3U; ++t) {
        d = xring_motion_eval_tick(true, ps.active, ps.has_sample, ps.published_seq, last_sent_accel);
        assert(d.send_report && d.next_timeout_ms == XRING_HID_MOTION_ACTIVE_POLL_MS);
        accel_emitted++;
        d = xring_motion_eval_tick(true, ps.active, ps.has_sample, ps.published_seq, last_sent_gyro);
        assert(d.send_report && d.next_timeout_ms == XRING_HID_MOTION_ACTIVE_POLL_MS);
        gyro_emitted++;
    }
    assert(accel_emitted == 4U && gyro_emitted == 4U);

    /* 5. Toggle sensors.enable 1 -> 0 (with sensors.shub == 0): MUST drop immediately to 0 reports & 0 Hz! */
    xring_motion_poll_on_knob_update(&ps, 0U, 0U);
    assert(ps.has_sample && !ps.active);
    for (unsigned t = 0U; t < 10U; ++t) {
        d = xring_motion_eval_tick(true, ps.active, ps.has_sample, ps.published_seq, last_sent_accel);
        assert(!d.send_report && d.next_timeout_ms == XRING_HID_MOTION_STOP_POLL_MS);
        d = xring_motion_eval_tick(true, ps.active, ps.has_sample, ps.published_seq, last_sent_gyro);
        assert(!d.send_report && d.next_timeout_ms == XRING_HID_MOTION_STOP_POLL_MS);
    }
    /* Even a forced notify while inactive with unchanged seq must emit 0 reports */
    assert(!xring_motion_should_emit_on_notify(true, true, ps.active, ps.has_sample, ps.published_seq, last_sent_accel));
    assert(accel_emitted == 4U && gyro_emitted == 4U);

    /* 6. Re-enable sensors.enable 0 -> 1: MUST cleanly resume immediately! */
    xring_motion_poll_on_knob_update(&ps, 1U, 0U);
    assert(ps.active);
    assert(xring_motion_should_emit_on_notify(true, true, ps.active, ps.has_sample, ps.published_seq, last_sent_accel));
    accel_emitted++;
    d = xring_motion_eval_tick(true, ps.active, ps.has_sample, ps.published_seq, last_sent_accel);
    assert(d.send_report && d.next_timeout_ms == XRING_HID_MOTION_ACTIVE_POLL_MS);
    accel_emitted++;
    assert(accel_emitted == 6U);

    /* 7. Dual knobs (enable=1, shub=1): disabling only enable keeps active; disabling shub too -> 0 Hz idle */
    xring_motion_poll_on_knob_update(&ps, 1U, 1U);
    assert(ps.active);
    xring_motion_poll_on_knob_update(&ps, 0U, 1U);
    assert(ps.active);
    xring_motion_poll_on_knob_update(&ps, 0U, 0U);
    assert(!ps.active);
    d = xring_motion_eval_tick(true, ps.active, ps.has_sample, ps.published_seq, last_sent_accel);
    assert(!d.send_report && d.next_timeout_ms == XRING_HID_MOTION_STOP_POLL_MS);

    /* 8. One-shot sensors.orient while enable=0 & shub=0: emits EXACTLY 1 report, then 0 Hz idle */
    xring_motion_poll_on_publish(&ps, 0U, 0U);
    assert(!ps.active && ps.published_seq == 4U);
    assert(xring_motion_should_emit_on_notify(true, false, ps.active, ps.has_sample, ps.published_seq, last_sent_accel));
    last_sent_accel = ps.published_seq;
    accel_emitted++;
    /* Subsequent ticks / notifies emit 0 reports and stop timer */
    assert(!xring_motion_should_emit_on_notify(true, false, ps.active, ps.has_sample, ps.published_seq, last_sent_accel));
    d = xring_motion_eval_tick(true, ps.active, ps.has_sample, ps.published_seq, last_sent_accel);
    assert(!d.send_report && d.next_timeout_ms == XRING_HID_MOTION_STOP_POLL_MS);

    /* 9. One-shot issued BEFORE IOHIDEventDriver matched: flushes once on first matched tick, then stops */
    xring_motion_poll_state_t pre_ps;
    xring_motion_poll_state_init(&pre_ps);
    uint32_t pre_last_sent = 0xFFFFFFFFU;
    xring_motion_poll_on_publish(&pre_ps, 0U, 0U);
    assert(!pre_ps.active && pre_ps.has_sample && pre_ps.published_seq == 2U);
    /* Still unmatched: keep 200 ms matching poll, no report yet */
    d = xring_motion_eval_tick(false, pre_ps.active, pre_ps.has_sample, pre_ps.published_seq, pre_last_sent);
    assert(!d.send_report && d.next_timeout_ms == XRING_HID_MOTION_MATCH_POLL_MS);
    /* First tick after match: flushes the single pending sample and stops timer! */
    d = xring_motion_eval_tick(true, pre_ps.active, pre_ps.has_sample, pre_ps.published_seq, pre_last_sent);
    assert(d.send_report && d.next_timeout_ms == XRING_HID_MOTION_STOP_POLL_MS);
    pre_last_sent = pre_ps.published_seq;
    /* Any later tick: 0 reports, 0 ms */
    d = xring_motion_eval_tick(true, pre_ps.active, pre_ps.has_sample, pre_ps.published_seq, pre_last_sent);
    assert(!d.send_report && d.next_timeout_ms == XRING_HID_MOTION_STOP_POLL_MS);

    /* 10. NULL safety & boot selftest pass */
    xring_motion_poll_state_init(NULL);
    xring_motion_poll_on_publish(NULL, 1U, 1U);
    xring_motion_poll_on_knob_update(NULL, 0U, 0U);
    assert(xring_imu_hid_core_selftest() == 0);
}

/* =========================================================================
 * Test Group 18 (sensors@2.3): O81A/violin Native Landscape planar_rot=3U
 *   & Fresh-Boot sensors.shub 1 Knob Arbitration Fix
 *   Proves:
 *     - XRING_O81A_DEFAULT_PLANAR_ROT == 3U (proper SO(3) det=+1 rotation).
 *     - Live Android sensorservice.txt L171 (+859, +4, +495) mg + L557
 *       device_orient=1 (violin upright on landscape stand, Camera TOP) maps
 *       4/4 consistently across ACCEL, GYRO, and DEVICE_ORIENT to Apple
 *       UIDeviceOrientationPortrait (1, cm=0x65 -> 3200x2136 landscape UI).
 *     - Live wave2.9o-live flat desk (+59, +44, +989) mg maps to FaceUp (5, 0x69).
 *     - All 4 upright poses + 180 deg + 90 CCW + 90 CW agree 4/4 between
 *       xring_shub_android_to_apple_accel_mg -> FSM and
 *       xring_xrs_device_orient_to_cm(..., XRING_O81A_DEFAULT_PLANAR_ROT).
 *     - Fresh-boot `knob.set sensors.shub 1` does NOT clobber manual_override,
 *       explicit `sensors.orient` sets manual_override, `shub 1->0` emits 0
 *       unsolicited reports, and subsequent `sensors.orient 0` cleanly restores
 *       preset 0.
 * ========================================================================= */
static void test_v23_o81a_planar_rot_and_fresh_boot_shub_arb(void)
{
    assert(XRING_O81A_DEFAULT_PLANAR_ROT == 3U);

    /* 1. Verify SO(3) right-handedness (det = +1) for accel and gyro basis at rot=3:
     *    S_x = -Y_and, S_y = +X_and, S_z = +Z_and */
    int32_t ax = 0, ay = 0, az = 0;
    int32_t gx = 0, gy = 0, gz = 0;
    /* Live violin landscape stand (sensorservice.txt L171): (+859, +4, +495) mg -> app (+4, -859, -495) */
    xring_shub_android_to_apple_accel_mg(859, 4, 495, XRING_O81A_DEFAULT_PLANAR_ROT, &ax, &ay, &az);
    assert(ax == 4 && ay == -859 && az == -495);
    xring_orientation_fsm_t fsm;
    xring_orientation_fsm_init(&fsm, 2U);
    assert(xring_orientation_fsm_update(&fsm, ax, ay, az) == XRING_ORIENT_UNKNOWN);
    assert(xring_orientation_fsm_update(&fsm, ax, ay, az) == XRING_ORIENT_PORTRAIT);
    assert(xring_imu_cm_usage_from_orient((uint32_t)fsm.current) == XRING_HID_USAGE_AVM_ORIENT_PORTRAIT);
    assert(xring_xrs_device_orient_to_cm(1, XRING_O81A_DEFAULT_PLANAR_ROT) == XRING_ORIENT_PORTRAIT);

    /* Live wave2.9o-live flat FaceUp desk (+59, +44, +989) mg -> app (+44, -59, -989) -> FaceUp (0x69) */
    xring_shub_android_to_apple_accel_mg(59, 44, 989, XRING_O81A_DEFAULT_PLANAR_ROT, &ax, &ay, &az);
    assert(ax == 44 && ay == -59 && az == -989);
    xring_orientation_fsm_init(&fsm, 1U);
    assert(xring_orientation_fsm_update(&fsm, ax, ay, az) == XRING_ORIENT_FACE_UP);
    assert(xring_imu_cm_usage_from_orient((uint32_t)fsm.current) == XRING_HID_USAGE_AVM_ORIENT_FACE_UP);

    /* 2. Exhaustive 4-way upright agreement: ACCEL+FSM == DEVICE_ORIENT(0..3) at rot=3 */
    struct {
        int32_t and_x;
        int32_t and_y;
        int32_t and_z;
        int8_t  dev_orient;
        xring_sensor_orientation_t want_cm;
        uint32_t want_usage;
    } poses[4] = {
        {  1000,     0, 0, 1, XRING_ORIENT_PORTRAIT,             XRING_HID_USAGE_AVM_ORIENT_PORTRAIT    },
        { -1000,     0, 0, 3, XRING_ORIENT_PORTRAIT_UPSIDE_DOWN, XRING_HID_USAGE_AVM_ORIENT_PORTRAIT_UD },
        {     0, -1000, 0, 2, XRING_ORIENT_LANDSCAPE_LEFT,       XRING_HID_USAGE_AVM_ORIENT_LANDSCAPE_L },
        {     0,  1000, 0, 0, XRING_ORIENT_LANDSCAPE_RIGHT,      XRING_HID_USAGE_AVM_ORIENT_LANDSCAPE_R },
    };
    for (size_t i = 0U; i < 4U; ++i) {
        xring_shub_android_to_apple_accel_mg(poses[i].and_x, poses[i].and_y, poses[i].and_z,
                                             XRING_O81A_DEFAULT_PLANAR_ROT, &ax, &ay, &az);
        xring_orientation_fsm_init(&fsm, 1U);
        xring_sensor_orientation_t acc_cm = xring_orientation_fsm_update(&fsm, ax, ay, az);
        xring_sensor_orientation_t do_cm  = xring_xrs_device_orient_to_cm(poses[i].dev_orient,
                                                                          XRING_O81A_DEFAULT_PLANAR_ROT);
        assert(acc_cm == poses[i].want_cm);
        assert(do_cm  == poses[i].want_cm);
        assert(xring_imu_cm_usage_from_orient((uint32_t)acc_cm) == poses[i].want_usage);
    }

    /* Gyro matches same right-handed SO(3) basis: (+S_x = -and_y, +S_y = +and_x, +S_z = +and_z) */
    xring_shub_android_to_apple_gyro_ddps(100, 250, -50, XRING_O81A_DEFAULT_PLANAR_ROT, &gx, &gy, &gz);
    assert(gx == -250 && gy == 100 && gz == -50);

    /* 3. Fresh-boot knob.set sensors.shub 1 arbitration (Bug #3 fix) */
    xring_sensors_knob_arb_t arb;
    xring_sensors_knob_plan_t plan;
    xring_sensors_knob_arb_init(&arb, 0U);
    assert(arb.last_applied_orient == 0U && arb.last_applied_shub == 0U && !arb.manual_override);

    /* 3a. Fresh boot -> sensors.shub 1 (ori untouched == 0): MUST start SHUB, MUST NOT set manual_override! */
    xring_sensors_knob_arb_step(&arb, 1U, 0U, false, &plan);
    assert(plan.shub_changed && plan.start_shub_worker && plan.clear_lp_reset_tried);
    assert(!plan.apply_orient_preset);
    assert(!arb.manual_override);

    /* 3b. Fresh boot -> sensors.enable 1 while shub=1 (ori still 0): no-op on orient, keeps SHUB active */
    xring_sensors_knob_arb_step(&arb, 1U, 0U, false, &plan);
    assert(!plan.shub_changed && !plan.apply_orient_preset && !arb.manual_override);

    /* 3c. Explicit manual override: sensors.orient 1 while shub=1 -> applies preset 1 & locks override */
    xring_sensors_knob_arb_step(&arb, 1U, 1U, false, &plan);
    assert(!plan.shub_changed && plan.apply_orient_preset && plan.orient_preset == 1U);
    xring_sensors_knob_arb_note_manual_orient(&arb, 1U);
    assert(arb.manual_override && arb.last_applied_orient == 1U);

    /* 3d. Re-enable SHUB via 1->0->1: shub 1->0 stops cleanly (0 orient reports); shub 0->1 releases override! */
    xring_sensors_knob_arb_step(&arb, 0U, 1U, false, &plan);
    assert(plan.shub_changed && !plan.start_shub_worker && !plan.apply_orient_preset);
    assert(arb.last_applied_orient == 0xFFFFFFFFU);
    xring_sensors_knob_arb_step(&arb, 1U, 1U, false, &plan);
    assert(plan.shub_changed && plan.start_shub_worker && !plan.apply_orient_preset);
    assert(!arb.manual_override && arb.last_applied_orient == 1U);

    /* 3e. SHUB shutdown (1->0) followed by explicit `knob.set sensors.orient 0`: MUST restore preset 0! */
    xring_sensors_knob_arb_step(&arb, 0U, 1U, false, &plan);
    assert(plan.shub_changed && !plan.apply_orient_preset);
    xring_sensors_knob_arb_step(&arb, 0U, 0U, false, &plan);
    assert(!plan.shub_changed && plan.apply_orient_preset && plan.orient_preset == 0U);

    /* 3f. Stopping=true suppresses all actions; NULL-safety */
    xring_sensors_knob_arb_step(&arb, 1U, 2U, true, &plan);
    assert(!plan.shub_changed && !plan.start_shub_worker && !plan.apply_orient_preset);
    xring_sensors_knob_arb_init(NULL, 0U);
    xring_sensors_knob_arb_note_manual_orient(NULL, 0U);
    xring_sensors_knob_arb_step(NULL, 1U, 0U, false, &plan);
    assert(!plan.shub_changed && !plan.apply_orient_preset);
}

/* =========================================================================
 * Test Group 19 (sensors@2.4): Daily-Driver Boot-Default sensors.shub=1,
 *   Sleep-Safe Screen-Off Pause (bl.pwr==0 -> 0 Hz HID / 250 ms sleep /
 *   <=250 ms wake resume), and <=20 Hz Stationary HID Throttle
 * ========================================================================= */
static void test_v24_boot_default_screen_off_pause_and_hid_throttle(void)
{
    /* 1. Boot-default resolver: silicon=1, QEMU=0, shub-disable=1->0, explicit xring-sensors-shub respected */
    assert(xring_sensors_resolve_boot_shub(false, false, 0U, false, 0U) == 1U);
    assert(xring_sensors_resolve_boot_shub(true,  false, 0U, false, 0U) == 0U);
    assert(xring_sensors_resolve_boot_shub(true,  false, 0U, true,  2U) == 0U);
    assert(xring_sensors_resolve_boot_shub(false, true,  1U, false, 0U) == 0U);
    assert(xring_sensors_resolve_boot_shub(false, true,  1U, true,  2U) == 0U);
    assert(xring_sensors_resolve_boot_shub(false, true,  0U, false, 0U) == 1U);
    assert(xring_sensors_resolve_boot_shub(false, false, 0U, true,  0U) == 0U);
    assert(xring_sensors_resolve_boot_shub(false, false, 0U, true,  1U) == 1U);
    assert(xring_sensors_resolve_boot_shub(false, false, 0U, true,  2U) == 2U);
    assert(xring_sensors_resolve_boot_shub(false, false, 0U, true,  9U) == 2U);

    /* 2. Screen-off pause / idle / wake-resume state machine */
    uint32_t poll_ms = 0U;
    /* Not streaming -> no pause/resume action */
    assert(xring_shub_eval_screen_power(false, false, false, &poll_ms) == XRING_SHUB_PWR_ACT_NONE);
    assert(poll_ms == XRING_SHUB_POLL_ACTIVE_MS);
    /* Streaming + screen ON + not paused -> steady 20 ms poll */
    assert(xring_shub_eval_screen_power(true, false, true, &poll_ms) == XRING_SHUB_PWR_ACT_NONE);
    assert(poll_ms == XRING_SHUB_POLL_ACTIVE_MS);
    /* Streaming + screen ON->OFF -> PAUSE + 250 ms idle poll */
    assert(xring_shub_eval_screen_power(true, false, false, &poll_ms) == XRING_SHUB_PWR_ACT_PAUSE);
    assert(poll_ms == XRING_SHUB_POLL_SCREEN_OFF_MS);
    /* Streaming + screen still OFF + already paused -> NONE + 250 ms idle poll (0 MMIO) */
    assert(xring_shub_eval_screen_power(true, true, false, &poll_ms) == XRING_SHUB_PWR_ACT_NONE);
    assert(poll_ms == XRING_SHUB_POLL_SCREEN_OFF_MS);
    /* Streaming + screen OFF->ON while paused -> RESUME + 20 ms active poll */
    assert(xring_shub_eval_screen_power(true, true, true, &poll_ms) == XRING_SHUB_PWR_ACT_RESUME);
    assert(poll_ms == XRING_SHUB_POLL_ACTIVE_MS);
    /* NULL poll_ms safe */
    assert(xring_shub_eval_screen_power(true, false, false, NULL) == XRING_SHUB_PWR_ACT_PAUSE);

    /* 3. Stationary <= 20 Hz (50 ms) HID throttle + 0 ms immediate orient transition + screen-off suppress */
    /* Screen OFF -> ALWAYS suppressed even on orient change or first sample */
    assert(!xring_shub_should_publish_hid(false, true,  0ULL, 0ULL));
    assert(!xring_shub_should_publish_hid(false, false, 999999999ULL, 0ULL));
    /* First sample while screen ON -> immediate publish */
    assert(xring_shub_should_publish_hid(true, false, 1000000ULL, 0ULL));
    /* Orient change while screen ON -> immediate publish even 1 ns after previous */
    assert(xring_shub_should_publish_hid(true, true, 1000001ULL, 1000000ULL));
    /* Stationary < 50 ms -> throttled */
    assert(!xring_shub_should_publish_hid(true, false, 1000000ULL + 20000000ULL, 1000000ULL));
    assert(!xring_shub_should_publish_hid(true, false, 1000000ULL + 49999999ULL, 1000000ULL));
    /* Stationary >= 50 ms -> published (<= 20 Hz) */
    assert(xring_shub_should_publish_hid(true, false, 1000000ULL + 50000000ULL, 1000000ULL));
    /* Clock wrap / non-monotonic safeguard -> publish */
    assert(xring_shub_should_publish_hid(true, false, 500ULL, 1000000ULL));

    assert(xring_imu_hid_core_selftest() == 0);
}

int main(void)
{
    RUN_TEST(test_ns_mmio_and_pmic_fences);
    RUN_TEST(test_pl320_ipc_and_shub_shm_codec);
    RUN_TEST(test_bmi3xy_axis_remap_and_orientation_fsm);
    RUN_TEST(test_als_smoothing_and_backlight_curve);
    RUN_TEST(test_sensor_hid_descriptors_and_reports);
    RUN_TEST(test_nvt36536_focus_pen_thp_and_dock);
    RUN_TEST(test_diag_format_and_core_selftest);
    RUN_TEST(test_imu_rotation_hid_and_com4_cmd);
    RUN_TEST(test_0xff0c_discrete_orient_hid_and_edge_sim);
    RUN_TEST(test_post_match_usage_stripping_policy);
    RUN_TEST(test_stage2_pl320_tx_rx_and_long_shm_reasm);
    RUN_TEST(test_stage2_shub_boot_and_o81a_dts_staging);
    RUN_TEST(test_stage2_adt_framing_and_cmd_padding);
    RUN_TEST(test_stage2_f32_integer_math_and_android_to_apple_no_double_remap);
    RUN_TEST(test_stage2_protocol_md_hex_vectors_and_pmic_rails);
    RUN_TEST(test_v21_serial_discovery_probe_bitmap_and_nuttx_log_tail);
    RUN_TEST(test_v22_motion_idle_wakeup_gate_and_resume);
    RUN_TEST(test_v23_o81a_planar_rot_and_fresh_boot_shub_arb);
    RUN_TEST(test_v24_boot_default_screen_off_pause_and_hid_throttle);
    printf("PASS: test_xring_sensors (%d test groups, %u core selftests)\n",
           g_tests_run, (unsigned)XRING_SENSORS_SELFTEST_COUNT);
    return 0;
}
