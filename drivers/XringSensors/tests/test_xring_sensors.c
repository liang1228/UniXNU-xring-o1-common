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
    /* PL320 register offset checks for VC 0x40 / 0x42 */
    assert(xring_pl320_mbox_reg_offset(0u, XRING_PL320_REG_SEND) == 0x0020u);
    assert(xring_pl320_mbox_reg_offset(7u, XRING_PL320_REG_SOURCE) == 0x01C0u);
    assert(xring_pl320_mbox_reg_offset(9u, XRING_PL320_REG_DR0) == 0x0264u);
    assert(xring_pl320_dr_new_offset(0u, 0u) == 0x0800u);
    assert(xring_pl320_dr_new_offset(7u, 7u) == 0x09DCu);
    assert(xring_pl320_mbox_reg_offset(16u, 0u) == UINT32_MAX);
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

    /* Lay flat face-up (az = +1000) -> enters FACE_UP while preserving last_upright */
    xring_orientation_fsm_update(&fsm, 0, 0, 1000);
    xring_orientation_fsm_update(&fsm, 0, 0, 1000);
    assert(xring_orientation_fsm_update(&fsm, 0, 0, 1000) == XRING_ORIENT_FACE_UP);
    assert(fsm.last_upright == XRING_ORIENT_LANDSCAPE_LEFT);

    /* Remaining orientations: Portrait Upside Down (+Y), Landscape Right (+X), Face Down (-Z) */
    xring_orientation_fsm_update(&fsm, 0, 990, 0);
    xring_orientation_fsm_update(&fsm, 0, 990, 0);
    assert(xring_orientation_fsm_update(&fsm, 0, 990, 0) == XRING_ORIENT_PORTRAIT_UPSIDE_DOWN);

    xring_orientation_fsm_update(&fsm, 990, 0, 0);
    xring_orientation_fsm_update(&fsm, 990, 0, 0);
    assert(xring_orientation_fsm_update(&fsm, 990, 0, 0) == XRING_ORIENT_LANDSCAPE_RIGHT);

    xring_orientation_fsm_update(&fsm, 0, 0, -1000);
    xring_orientation_fsm_update(&fsm, 0, 0, -1000);
    assert(xring_orientation_fsm_update(&fsm, 0, 0, -1000) == XRING_ORIENT_FACE_DOWN);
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
    /* 1. Keyboard-first HID descriptors for Accel (0x20/0x73), Gyro (0x20/0x76), Orient (0x20/0x8A) */
    assert(sizeof(XRING_HID_DESC_MOTION_ACCEL) == 58u);
    assert(sizeof(XRING_HID_DESC_MOTION_GYRO) == 58u);
    assert(sizeof(XRING_HID_DESC_MOTION_ORIENT) == 58u);
    /* Every descriptor MUST start with Generic Desktop / Keyboard (0x01/0x06) Report ID 1 */
    const uint8_t *descs[3] = {
        XRING_HID_DESC_MOTION_ACCEL,
        XRING_HID_DESC_MOTION_GYRO,
        XRING_HID_DESC_MOTION_ORIENT,
    };
    const uint8_t usages[3] = { 0x73u, 0x76u, 0x8Au };
    for (int i = 0; i < 3; ++i) {
        assert(descs[i][0] == 0x05u && descs[i][1] == 0x01u);
        assert(descs[i][2] == 0x09u && descs[i][3] == 0x06u);
        assert(descs[i][6] == 0x85u && descs[i][7] == 0x01u);
        assert(descs[i][25] == 0x05u && descs[i][26] == 0x20u);
        assert(descs[i][27] == 0x09u && descs[i][28] == usages[i]);
        assert(descs[i][31] == 0x85u && descs[i][32] == 0x02u);
    }

    /* 2. 4-way orientation presets */
    xring_imu_motion_sample_t s;
    assert(xring_imu_sample_from_preset(0u, &s) == 0);
    assert(s.ax_mg == 0 && s.ay_mg == -1000 && s.az_mg == 0 && s.tilt_y_ddeg == -900);
    assert(xring_imu_sample_from_preset(1u, &s) == 0);
    assert(s.ax_mg == -1000 && s.ay_mg == 0 && s.tilt_x_ddeg == -900);
    assert(xring_imu_sample_from_preset(2u, &s) == 0);
    assert(s.ax_mg == 0 && s.ay_mg == 1000 && s.tilt_y_ddeg == 900);
    assert(xring_imu_sample_from_preset(3u, &s) == 0);
    assert(s.ax_mg == 1000 && s.ay_mg == 0 && s.tilt_x_ddeg == 900);
    assert(xring_imu_sample_from_preset(4u, &s) < 0);
    assert(xring_imu_sample_from_preset(0u, NULL) < 0);

    /* 3. Arbitrary accel -> tilt + preset + clamping */
    assert(xring_imu_sample_from_accel_mg(950, 50, -100, &s) == 0);
    assert(s.preset == XRING_ORIENT_PRESET_LANDSCAPE_RIGHT);
    assert(s.tilt_x_ddeg == 855 && s.tilt_y_ddeg == 45 && s.tilt_z_ddeg == -90);
    assert(xring_imu_sample_from_accel_mg(50000, -50000, 0, &s) == 0);
    assert(s.ax_mg == XRING_IMU_MAX_ABS_MG && s.ay_mg == -XRING_IMU_MAX_ABS_MG);
    assert(s.tilt_x_ddeg == XRING_IMU_MAX_ABS_TILT_DDEG && s.tilt_y_ddeg == -XRING_IMU_MAX_ABS_TILT_DDEG);

    /* 4. HID report encoders (7 bytes: [rid=2, i16_x, i16_y, i16_z]) */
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
    printf("PASS: test_xring_sensors (%d test groups, %u core selftests)\n",
           g_tests_run, (unsigned)XRING_SENSORS_SELFTEST_COUNT);
    return 0;
}
