/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan TDD for XringSpmiCore.h + XringPmicKeyCore.h */

#include "XringSpmiCore.h"
#include "XringPmicKeyCore.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t last_cmd_off;
    uint32_t last_cmd_val;
    uint32_t status_seq[8];
    size_t status_idx;
    size_t status_len;
    uint32_t rdata[4];
    uint32_t delays;
} mock_spmi_t;

static uint32_t mock_rd32(void *ctx, uint32_t off)
{
    mock_spmi_t *m = (mock_spmi_t *)ctx;
    if (off == XRING_SPMI_CH1_CMD) {
        assert(m->status_len > 0u);
        uint32_t v = m->status_seq[m->status_idx < m->status_len ? m->status_idx : (m->status_len - 1u)];
        if (m->status_idx < m->status_len) {
            m->status_idx++;
        }
        return v;
    }
    if (off >= XRING_SPMI_CH1_DATA0 && off < XRING_SPMI_CH1_DATA0 + 16u) {
        return m->rdata[(off - XRING_SPMI_CH1_DATA0) >> 2];
    }
    assert(0 && "Unexpected SPMI MMIO read offset (Ch0 or out-of-range!)");
    return 0u;
}

static void mock_wr32(void *ctx, uint32_t off, uint32_t val)
{
    mock_spmi_t *m = (mock_spmi_t *)ctx;
    /* Hard assertion: NEVER write Channel 0 (0x0190) or any non-Ch1 CMD offset! */
    assert(off == XRING_SPMI_CH1_CMD);
    m->last_cmd_off = off;
    m->last_cmd_val = val;
}

static void mock_delay(void *ctx, uint32_t us)
{
    mock_spmi_t *m = (mock_spmi_t *)ctx;
    assert(us == XRING_SPMI_POLL_STEP_US);
    m->delays++;
}

static void test_spmi_security_fences(void)
{
    uint32_t cmd = 0u;
    assert(XRING_SPMI_CH1_DATA0 == 0x01A0u);
    assert(XRING_SPMI_CH1_CMD == 0x01B0u);

    /* Secure PMIC addresses >= 0x2000 MUST be refused */
    assert(!xring_spmi_addr_is_ns_safe(0x2000u, 1u));
    assert(!xring_spmi_addr_is_ns_safe(0x1FFDu, 4u)); /* crosses 0x2000 boundary */
    assert(xring_spmi_addr_is_ns_safe(0x1FFCu, 4u));  /* ends exactly at 0x2000 */
    assert(xring_spmi_encode_ext_readl(0x0Fu, 0x2000u, 1u, &cmd) == XRING_SPMI_ERR_SECURITY_FENCE);
    assert(xring_spmi_encode_ext_readl(0x0Fu, 0x1FFEu, 4u, &cmd) == XRING_SPMI_ERR_SECURITY_FENCE);
    assert(xring_spmi_encode_ext_readl(0x10u, 0x0E04u, 1u, &cmd) == XRING_SPMI_ERR_ARG);
    assert(xring_spmi_encode_ext_readl(0x0Fu, 0x0E04u, 0u, &cmd) == XRING_SPMI_ERR_ARG);
    assert(xring_spmi_encode_ext_readl(0x0Fu, 0x0E04u, 17u, &cmd) == XRING_SPMI_ERR_ARG);

    /* Exact command encoding for 1-byte PCTRL_STATUS3 (0x0E04) & 4-byte RTC (0x0228) */
    assert(xring_spmi_encode_ext_readl(0x0Fu, 0x0E04u, 1u, &cmd) == XRING_SPMI_OK);
    assert(cmd == (0x80000000u | (0x0Fu << 24) | (0x0E04u << 8) | 0x38u));

    assert(xring_spmi_encode_ext_readl(0x0Fu, 0x0228u, 4u, &cmd) == XRING_SPMI_OK);
    assert(cmd == (0x80000000u | (0x0Fu << 24) | (0x0228u << 8) | 0x3Bu));
}

static void test_spmi_ch1_transactions(void)
{
    /* 1. Normal 1-byte read with 1 busy poll then DONE + cleared second read */
    mock_spmi_t m;
    memset(&m, 0, sizeof(m));
    m.status_seq[0] = 0x00000000u; /* busy */
    m.status_seq[1] = XRING_SPMI_TRANS_DONE;
    m.status_seq[2] = 0x00000000u; /* self-cleared */
    m.status_len = 3u;
    m.rdata[0] = 0x00000039u;

    uint8_t b = 0u;
    assert(xring_spmi_ch1_read_extl(mock_rd32, mock_wr32, mock_delay, &m,
                                    XRING_SPMI_USID_MPMIC, XRING_PMIC_REG_PCTRL_STATUS3,
                                    &b, 1u) == XRING_SPMI_OK);
    assert(b == 0x39u);
    assert(m.delays == 1u);

    /* 2. 4-byte RTC read */
    memset(&m, 0, sizeof(m));
    m.status_seq[0] = XRING_SPMI_TRANS_DONE;
    m.status_seq[1] = 0x00000000u;
    m.status_len = 2u;
    m.rdata[0] = 0x6B07B5F7u; /* 1795667447 */

    uint8_t raw4[4] = { 0 };
    assert(xring_spmi_ch1_read_extl(mock_rd32, mock_wr32, mock_delay, &m,
                                    XRING_SPMI_USID_MPMIC, XRING_PMIC_REG_RTC_TIME_0,
                                    raw4, 4u) == XRING_SPMI_OK);
    uint32_t epoch = 0u;
    assert(xring_pmic_decode_rtc_epoch(raw4, &epoch));
    assert(epoch == 0x6B07B5F7u);

    /* 3. FAIL bit returns ERR_IO */
    memset(&m, 0, sizeof(m));
    m.status_seq[0] = XRING_SPMI_TRANS_FAIL;
    m.status_seq[1] = 0u;
    m.status_len = 2u;
    assert(xring_spmi_ch1_read_extl(mock_rd32, mock_wr32, mock_delay, &m,
                                    XRING_SPMI_USID_MPMIC, XRING_PMIC_REG_PCTRL_STATUS3,
                                    &b, 1u) == XRING_SPMI_ERR_IO);

    /* 4. Timeout returns ERR_TIMEOUT */
    memset(&m, 0, sizeof(m));
    m.status_seq[0] = 0u;
    m.status_len = 1u;
    assert(xring_spmi_ch1_read_extl(mock_rd32, mock_wr32, mock_delay, &m,
                                    XRING_SPMI_USID_MPMIC, XRING_PMIC_REG_PCTRL_STATUS3,
                                    &b, 1u) == XRING_SPMI_ERR_TIMEOUT);
    assert(m.delays == XRING_SPMI_POLL_MAX_ITERS);
}

static void test_pmic_keys_and_debounce(void)
{
    uint8_t mask = 0xFFu;
    bool chg = true;

    /* Live idle 0x39 = RSTIN(0)=1, VOL-(3)=1, VOL+(4)=1, PWR(5)=1, CHG_DET(6)=0 */
    assert(xring_pmic_decode_status3(0x39u, &mask, &chg));
    assert(mask == 0u && !chg);

    /* Bus glitches 0x00 and 0xFF rejected */
    assert(!xring_pmic_decode_status3(0x00u, &mask, &chg));
    assert(!xring_pmic_decode_status3(0xFFu, &mask, &chg));

    /* Power pressed (bit 5 cleared) + CHG_DET set (bit 6 set) -> 0x59 */
    assert(xring_pmic_decode_status3(0x59u, &mask, &chg));
    assert(mask == XRING_HID_BTN_POWER && chg);

    /* Vol+ pressed (bit 4 cleared) -> 0x29 */
    assert(xring_pmic_decode_status3(0x29u, &mask, &chg));
    assert(mask == XRING_HID_BTN_VOL_UP && !chg);

    /* Vol- pressed (bit 3 cleared) -> 0x31 */
    assert(xring_pmic_decode_status3(0x31u, &mask, &chg));
    assert(mask == XRING_HID_BTN_VOL_DN && !chg);

    /* Screenshot combo Power + Vol- -> bits 5 & 3 cleared -> 0x11 */
    assert(xring_pmic_decode_status3(0x11u, &mask, &chg));
    assert(mask == (XRING_HID_BTN_POWER | XRING_HID_BTN_VOL_DN));

    /* 2-sample debouncer filters single-sample glitches */
    xring_pmic_debouncer_t db;
    xring_pmic_debouncer_init(&db);
    uint8_t stable = 0xFFu;
    assert(!xring_pmic_debouncer_feed(&db, 0u, &stable) && stable == 0u);
    /* Single glitch -> ignored */
    assert(!xring_pmic_debouncer_feed(&db, XRING_HID_BTN_VOL_UP, &stable) && stable == 0u);
    assert(!xring_pmic_debouncer_feed(&db, 0u, &stable) && stable == 0u);
    /* Two consecutive samples -> fires */
    assert(!xring_pmic_debouncer_feed(&db, XRING_HID_BTN_VOL_UP, &stable) && stable == 0u);
    assert(xring_pmic_debouncer_feed(&db, XRING_HID_BTN_VOL_UP, &stable) && stable == XRING_HID_BTN_VOL_UP);
    /* Release takes 2 samples */
    assert(!xring_pmic_debouncer_feed(&db, 0u, &stable) && stable == XRING_HID_BTN_VOL_UP);
    assert(xring_pmic_debouncer_feed(&db, 0u, &stable) && stable == 0u);
}

static void test_pmic_rtc_bounds(void)
{
    uint32_t epoch = 0u;
    uint8_t zero[4] = { 0, 0, 0, 0 };
    uint8_t ffff[4] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu };
    uint8_t old_ts[4] = { 0x00u, 0x00u, 0x10u, 0x50u }; /* ~2012 */
    uint8_t ok_ts[4]  = { 0xE7u, 0x67u, 0x08u, 0x6Bu }; /* 1795712999 (2026-11-26) */
    assert(!xring_pmic_decode_rtc_epoch(zero, &epoch));
    assert(!xring_pmic_decode_rtc_epoch(ffff, &epoch));
    assert(!xring_pmic_decode_rtc_epoch(old_ts, &epoch));
    assert(xring_pmic_decode_rtc_epoch(ok_ts, &epoch) && epoch == 0x6B0867E7u);
}

int main(void)
{
    test_spmi_security_fences();
    test_spmi_ch1_transactions();
    test_pmic_keys_and_debounce();
    test_pmic_rtc_bounds();
    printf("PASS: test_xring_pmic_core (4/4 suites)\n");
    return 0;
}
