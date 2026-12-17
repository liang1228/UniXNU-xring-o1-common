/*
 * test_xring_bt_core.c (bt@2.7a) — Host C11 TDD + Freestanding Zero-Symbol Gate
 * + Silicon-Exact Register-Level DW_apb_gpio (bank3+bank4) / PERI_CRG_CLKDIV3 /
 *   DW_apb_uart 4.04a (timed MCR.LOOP clock calibration + pre-BT_RST MCR.RTS=1 +
 *   PAD_GPIO_084 PowerOffBLE pulse) + Guarded MT6639 CB_INFRA_RGU_BT_SUBSYS_RST
 *   (0x70028610) Recovery Ladder (Attempt 1 RO / Attempt 2a RGU / Attempt 2b PAD)
 *   Simulation against Real 740,468 B O81A FW
 * + Full Clock-Mismatch Auto-Calibration E2E Test (38.4M/7 = 5.485 MHz)
 * + Full Slice 2A Bidirectional Skywalk <-> Mock-MT6639 H4 HCI Bridge Simulation!
 */

#include "XringConnv3ArbiterCore.h"
#include "XringBtUartCore.h"
#include "XringBtHciBridgeCore.h"

/* Freestanding compilation probe (verified with `nm -u == ""`) */
int xr_bt_v27a_freestanding_probe(uint32_t *passed_out,
                                 XrMt6639PatchImage *img_buf,
                                 XrBtH4Parser *hp_buf,
                                 XrBtHciBridge *br_buf,
                                 XrBtH4Frame *fr_buf)
{
    uint32_t p1 = 0u, p2 = 0u;
    int r1 = xr_bt_v2_run_selftest_with_scratch(&p1, img_buf, hp_buf, fr_buf);
    int r2 = xr_bt_v21_run_bridge_selftest(&p2, br_buf, fr_buf);
    if (passed_out) *passed_out = p1 + p2;
    return (r1 == XR_BT_OK && r2 == XR_BT_OK && (p1 + p2) == XR_BT_V21_SELFTEST_TOTAL) ? 0 : -1;
}

#if !defined(__STDC_HOSTED__) || (__STDC_HOSTED__ == 1)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum MockMtkState {
    M_WAIT_CMD = 0,
    M_RECV_RAW_DMA = 1
} MockMtkState;

/*
 * Silicon-exact O81A board mock (v2.3):
 *   - Models DW_apb_gpio bank3 (PAD_GPIO_084 bit 3) + bank4 (WF_RST/BT_RST/EP_PMIC_EN).
 *   - Models PERI_CRG CLKDIV3, PERISTAT0, CLKGT1, RST2.
 *   - Models DW_apb_uart 4.04a (UCV=0x3430342a), dynamic DLF mask, and physical sclk!
 *   - STRICTLY ENFORCES:
 *       1. MCR.RTS==1 (UART3_RTS_N=LOW) ALREADY active when BT_RST rises!
 *       2. PAD_GPIO_084 (BT_FIND_MY_PHONE) pulsed HIGH->LOW before BT_RST rises!
 *       3. Clean driven-LOW BT_RST pulse before HIGH!
 *       4. RXD stayed GPIO+PD when BT_RST rose, then switched to UART3_4+PU after!
 *       5. Physical UART wire baud matches MT6639 expected baud (within 3%), so a
 *          mismatched clock (e.g. 5.485 MHz) ONLY succeeds if timed MCR.LOOP
 *          auto-calibration accurately measures sclk and reprograms DLL/DLH/DLF!
 */
typedef struct MockO81aBoard {
    /* Silicon-exact dw_gpio3 & dw_gpio4 MMIO registers */
    uint32_t g3_ddr, g3_dr, g3_ver;
    uint32_t g4_ddr, g4_dr, g4_ver;
    uint32_t w_wf, w_bt, w_pmic, w_fmd;
    bool     g3_other_bit_glitched;
    bool     g4_wifi_glitched;
    uint32_t sleep_ms_total;

    /* Silicon-exact PERI_CRG / PERI_IOM / PERIR_IOC */
    uint32_t clkgt1, rst2, clkdiv3, peristat0;
    uint32_t rst2_assert_pulses;
    uint32_t iom[128], ioc[128];
    bool     fmd_went_high;
    bool     fmd_pulsed_before_bt_rst;
    bool     mcr_rts_was_asserted_when_bt_rst_rose;
    bool     bt_rst_driven_low_before_rise;
    bool     rxd_was_gpio_pd_when_bt_rst_rose;
    bool     rxd_switched_to_uart_pu_after_rst;

    /* Synopsys DW_apb_uart 4.04a (dwuart3@0xEC118000) */
    uint32_t lcr, mcr, fcr, ier, dll, dlh, dlf;
    uint32_t dlf_mask;
    uint32_t dlf_bits;
    uint32_t phys_clk_hz;      /* true simulated dwuart3 clock Hz */
    uint32_t chip_expect_baud; /* baud rate MT6639 currently listens on */
    uint64_t sim_time_us;
    uint32_t baud_switches;

    MockMtkState state;
    uint8_t  cmd_buf[128];
    size_t   cmd_pos, cmd_need;
    uint32_t raw_dma_remaining;

    uint8_t  rx_fifo[256];
    size_t   rx_head, rx_tail;

    uint32_t got_getbaud, got_ctsrts, got_setbaud_pre, got_wake1;
    uint32_t got_patch_hdrs, got_patch_order[8], got_raw_dma_bytes, got_phase3;
    uint32_t got_connfem, connfem_after_sections;
    uint32_t got_setbaud_post, got_wake2, got_power_on;
    uint32_t got_hci_reset, got_hci_ver, got_hci_bdaddr;
    bool     protocol_error;

    /* bt@2.4 MT6639 static-BAR0 CB_INFRA_RGU mock */
    uint32_t mt_conn_ver;
    uint32_t mt_rgu_wf;               /* 0x70028600 — MUST NEVER BE WRITTEN! */
    uint32_t mt_rgu_bt;               /* 0x70028610 — SOLE permitted BAR0 write */
    uint32_t mt_rgu_writes;
    uint32_t mt_rgu_forbidden_writes;
    uint32_t mt_rgu_pre_kick_snaps;
    uint32_t mt_rgu_last_assert_val;
    uint32_t mt_rgu_last_deassert_val;
    bool     mt_rgu_saw_assert;
    bool     mt_rgu_pulse_completed;
    bool     mt_rgu_rxd_was_pd_during_kick;
    bool     mt_pad_rst_with_en_completed;
    uint32_t needs_rgu_kick_mode;     /* 0=Attempt1 works, 1=Attempt2a wakes, 2=Attempt2b wakes */
} MockO81aBoard;

static bool mb_uart_clock_running(const MockO81aBoard *b)
{
    return ((b->clkdiv3 & XR_PERI_CRG_CLKDIV3_SC_GT_UART) != 0u) &&
           ((b->clkgt1  & XR_PERI_CRG_UART3_CLK_MASK) == XR_PERI_CRG_UART3_CLK_MASK) &&
           ((b->rst2    & XR_PERI_CRG_RST2_UART3_N) != 0u);
}

static uint32_t mb_current_wire_baud(const MockO81aBoard *b)
{
    uint32_t dbits = b->dlf_bits ? b->dlf_bits : 4u;
    uint32_t dmask = b->dlf_mask ? b->dlf_mask : 0x0Fu;
    uint64_t quot  = ((uint64_t)b->dlh << 8u) | (uint64_t)b->dll;
    uint64_t denom = (quot << dbits) + (uint64_t)(b->dlf & dmask);
    if (denom == 0u || b->phys_clk_hz == 0u) return 0u;
    uint64_t num = ((uint64_t)b->phys_clk_hz << dbits) / 16u;
    return (uint32_t)((num + (denom / 2u)) / denom);
}

static uint32_t mb_g3_ext(const MockO81aBoard *b) { return b->g3_dr & b->g3_ddr; }
static uint32_t mb_g4_ext(const MockO81aBoard *b) { return b->g4_dr & b->g4_ddr; }

static uint32_t mb_g3_reg_r(void *ctx, uint32_t off)
{
    MockO81aBoard *b = (MockO81aBoard *)ctx;
    if (off == XR_CONNV3_DW_GPIO_DDR)    return b->g3_ddr;
    if (off == XR_CONNV3_DW_GPIO_DR0)    return b->g3_dr & 0xFFFFu;
    if (off == XR_CONNV3_DW_GPIO_DR1)    return (b->g3_dr >> 16u) & 0xFFFFu;
    if (off == XR_CONNV3_DW_GPIO_EXT)    return mb_g3_ext(b);
    if (off == XR_CONNV3_DW_GPIO_VER_ID) return b->g3_ver;
    return 0u;
}

static void mb_g3_reg_w(void *ctx, uint32_t off, uint32_t val)
{
    MockO81aBoard *b = (MockO81aBoard *)ctx;
    uint32_t other_mask = ~(1u << XR_GPIO3_BIT_BT_FMD);
    uint32_t prev_other = mb_g3_ext(b) & other_mask;
    if (off == XR_CONNV3_DW_GPIO_DDR) {
        b->g3_ddr = val;
    } else if (off == XR_CONNV3_DW_GPIO_DR0) {
        uint32_t mask = (val >> 16u) & 0xFFFFu;
        b->g3_dr = (b->g3_dr & ~mask) | (val & mask);
    } else if (off == XR_CONNV3_DW_GPIO_DR1) {
        uint32_t mask = ((val >> 16u) & 0xFFFFu) << 16u;
        b->g3_dr = (b->g3_dr & ~mask) | (((val & 0xFFFFu) << 16u) & mask);
    }
    if ((mb_g3_ext(b) & other_mask) != prev_other) {
        b->g3_other_bit_glitched = true;
    }
}

static uint32_t mb_g4_reg_r(void *ctx, uint32_t off)
{
    MockO81aBoard *b = (MockO81aBoard *)ctx;
    if (off == XR_CONNV3_DW_GPIO_DDR)    return b->g4_ddr;
    if (off == XR_CONNV3_DW_GPIO_DR0)    return b->g4_dr & 0xFFFFu;
    if (off == XR_CONNV3_DW_GPIO_DR1)    return (b->g4_dr >> 16u) & 0xFFFFu;
    if (off == XR_CONNV3_DW_GPIO_EXT)    return mb_g4_ext(b);
    if (off == XR_CONNV3_DW_GPIO_VER_ID) return b->g4_ver;
    return 0u;
}

static void mb_g4_reg_w(void *ctx, uint32_t off, uint32_t val)
{
    MockO81aBoard *b = (MockO81aBoard *)ctx;
    uint32_t prev_wf = mb_g4_ext(b) & ((1u << XR_GPIO4_BIT_WF_RST) | (1u << XR_GPIO4_BIT_EP_PMIC_EN));
    if (off == XR_CONNV3_DW_GPIO_DDR) {
        b->g4_ddr = val;
    } else if (off == XR_CONNV3_DW_GPIO_DR0) {
        uint32_t mask = (val >> 16u) & 0xFFFFu;
        b->g4_dr = (b->g4_dr & ~mask) | (val & mask);
    } else if (off == XR_CONNV3_DW_GPIO_DR1) {
        uint32_t mask = ((val >> 16u) & 0xFFFFu) << 16u;
        b->g4_dr = (b->g4_dr & ~mask) | (((val & 0xFFFFu) << 16u) & mask);
    }
    uint32_t now_wf = mb_g4_ext(b) & ((1u << XR_GPIO4_BIT_WF_RST) | (1u << XR_GPIO4_BIT_EP_PMIC_EN));
    if (now_wf != prev_wf) {
        b->g4_wifi_glitched = true;
    }
}

static void mock_push_rx(MockO81aBoard *b, const uint8_t *data, size_t len)
{
    for (size_t i = 0u; i < len; ++i) {
        size_t next = (b->rx_tail + 1u) % sizeof(b->rx_fifo);
        if (next != b->rx_head) {
            b->rx_fifo[b->rx_tail] = data[i];
            b->rx_tail = next;
        }
    }
}

static void mock_handle_complete_cmd(MockO81aBoard *b)
{
    const uint8_t *c = b->cmd_buf;
    const size_t n   = b->cmd_pos;

    if (n == 1u && c[0] == 0xFFu) {
        if (b->got_patch_hdrs == 0u) {
            static const uint8_t kWake1[10] = {
                0xFFu, 0x04u, 0xE4u, 0x06u, 0x02u, 0x03u, 0x02u, 0x00u, 0x00u, 0x03u
            };
            b->got_wake1++;
            mock_push_rx(b, kWake1, sizeof(kWake1));
        } else {
            static const uint8_t kWake2[10] = {
                0x04u, 0xE4u, 0x07u, 0x02u, 0x03u, 0x03u, 0x00u, 0x00u, 0x03u, 0x01u
            };
            b->got_wake2++;
            mock_push_rx(b, kWake2, sizeof(kWake2));
        }
        return;
    }
    if (n == 10u && c[0] == 0x02u && c[1] == 0x6Fu && c[2] == 0xFCu && c[9] == 0x03u) {
        static const uint8_t kP3[8] = { 0x04u, 0xE4u, 0x05u, 0x02u, 0x01u, 0x01u, 0x00u, 0x00u };
        b->got_phase3++;
        mock_push_rx(b, kP3, sizeof(kP3));
        return;
    }
    if (n >= 8u && c[0] == 0x01u && c[1] == 0x6Fu && c[2] == 0xFCu) {
        uint8_t op = c[5];
        if (op == 0x04u && n == 9u && c[8] == 0x02u) {
            static const uint8_t kGb[13] = {
                0x04u, 0xE4u, 0x0Au, 0x02u, 0x04u, 0x06u, 0x00u, 0x00u, 0x02u,
                0x00u, 0xC2u, 0x01u, 0x00u
            };
            b->got_getbaud++;
            mock_push_rx(b, kGb, sizeof(kGb));
            return;
        }
        if (op == 0x08u && n == 48u) {
            static const uint8_t kCr[11] = {
                0x04u, 0xE4u, 0x08u, 0x02u, 0x08u, 0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x03u
            };
            b->got_ctsrts++;
            mock_push_rx(b, kCr, sizeof(kCr));
            return;
        }
        if (op == 0x04u && n == 14u && c[8] == 0x01u) {
            static const uint8_t kSb[9] = { 0x04u, 0xE4u, 0x06u, 0x02u, 0x04u, 0x02u, 0x00u, 0x00u, 0x01u };
            uint32_t req_baud = (uint32_t)c[9] | ((uint32_t)c[10] << 8u) | ((uint32_t)c[11] << 16u);
            if (c[13] == 0x03u) {
                b->got_setbaud_pre++;
                b->chip_expect_baud = req_baud;
            } else if (c[13] == 0x01u) {
                b->got_setbaud_post++;
                b->chip_expect_baud = req_baud;
            } else {
                b->protocol_error = true;
            }
            mock_push_rx(b, kSb, sizeof(kSb));
            return;
        }
        if (op == 0x01u && n == 62u) {
            uint32_t dl_size  = xr_bt_get_le32(c + 10u + 4u);
            uint32_t bin_type = xr_bt_get_le32(c + 10u + 16u);
            if (b->got_patch_hdrs < 8u) b->got_patch_order[b->got_patch_hdrs] = bin_type;
            b->got_patch_hdrs++;
            b->raw_dma_remaining = dl_size;
            b->state = M_RECV_RAW_DMA;
            static const uint8_t kDlOk[8] = { 0x04u, 0xE4u, 0x05u, 0x02u, 0x01u, 0x01u, 0x00u, 0x00u };
            mock_push_rx(b, kDlOk, sizeof(kDlOk));
            return;
        }
        if (op == 0x55u && n == 62u) {
            static const uint8_t kFemOk[9] = { 0x04u, 0xE4u, 0x06u, 0x02u, 0x55u, 0x02u, 0x00u, 0x00u, 0x01u };
            b->got_connfem++;
            b->connfem_after_sections = b->got_patch_hdrs;
            mock_push_rx(b, kFemOk, sizeof(kFemOk));
            return;
        }
        if (op == 0x06u && n == 10u) {
            b->got_power_on++;
            uint8_t kPwr[8] = {
                0x04u, 0xE4u, 0x05u, 0x02u, 0x06u, 0x01u, 0x00u,
                (b->got_power_on == 1u) ? 0x02u : 0x00u
            };
            mock_push_rx(b, kPwr, sizeof(kPwr));
            return;
        }
    }
    if (n == 4u && c[0] == 0x01u) {
        uint16_t op = xr_bt_get_le16(c + 1u);
        if (op == XR_HCI_OP_RESET) {
            static const uint8_t kRst[7] = { 0x04u, 0x0Eu, 0x04u, 0x01u, 0x03u, 0x0Cu, 0x00u };
            b->got_hci_reset++;
            mock_push_rx(b, kRst, sizeof(kRst));
            return;
        }
        if (op == XR_HCI_OP_READ_LOCAL_VER) {
            static const uint8_t kVer[15] = {
                0x04u, 0x0Eu, 0x0Cu, 0x01u, 0x01u, 0x10u, 0x00u,
                0x0Cu, 0x39u, 0x66u, 0x0Cu, 0x46u, 0x00u, 0x01u, 0x00u
            };
            b->got_hci_ver++;
            mock_push_rx(b, kVer, sizeof(kVer));
            return;
        }
        if (op == XR_HCI_OP_READ_BD_ADDR) {
            static const uint8_t kBd[13] = {
                0x04u, 0x0Eu, 0x0Au, 0x01u, 0x09u, 0x10u, 0x00u,
                0x66u, 0x55u, 0x44u, 0x33u, 0x22u, 0x11u
            };
            b->got_hci_bdaddr++;
            mock_push_rx(b, kBd, sizeof(kBd));
            return;
        }
    }
    b->protocol_error = true;
}

static void mock_uart_tx_byte(MockO81aBoard *b, uint8_t byte)
{
    if (!mb_uart_clock_running(b)) {
        return;
    }
    if ((b->mcr & XR_DW_MCR_LOOP) != 0u) {
        mock_push_rx(b, &byte, 1u);
        return;
    }
    /* MT6639 requires BT_RST=1, EP_PMIC_EN=1, AND valid pre-reset strap/baud! */
    uint32_t ext = mb_g4_ext(b);
    if ((ext & ((1u << XR_GPIO4_BIT_BT_RST) | (1u << XR_GPIO4_BIT_EP_PMIC_EN))) !=
        ((1u << XR_GPIO4_BIT_BT_RST) | (1u << XR_GPIO4_BIT_EP_PMIC_EN))) {
        return;
    }
    if (!b->mcr_rts_was_asserted_when_bt_rst_rose || !b->fmd_pulsed_before_bt_rst) {
        return;
    }
    /* bt@2.4 silent-BGF simulation modes: require Attempt 2a or Attempt 2b before BGF replies */
    if (b->needs_rgu_kick_mode == 1u && !b->mt_rgu_pulse_completed) {
        return;
    }
    if (b->needs_rgu_kick_mode == 2u && !b->mt_pad_rst_with_en_completed) {
        return;
    }
    /* Strict physical baud tolerance check (<= 3% error against chip_expect_baud)! */
    if (b->phys_clk_hz > 0u && b->chip_expect_baud > 0u) {
        uint32_t wire_baud = mb_current_wire_baud(b);
        uint32_t diff = (wire_baud > b->chip_expect_baud)
                            ? (wire_baud - b->chip_expect_baud)
                            : (b->chip_expect_baud - wire_baud);
        if ((uint64_t)diff * 100ULL > (uint64_t)b->chip_expect_baud * 3ULL) {
            return; /* Baud mismatch => chip silently drops garbled frame! */
        }
    }

    if (b->state == M_RECV_RAW_DMA) {
        b->got_raw_dma_bytes++;
        if (b->raw_dma_remaining > 0u) b->raw_dma_remaining--;
        if (b->raw_dma_remaining == 0u) {
            b->state = M_WAIT_CMD; b->cmd_pos = 0u; b->cmd_need = 0u;
        }
        return;
    }
    if (b->cmd_pos == 0u) {
        b->cmd_buf[b->cmd_pos++] = byte;
        if (byte == 0xFFu) {
            b->cmd_need = 1u; mock_handle_complete_cmd(b); b->cmd_pos = 0u; b->cmd_need = 0u;
        } else if (byte == 0x01u) b->cmd_need = 4u;
        else if (byte == 0x02u)   b->cmd_need = 5u;
        else b->protocol_error = true;
        return;
    }
    if (b->cmd_pos < sizeof(b->cmd_buf)) b->cmd_buf[b->cmd_pos++] = byte;
    if (b->cmd_buf[0] == 0x01u && b->cmd_pos == 4u) b->cmd_need = 4u + (size_t)b->cmd_buf[3];
    else if (b->cmd_buf[0] == 0x02u && b->cmd_pos == 5u) b->cmd_need = 5u + (size_t)xr_bt_get_le16(&b->cmd_buf[3]);
    if (b->cmd_need > 0u && b->cmd_pos == b->cmd_need) {
        mock_handle_complete_cmd(b); b->cmd_pos = 0u; b->cmd_need = 0u;
    }
}

static bool mb_gpio_read(void *ctx, uint32_t pad, uint32_t *out)
{
    MockO81aBoard *b = (MockO81aBoard *)ctx;
    if (pad == XR_PAD_GPIO_BT_FMD) {
        *out = (mb_g3_ext(b) >> XR_GPIO3_BIT_BT_FMD) & 1u;
        return true;
    }
    uint32_t ext = mb_g4_reg_r(b, XR_CONNV3_DW_GPIO_EXT);
    if (pad == XR_PAD_GPIO_WF_RST)     { *out = (ext >> XR_GPIO4_BIT_WF_RST) & 1u;     return true; }
    if (pad == XR_PAD_GPIO_BT_RST)     { *out = (ext >> XR_GPIO4_BIT_BT_RST) & 1u;     return true; }
    if (pad == XR_PAD_GPIO_EP_PMIC_EN) { *out = (ext >> XR_GPIO4_BIT_EP_PMIC_EN) & 1u; return true; }
    return false;
}

static bool mb_gpio_write(void *ctx, uint32_t pad, bool high)
{
    MockO81aBoard *b = (MockO81aBoard *)ctx;
    if (pad == XR_PAD_GPIO_BT_FMD) {
        b->w_fmd++;
        bool ok = xr_connv3_dw_gpio3_write_fmd_pin(mb_g3_reg_r, mb_g3_reg_w, b, XR_GPIO3_BIT_BT_FMD, high);
        if (ok && high) {
            b->fmd_went_high = true;
        } else if (ok && !high && b->fmd_went_high) {
            b->fmd_pulsed_before_bt_rst = true;
        }
        return ok;
    }
    if (pad == XR_PAD_GPIO_WF_RST) {
        b->w_wf++;
        return false;
    }
    if (pad == XR_PAD_GPIO_EP_PMIC_EN) {
        b->w_pmic++;
        return xr_connv3_dw_gpio_write_pin(mb_g4_reg_r, mb_g4_reg_w, b, XR_GPIO4_BIT_EP_PMIC_EN, high);
    }
    if (pad == XR_PAD_GPIO_BT_RST) {
        b->w_bt++;
        bool ok = xr_connv3_dw_gpio_write_pin(mb_g4_reg_r, mb_g4_reg_w, b, XR_GPIO4_BIT_BT_RST, high);
        if (ok && !high) {
            b->bt_rst_driven_low_before_rise = true;
        } else if (ok && high) {
            uint32_t rxd_mux  = b->iom[XR_PERI_IOM_GPIO129_OFF >> 2u] & XR_IOM_MUX_MASK;
            uint32_t rxd_pull = b->ioc[XR_PERIR_IOC_GPIO129_OFF >> 2u] & XR_IOC_PULL_MASK;
            b->rxd_was_gpio_pd_when_bt_rst_rose = (rxd_mux == XR_MUX_FUNC_GPIO && rxd_pull == XR_IOC_PULL_DOWN);
            b->mcr_rts_was_asserted_when_bt_rst_rose = ((b->mcr & XR_DW_MCR_BASE) == XR_DW_MCR_BASE &&
                                                        (b->mcr & XR_DW_MCR_LOOP) == 0u);
            if (b->mt_rgu_pulse_completed &&
                (b->mt_rgu_bt & XR_MT6639_BT_RGU_PAD_RST_EN) != 0u &&
                b->rxd_was_gpio_pd_when_bt_rst_rose) {
                b->mt_pad_rst_with_en_completed = true;
            }
        }
        return ok;
    }
    return false;
}
static bool mb_rgu_read_ver(void *ctx, uint32_t *ver_out)
{
    MockO81aBoard *b = (MockO81aBoard *)ctx;
    *ver_out = b->mt_conn_ver;
    return true;
}
static bool mb_rgu_read32(void *ctx, uint32_t chip_addr, uint32_t *val_out)
{
    MockO81aBoard *b = (MockO81aBoard *)ctx;
    if (chip_addr == XR_MT6639_CB_RGU_BT_SUBSYS_RST) {
        *val_out = b->mt_rgu_bt;
        return true;
    }
    return false;
}
static bool mb_rgu_write32(void *ctx, uint32_t chip_addr, uint32_t val)
{
    MockO81aBoard *b = (MockO81aBoard *)ctx;
    if (!xr_mt6639_bt_rgu_write_allowed(chip_addr)) {
        b->mt_rgu_forbidden_writes++;
        return false;
    }
    b->mt_rgu_writes++;
    b->mt_rgu_bt = val;
    uint32_t rxd_mux  = b->iom[XR_PERI_IOM_GPIO129_OFF >> 2u] & XR_IOM_MUX_MASK;
    uint32_t rxd_pull = b->ioc[XR_PERIR_IOC_GPIO129_OFF >> 2u] & XR_IOC_PULL_MASK;
    if ((val & XR_MT6639_BT_RGU_RST_MASK) == XR_MT6639_BT_RGU_RST_MASK) {
        b->mt_rgu_saw_assert = true;
        b->mt_rgu_last_assert_val = val;
        b->mt_rgu_rxd_was_pd_during_kick = (rxd_mux == XR_MUX_FUNC_GPIO && rxd_pull == XR_IOC_PULL_DOWN);
    } else if (b->mt_rgu_saw_assert && (val & XR_MT6639_BT_RGU_RST_MASK) == 0u) {
        b->mt_rgu_last_deassert_val = val;
        b->mt_rgu_pulse_completed = true;
    }
    return true;
}
static void mb_rgu_pre_kick_snap(void *ctx)
{
    ((MockO81aBoard *)ctx)->mt_rgu_pre_kick_snaps++;
}
static void mb_sleep_ms(void *ctx, uint32_t ms) { ((MockO81aBoard *)ctx)->sleep_ms_total += ms; }
static void mb_delay_us(void *ctx, uint32_t us) { (void)ctx; (void)us; }
static uint64_t mb_now_us(void *ctx) { return ((MockO81aBoard *)ctx)->sim_time_us; }

static uint32_t mb_crg_r(void *c, uint32_t off)
{
    MockO81aBoard *b = (MockO81aBoard *)c;
    if (off == XR_PERI_CRG_CLKGT1_RO) return b->clkgt1;
    if (off == XR_PERI_CRG_RST2_RO)   return b->rst2;
    if (off == XR_PERI_CRG_CLKDIV3)   return b->clkdiv3;
    if (off == XR_PERI_CRG_PERISTAT0) return b->peristat0;
    return 0u;
}
static void mb_crg_w(void *c, uint32_t off, uint32_t v)
{
    MockO81aBoard *b = (MockO81aBoard *)c;
    if (off == XR_PERI_CRG_CLKDIV3) {
        uint32_t mask = (v >> 16u) & 0xFFFFu;
        b->clkdiv3 = (b->clkdiv3 & ~mask) | (v & mask);
        if ((mask & XR_PERI_CRG_CLKDIV3_DIV_MASK) != 0u) {
            b->peristat0 |= XR_PERI_CRG_PERISTAT0_UART_DONE;
        }
    } else if (off == XR_PERI_CRG_CLKGT1_W1S) {
        b->clkgt1 |= v;
    } else if (off == XR_PERI_CRG_CLKGT1_W1C) {
        b->clkgt1 &= ~v;
    } else if (off == XR_PERI_CRG_RST2_W1S) {
        b->rst2 |= v;
    } else if (off == XR_PERI_CRG_RST2_W1C) {
        if ((v & XR_PERI_CRG_RST2_UART3_N) != 0u) {
            b->rst2_assert_pulses++;
            /* Real hardware clears UART3 registers on reset! */
            b->mcr = 0u; b->lcr = 0u; b->dll = 0u; b->dlh = 0u; b->dlf = 0u;
        }
        b->rst2 &= ~v;
    }
}
static uint32_t mb_iom_r(void *c, uint32_t off) { return ((MockO81aBoard *)c)->iom[off >> 2u]; }
static void mb_iom_w(void *c, uint32_t off, uint32_t v)
{
    MockO81aBoard *b = (MockO81aBoard *)c;
    b->iom[off >> 2u] = v;
    if (off == XR_PERI_IOM_GPIO129_OFF && ((mb_g4_ext(b) >> XR_GPIO4_BIT_BT_RST) & 1u) == 1u &&
        (v & XR_IOM_MUX_MASK) == XR_MUX_FUNC_UART3_4 &&
        (b->ioc[XR_PERIR_IOC_GPIO129_OFF >> 2u] & XR_IOC_PULL_MASK) == XR_IOC_PULL_UP) {
        b->rxd_switched_to_uart_pu_after_rst = true;
    }
}
static uint32_t mb_ioc_r(void *c, uint32_t off) { return ((MockO81aBoard *)c)->ioc[off >> 2u]; }
static void mb_ioc_w(void *c, uint32_t off, uint32_t v) { ((MockO81aBoard *)c)->ioc[off >> 2u] = v; }

static uint32_t mb_uart_r(void *c, uint32_t off)
{
    MockO81aBoard *b = (MockO81aBoard *)c;
    if (off == XR_DW_UART_LCR) return b->lcr;
    if (off == XR_DW_UART_MCR) return b->mcr;
    if (off == XR_DW_UART_DLF) return b->dlf;
    if (off == XR_DW_UART_USR) return 0u;
    if (off == XR_DW_UART_UCV) return XR_DW_UART_UCV_404A;
    if (off == XR_DW_UART_CPR) return 0x00043F32u;
    if (off == XR_DW_UART_LSR) {
        uint32_t lsr = XR_DW_LSR_THRE;
        if (mb_uart_clock_running(b)) lsr |= XR_DW_LSR_TEMT;
        if (b->rx_head != b->rx_tail) lsr |= XR_DW_LSR_DR;
        return lsr;
    }
    if (off == XR_DW_UART_RBR) {
        if (b->rx_head == b->rx_tail) return 0u;
        uint8_t v = b->rx_fifo[b->rx_head];
        b->rx_head = (b->rx_head + 1u) % sizeof(b->rx_fifo);
        if ((b->mcr & XR_DW_MCR_LOOP) != 0u && b->phys_clk_hz > 0u) {
            uint32_t wire_baud = mb_current_wire_baud(b);
            if (wire_baud > 0u) {
                uint64_t byte_us = (10000000ULL + (wire_baud / 2u)) / (uint64_t)wire_baud;
                if (byte_us == 0u) byte_us = 1u;
                b->sim_time_us += byte_us;
            }
        }
        return v;
    }
    return 0u;
}

static void mb_uart_w(void *c, uint32_t off, uint32_t v)
{
    MockO81aBoard *b = (MockO81aBoard *)c;
    if (off == XR_DW_UART_LCR)      b->lcr = v;
    else if (off == XR_DW_UART_MCR) { b->mcr = v; b->baud_switches++; }
    else if (off == XR_DW_UART_FCR) {
        b->fcr = v;
        if ((v & XR_DW_FCR_CLEAR_RCVR) != 0u) {
            b->rx_head = 0u; b->rx_tail = 0u;
        }
    }
    else if (off == XR_DW_UART_IER) b->ier = v;
    else if (off == XR_DW_UART_DLF) {
        uint32_t dmask = b->dlf_mask ? b->dlf_mask : 0x0Fu;
        b->dlf = v & dmask;
    }
    else if (off == XR_DW_UART_DLL && (b->lcr & XR_DW_LCR_DLAB)) b->dll = v & 0xFFu;
    else if (off == XR_DW_UART_DLH && (b->lcr & XR_DW_LCR_DLAB)) b->dlh = v & 0xFFu;
    else if (off == XR_DW_UART_THR && !(b->lcr & XR_DW_LCR_DLAB)) {
        mock_uart_tx_byte(b, (uint8_t)(v & 0xFFu));
    }
}

static void init_mock_board(MockO81aBoard *b, uint32_t phys_clk_hz, uint32_t dlf_bits)
{
    memset(b, 0, sizeof(*b));
    b->g3_ver = XR_CONNV3_DW_GPIO_VER1;
    b->g3_ddr = (1u << 0u) | (1u << 12u); /* unrelated dw_gpio3 pins */
    b->g3_dr  = (1u << 0u) | (1u << 12u);
    b->g4_ver = XR_CONNV3_DW_GPIO_VER1;
    b->g4_ddr = (1u << XR_GPIO4_BIT_WF_RST) | (1u << XR_GPIO4_BIT_EP_PMIC_EN);
    b->g4_dr  = (1u << XR_GPIO4_BIT_WF_RST) | (1u << XR_GPIO4_BIT_EP_PMIC_EN);
    b->clkdiv3 = 0x0000u; /* Cold reset: SC_GT_CLK_UART=0, DIV=0 */
    b->dlf_bits = dlf_bits;
    b->dlf_mask = (1u << dlf_bits) - 1u;
    b->phys_clk_hz = phys_clk_hz;
    b->chip_expect_baud = XR_BT_BAUD_INIT;
    b->mt_conn_ver = XR_MT6639_CONN_VER_E2;
    b->mt_rgu_wf   = 0x000103C0u;
    b->mt_rgu_bt   = 0x00010340u; /* Default bit 6 (BYPASS_WFDMA_2_SLP_PROT)=1, bit 7=0 */
}

static int run_rgu_recovery_e2e(const char *fw_path)
{
    FILE *fp = fopen(fw_path, "rb");
    if (!fp) { fprintf(stderr, "FAIL: open %s\n", fw_path); return 1; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz != 740468L) { fclose(fp); return 1; }
    uint8_t *fw = (uint8_t *)malloc((size_t)sz);
    if (!fw || fread(fw, 1u, (size_t)sz, fp) != (size_t)sz) { free(fw); fclose(fp); return 1; }
    fclose(fp);

    /* Phase A3: Cold-boot RGU fast-path (bit 7 == 0 -> immediate 0x10340 -> 0x10351 -> 0x103C0, 0 Attempt-1 timeout!) */
    {
        MockO81aBoard b;
        init_mock_board(&b, XR_BT_DWUART3_CLK_HZ, 4u);
        b.needs_rgu_kick_mode = 1u;
        b.mt_rgu_bt = 0x00010340u; /* Cold boot: bit 6=1, bit 7=0 -> fast-path fires! */
        XrConnv3Arbiter arb;
        xr_connv3_arbiter_init(&arb, true);
        XrConnv3HwOps gops = { &b, mb_gpio_read, mb_gpio_write, mb_sleep_ms };
        XrBtUartHwOps uops = {
            &b, mb_crg_r, mb_crg_w, mb_iom_r, mb_iom_w,
            mb_ioc_r, mb_ioc_w, mb_uart_r, mb_uart_w, mb_delay_us, mb_sleep_ms, mb_now_us
        };
        XrBtMtRguOps rops = {
            &b, mb_rgu_read_ver, mb_rgu_read32, mb_rgu_write32, mb_rgu_pre_kick_snap, mb_sleep_ms
        };
        XrBtBringupTelemetry tel;
        XrMt6639PatchImage img;
        int rc = xr_mt6639_bt_bringup_ex(&arb, &gops, &uops, &rops, true, 7u,
                                         XR_BT_BAUD_4M, fw, (size_t)sz, &img, &tel);
        if (rc != XR_BT_OK || b.protocol_error || b.g4_wifi_glitched || b.g3_other_bit_glitched ||
            b.w_wf != 0u || b.w_pmic != 0u || b.w_bt != 2u ||
            b.mt_rgu_writes != 2u || b.mt_rgu_forbidden_writes != 0u || b.mt_rgu_pre_kick_snaps != 1u ||
            b.mt_rgu_wf != 0x000103C0u || !b.mt_rgu_rxd_was_pd_during_kick ||
            b.mt_rgu_last_assert_val != 0x00010351u || b.mt_rgu_last_deassert_val != 0x000103C0u ||
            tel.mt_rgu_kick_allowed != 1u || tel.mt_rgu_fastpath != 1u || tel.mt_rgu_kicked != 1u ||
            tel.mt_rgu_pad_retry != 0u || tel.mt_rgu_woke_chip != 3u ||
            tel.mt_rgu_bt_pre != 0x00010340u || tel.mt_rgu_bt_post != 0x000103C0u ||
            b.got_raw_dma_bytes != 534720u || tel.stage != XR_BT_STAGE_READY) {
            fprintf(stderr, "FAIL: Phase A3 FastPath rc=%d w=%u fp=%u a=0x%x d=0x%x woke=%u dma=%u\n",
                    rc, b.mt_rgu_writes, tel.mt_rgu_fastpath, b.mt_rgu_last_assert_val,
                    b.mt_rgu_last_deassert_val, tel.mt_rgu_woke_chip, b.got_raw_dma_bytes);
            free(fw);
            return 1;
        }
    }

    /* Phase A3b: Warm-boot hung-BGF Attempt 2a fallback (bit 7 == 1 skips fast-path, Attempt 2a kicks 0x70028610!) */
    {
        MockO81aBoard b;
        init_mock_board(&b, XR_BT_DWUART3_CLK_HZ, 4u);
        b.needs_rgu_kick_mode = 1u;
        b.mt_rgu_bt = 0x000103C0u; /* Warm boot: bit 7=1 -> fast-path skipped, Attempt 2a recovers! */
        XrConnv3Arbiter arb;
        xr_connv3_arbiter_init(&arb, true);
        XrConnv3HwOps gops = { &b, mb_gpio_read, mb_gpio_write, mb_sleep_ms };
        XrBtUartHwOps uops = {
            &b, mb_crg_r, mb_crg_w, mb_iom_r, mb_iom_w,
            mb_ioc_r, mb_ioc_w, mb_uart_r, mb_uart_w, mb_delay_us, mb_sleep_ms, mb_now_us
        };
        XrBtMtRguOps rops = {
            &b, mb_rgu_read_ver, mb_rgu_read32, mb_rgu_write32, mb_rgu_pre_kick_snap, mb_sleep_ms
        };
        XrBtBringupTelemetry tel;
        XrMt6639PatchImage img;
        int rc = xr_mt6639_bt_bringup_ex(&arb, &gops, &uops, &rops, true, 7u,
                                         XR_BT_BAUD_4M, fw, (size_t)sz, &img, &tel);
        if (rc != XR_BT_OK || b.protocol_error || b.g4_wifi_glitched || b.g3_other_bit_glitched ||
            b.w_wf != 0u || b.w_pmic != 0u || b.w_bt != 2u ||
            b.mt_rgu_writes != 2u || b.mt_rgu_forbidden_writes != 0u || b.mt_rgu_pre_kick_snaps != 1u ||
            !b.mt_rgu_rxd_was_pd_during_kick ||
            tel.mt_rgu_fastpath != 0u || tel.mt_rgu_kicked != 1u ||
            tel.mt_rgu_pad_retry != 0u || tel.mt_rgu_woke_chip != 1u ||
            b.got_raw_dma_bytes != 534720u || tel.stage != XR_BT_STAGE_READY) {
            fprintf(stderr, "FAIL: Phase A3b Attempt2a rc=%d w=%u fp=%u woke=%u\n",
                    rc, b.mt_rgu_writes, tel.mt_rgu_fastpath, tel.mt_rgu_woke_chip);
            free(fw);
            return 1;
        }
    }

    /* Phase A4: Cold-boot bit 6 = 0 fast-path + Attempt 2b PAD_BT_RST retry (0 extra BAR0 writes!) */
    {
        MockO81aBoard b;
        init_mock_board(&b, XR_BT_DWUART3_CLK_HZ, 4u);
        b.needs_rgu_kick_mode = 2u;
        b.mt_rgu_bt = 0x00000300u; /* bit 6 == 0! MUST remain 0! */
        XrConnv3Arbiter arb;
        xr_connv3_arbiter_init(&arb, true);
        XrConnv3HwOps gops = { &b, mb_gpio_read, mb_gpio_write, mb_sleep_ms };
        XrBtUartHwOps uops = {
            &b, mb_crg_r, mb_crg_w, mb_iom_r, mb_iom_w,
            mb_ioc_r, mb_ioc_w, mb_uart_r, mb_uart_w, mb_delay_us, mb_sleep_ms, mb_now_us
        };
        XrBtMtRguOps rops = {
            &b, mb_rgu_read_ver, mb_rgu_read32, mb_rgu_write32, mb_rgu_pre_kick_snap, mb_sleep_ms
        };
        XrBtBringupTelemetry tel;
        XrMt6639PatchImage img;
        int rc = xr_mt6639_bt_bringup_ex(&arb, &gops, &uops, &rops, true, 7u,
                                         XR_BT_BAUD_4M, fw, (size_t)sz, &img, &tel);
        if (rc != XR_BT_OK || b.protocol_error || b.g4_wifi_glitched || b.g3_other_bit_glitched ||
            b.w_wf != 0u || b.w_pmic != 0u || b.w_bt != 4u ||
            b.mt_rgu_writes != 2u || b.mt_rgu_forbidden_writes != 0u || b.mt_rgu_pre_kick_snaps != 1u ||
            b.mt_rgu_last_assert_val != 0x00010311u || b.mt_rgu_last_deassert_val != 0x00010380u ||
            (b.mt_rgu_bt & XR_MT6639_BT_RGU_WFDMA2_SLP_BYPASS) != 0u ||
            tel.mt_rgu_fastpath != 1u || tel.mt_rgu_kicked != 1u ||
            tel.mt_rgu_pad_retry != 1u || tel.mt_rgu_woke_chip != 2u ||
            tel.mt_rgu_bt_pre != 0x00000300u || tel.mt_rgu_bt_post != 0x00010380u ||
            b.got_raw_dma_bytes != 534720u || tel.stage != XR_BT_STAGE_READY) {
            fprintf(stderr, "FAIL: Phase A4 Attempt2b rc=%d w=%u bt=%u fp=%u a=0x%x d=0x%x woke=%u\n",
                    rc, b.mt_rgu_writes, b.w_bt, tel.mt_rgu_fastpath,
                    b.mt_rgu_last_assert_val, b.mt_rgu_last_deassert_val, tel.mt_rgu_woke_chip);
            free(fw);
            return 1;
        }
    }

    /* Phase A5: Negative safety fences — bt.rgu_kick=0, dead RGU 0xFFFFFFFF, bad CONN_VER => ZERO BAR0 writes! */
    for (uint32_t neg = 0u; neg < 3u; ++neg) {
        MockO81aBoard b;
        init_mock_board(&b, XR_BT_DWUART3_CLK_HZ, 4u);
        b.needs_rgu_kick_mode = 1u;
        bool allow_kick = true;
        if (neg == 0u) allow_kick = false;
        if (neg == 1u) b.mt_rgu_bt = 0xFFFFFFFFu;
        if (neg == 2u) b.mt_conn_ver = 0xDEADBEEFu;

        XrConnv3Arbiter arb;
        xr_connv3_arbiter_init(&arb, true);
        XrConnv3HwOps gops = { &b, mb_gpio_read, mb_gpio_write, mb_sleep_ms };
        XrBtUartHwOps uops = {
            &b, mb_crg_r, mb_crg_w, mb_iom_r, mb_iom_w,
            mb_ioc_r, mb_ioc_w, mb_uart_r, mb_uart_w, mb_delay_us, mb_sleep_ms, mb_now_us
        };
        XrBtMtRguOps rops = {
            &b, mb_rgu_read_ver, mb_rgu_read32, mb_rgu_write32, mb_rgu_pre_kick_snap, mb_sleep_ms
        };
        XrBtBringupTelemetry tel;
        XrMt6639PatchImage img;
        int rc = xr_mt6639_bt_bringup_ex(&arb, &gops, &uops, &rops, allow_kick, 7u,
                                         XR_BT_BAUD_4M, fw, (size_t)sz, &img, &tel);
        if (rc != XR_BT_ERR_RX_TIMEOUT || b.mt_rgu_writes != 0u ||
            b.mt_rgu_forbidden_writes != 0u || tel.mt_rgu_kicked != 0u ||
            tel.mt_rgu_woke_chip != 0u || b.g4_wifi_glitched) {
            fprintf(stderr, "FAIL: Phase A5 neg=%u rc=%d writes=%u kicked=%u\n",
                    neg, rc, b.mt_rgu_writes, tel.mt_rgu_kicked);
            free(fw);
            return 1;
        }
    }

    free(fw);
    return 0;
}

static int run_real_firmware_and_slice2a_e2e(const char *fw_path)
{
    FILE *fp = fopen(fw_path, "rb");
    if (!fp) { fprintf(stderr, "FAIL: open %s\n", fw_path); return 1; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz != 740468L) { fclose(fp); return 1; }
    uint8_t *fw = (uint8_t *)malloc((size_t)sz);
    if (!fw || fread(fw, 1u, (size_t)sz, fp) != (size_t)sz) { free(fw); fclose(fp); return 1; }
    fclose(fp);

    /* Phase A1: Warm-boot Nominal 238.74 MHz + DW_apb_uart 4.04a (bit 7 == 1 -> 0 BAR0 writes!) */
    MockO81aBoard board;
    init_mock_board(&board, XR_BT_DWUART3_CLK_HZ, 4u);
    board.mt_rgu_bt = 0x000103C0u; /* Warm boot: PAD_BT_SUBSYS_RST_EN already 1 -> 0 BAR0 writes! */

    XrConnv3Arbiter arb;
    xr_connv3_arbiter_init(&arb, true);
    XrConnv3HwOps gops = { &board, mb_gpio_read, mb_gpio_write, mb_sleep_ms };
    XrBtUartHwOps uops = {
        &board, mb_crg_r, mb_crg_w, mb_iom_r, mb_iom_w,
        mb_ioc_r, mb_ioc_w, mb_uart_r, mb_uart_w, mb_delay_us, mb_sleep_ms, mb_now_us
    };
    XrBtMtRguOps rops = {
        &board, mb_rgu_read_ver, mb_rgu_read32, mb_rgu_write32, mb_rgu_pre_kick_snap, mb_sleep_ms
    };
    XrBtBringupTelemetry tel;
    XrMt6639PatchImage img;
    int brc = xr_mt6639_bt_bringup_ex(&arb, &gops, &uops, &rops, true, 7u,
                                      XR_BT_BAUD_4M, fw, (size_t)sz, &img, &tel);

    if (brc != XR_BT_OK || board.protocol_error ||
        board.g4_wifi_glitched || board.g3_other_bit_glitched ||
        board.w_wf != 0u || board.w_pmic != 0u || board.w_bt != 2u || board.w_fmd != 2u ||
        board.mt_rgu_writes != 0u || board.mt_rgu_forbidden_writes != 0u ||
        tel.mt_rgu_kicked != 0u || tel.mt_rgu_woke_chip != 0u ||
        mb_g4_ext(&board) != 0x07u || !arb.bt_rst_phys ||
        !board.fmd_pulsed_before_bt_rst || !board.mcr_rts_was_asserted_when_bt_rst_rose ||
        !board.bt_rst_driven_low_before_rise ||
        board.clkdiv3 != (XR_PERI_CRG_CLKDIV3_SC_GT_UART | XR_PERI_CRG_CLKDIV3_TARGET_DIV) ||
        board.rst2_assert_pulses != 1u || tel.uart_clk_hz != 238738286u ||
        tel.dlf_bits != 4u || tel.clk_calibrated != 0u || tel.fmd_pulsed != 1u ||
        tel.loopback_ok != 1u || tel.uart_ucv != XR_DW_UART_UCV_404A ||
        !board.rxd_was_gpio_pd_when_bt_rst_rose || !board.rxd_switched_to_uart_pu_after_rst ||
        board.got_raw_dma_bytes != 534720u || board.got_connfem != 1u ||
        board.connfem_after_sections != 2u || tel.stage != XR_BT_STAGE_READY) {
        fprintf(stderr, "FAIL: Phase A1 nominal E2E brc=%d stage=%u rts=%u fmd=%u cal=%u dma=%u\n",
                brc, tel.stage, board.mcr_rts_was_asserted_when_bt_rst_rose,
                board.fmd_pulsed_before_bt_rst, tel.clk_calibrated, board.got_raw_dma_bytes);
        free(fw);
        return 1;
    }

    /* Phase A2: Mismatched Physical Clock Auto-Calibration E2E (38.4M / 7 = 5.4857 MHz, 6-bit DLF!) */
    {
        MockO81aBoard slow_board;
        init_mock_board(&slow_board, 5485714u, 6u);
        XrConnv3Arbiter sarb;
        xr_connv3_arbiter_init(&sarb, true);
        XrConnv3HwOps sgops = { &slow_board, mb_gpio_read, mb_gpio_write, mb_sleep_ms };
        XrBtUartHwOps suops = {
            &slow_board, mb_crg_r, mb_crg_w, mb_iom_r, mb_iom_w,
            mb_ioc_r, mb_ioc_w, mb_uart_r, mb_uart_w, mb_delay_us, mb_sleep_ms, mb_now_us
        };
        XrBtBringupTelemetry stel;
        XrMt6639PatchImage simg;
        int src = xr_mt6639_bt_bringup(&sarb, &sgops, &suops, 7u, XR_BT_BAUD_4M, fw, (size_t)sz, &simg, &stel);
        if (src != XR_BT_OK || slow_board.protocol_error ||
            stel.dlf_bits != 6u || stel.clk_calibrated != 1u ||
            stel.uart_clk_hz < 5300000u || stel.uart_clk_hz > 5650000u ||
            stel.active_baud != XR_BT_BAUD_INIT || /* safely clamped since 5.48M < 16*4M */
            stel.stage != XR_BT_STAGE_READY) {
            fprintf(stderr, "FAIL: Phase A2 clock-cal E2E src=%d dlf=%u cal=%u clk=%u baud=%u\n",
                    src, stel.dlf_bits, stel.clk_calibrated, stel.uart_clk_hz, stel.active_baud);
            free(fw);
            return 1;
        }
    }
    free(fw);

    /* Phase B: Slice 2A Skywalk Kernel-Pipe + H4 HCI Bidirectional Bridge (bt.enable 1 -> 2) */
    XrBtHciBridge *br = (XrBtHciBridge *)calloc(1u, sizeof(XrBtHciBridge));
    XrBtH4Frame   *fr = (XrBtH4Frame *)calloc(1u, sizeof(XrBtH4Frame));
    if (!br || !fr) { free(br); free(fr); return 1; }
    xr_bt_bridge_init(br, true);

    XrBtUartSkState sk;
    xr_bt_uart_sk_state_init(&sk, tel.active_baud);
    static const uint8_t kUuid[16] = {
        0xA1u, 0xB2u, 0xC3u, 0xD4u, 0xE5u, 0xF6u, 0x47u, 0x08u,
        0x89u, 0x9Au, 0xABu, 0xBCu, 0xCDu, 0xDEu, 0xEFu, 0x01u
    };
    xr_bt_uart_sk_set_uuid(&sk, kUuid);
    uint8_t ring12[12], uuid_out[16], tio[XR_DARWIN_TERMIOS_SIZE];
    xr_bt_put_le32(ring12 + 0u, 1024u);
    xr_bt_put_le32(ring12 + 4u, 63u);
    xr_bt_put_le32(ring12 + 8u, 63u);
    size_t ulen = sizeof(uuid_out), tlen = sizeof(tio);
    if (xr_bt_uart_sk_handle_setopt(&sk, XR_DARWIN_UARTSK_OPT_SET_RING, ring12, 12u) != 0 ||
        xr_bt_uart_sk_handle_getopt(&sk, XR_DARWIN_UARTSK_OPT_GET_UUID, uuid_out, &ulen) != 0 ||
        !xr_bt_memeq(uuid_out, kUuid, 16u) ||
        xr_bt_uart_sk_handle_getopt(&sk, XR_DARWIN_UARTSK_OPT_TIOCGETA, tio, &tlen) != 0 ||
        xr_bt_uart_sk_handle_setopt(&sk, XR_DARWIN_UARTSK_OPT_TIOCSETA, tio, tlen) != 0) {
        fprintf(stderr, "FAIL: Slice 2A bluetoothd sockopt handshake\n");
        free(br); free(fr); return 1;
    }

    static const uint8_t kInitSlot[] = {
        0x01u, 0x01u, 0xFCu, 0x06u, 0x10u, 0x20u, 0x30u, 0x40u, 0x50u, 0x02u,
        0x01u, 0x4Cu, 0xFCu, 0x01u, 0x01u,
        0x01u, 0x01u, 0x10u, 0x00u,
        0x01u, 0x09u, 0x10u, 0x00u
    };
    uint32_t synth = xr_bt_bridge_tx_feed_bytes(br, kInitSlot, sizeof(kInitSlot), fr);
    if (synth != 2u || xr_bt_frame_ring_count(&br->tx_ring) != 2u || xr_bt_frame_ring_count(&br->rx_ring) != 2u) {
        fprintf(stderr, "FAIL: Slice 2A VSC split synth=%u txq=%u rxq=%u\n",
                synth, xr_bt_frame_ring_count(&br->tx_ring), xr_bt_frame_ring_count(&br->rx_ring));
        free(br); free(fr); return 1;
    }

    uint8_t out[XR_BT_H4_MAX_FRAME];
    uint16_t l1 = xr_bt_bridge_rx_pop(br, out, sizeof(out));
    uint16_t l2 = xr_bt_bridge_rx_pop(br, out, sizeof(out));
    if (l1 != 16u || l2 != 16u || out[2] != 0x0Du ||
        out[4] != 0x4Cu || out[5] != 0xFCu || out[6] != 0x00u || out[7] != 0x01u) {
        fprintf(stderr, "FAIL: Slice 2A synthetic 16B VSC CC mismatch l1=%u l2=%u\n", l1, l2);
        free(br); free(fr); return 1;
    }

    /* bt@2.5 standard optional HCI init shims + 0x1002 RX octet[18] |= 0x0C */
    static const uint8_t kStdInit[] = {
        0x01u, 0x5Au, 0x0Cu, 0x00u, /* 0x0C5A -> 8 B */
        0x01u, 0x5Bu, 0x0Cu, 0x01u, 0x01u, /* 0x0C5B -> 7 B */
        0x01u, 0x4Au, 0x20u, 0x00u, /* 0x204A -> 8 B */
        0x01u, 0x74u, 0x20u, 0x02u, 0x20u, 0x01u /* 0x2074 -> 7 B */
    };
    uint32_t sstd = xr_bt_bridge_tx_feed_bytes(br, kStdInit, sizeof(kStdInit), fr);
    uint16_t sl1 = xr_bt_bridge_rx_pop(br, out, sizeof(out));
    uint16_t sl2 = xr_bt_bridge_rx_pop(br, out, sizeof(out));
    uint16_t sl3 = xr_bt_bridge_rx_pop(br, out, sizeof(out));
    uint16_t sl4 = xr_bt_bridge_rx_pop(br, out, sizeof(out));
    if (sstd != 4u || sl1 != 8u || sl2 != 7u || sl3 != 8u || sl4 != 7u ||
        br->std_synthesized != 4u) {
        fprintf(stderr, "FAIL: Slice 2A std HCI shim sstd=%u lens=%u/%u/%u/%u\n",
                sstd, sl1, sl2, sl3, sl4);
        free(br); free(fr); return 1;
    }
    uint8_t supp_evt[71];
    memset(supp_evt, 0, sizeof(supp_evt));
    supp_evt[0] = XR_H4_PKT_EVT; supp_evt[1] = 0x0Eu; supp_evt[2] = 68u;
    supp_evt[3] = 0x01u; supp_evt[4] = 0x02u; supp_evt[5] = 0x10u; supp_evt[6] = 0x00u;
    (void)xr_bt_bridge_rx_feed_uart_bytes(br, supp_evt, sizeof(supp_evt), fr);
    uint16_t supp_l = xr_bt_bridge_rx_pop(br, out, sizeof(out));
    if (supp_l != 71u || (out[7u + 18u] & 0x0Cu) != 0x0Cu || br->supp_cmds_patched != 1u) {
        fprintf(stderr, "FAIL: Slice 2A 0x1002 patch l=%u oct18=0x%x\n", supp_l, out[25]);
        free(br); free(fr); return 1;
    }

    for (int k = 0; k < 2; ++k) {
        uint16_t tlen_f = xr_bt_bridge_tx_pop(br, out, sizeof(out));
        if (tlen_f != 4u || xr_bt_uart_tx_poll(&uops, out, tlen_f, 1000u) != XR_BT_OK) {
            fprintf(stderr, "FAIL: Slice 2A TX pump k=%d\n", k);
            free(br); free(fr); return 1;
        }
        uint8_t raw_rx[64];
        size_t rn = 0u;
        while ((mb_uart_r(&board, XR_DW_UART_LSR) & XR_DW_LSR_DR) != 0u && rn < sizeof(raw_rx)) {
            raw_rx[rn++] = (uint8_t)mb_uart_r(&board, XR_DW_UART_RBR);
        }
        (void)xr_bt_bridge_rx_feed_uart_bytes(br, raw_rx, rn, fr);
    }

    uint16_t vlen = xr_bt_bridge_rx_pop(br, out, sizeof(out));
    if (vlen != 15u || xr_bt_get_le16(out + 11u) != XR_HCI_MFR_BROADCOM) {
        fprintf(stderr, "FAIL: Slice 2A Local_Version rewrite vlen=%u mfr=0x%x\n",
                vlen, xr_bt_get_le16(out + 11u));
        free(br); free(fr); return 1;
    }
    uint16_t blen = xr_bt_bridge_rx_pop(br, out, sizeof(out));
    if (blen != 13u || out[7] != 0x10u || out[12] != 0x02u) {
        fprintf(stderr, "FAIL: Slice 2A BD_ADDR rewrite blen=%u\n", blen);
        free(br); free(fr); return 1;
    }

    /* A2DP 3-DH5 1026-byte ACL wrap-around stress */
    uint8_t jumbo_acl[1026];
    jumbo_acl[0] = XR_H4_PKT_ACL;
    jumbo_acl[1] = 0x40u; jumbo_acl[2] = 0x20u;
    xr_bt_put_le16(jumbo_acl + 3u, 1021u);
    for (size_t i = 5u; i < sizeof(jumbo_acl); ++i) jumbo_acl[i] = (uint8_t)(i & 0xFFu);
    for (int iter = 0; iter < 64; ++iter) {
        (void)xr_bt_bridge_tx_feed_bytes(br, jumbo_acl, sizeof(jumbo_acl), fr);
        uint16_t popped = xr_bt_bridge_tx_pop(br, out, sizeof(out));
        if (popped != 1026u || out[0] != XR_H4_PKT_ACL || out[1025] != jumbo_acl[1025]) {
            fprintf(stderr, "FAIL: A2DP 3-DH5 wrap-around iter=%d popped=%u\n", iter, popped);
            free(br); free(fr); return 1;
        }
    }

    /* Phase C: Teardown (bt.enable 2 -> 0) drops ONLY GPIO_114, Wi-Fi untouched & 0 glitches! */
    int orc = xr_connv3_bt_power_off(&arb, &gops, 7u);
    free(br);
    free(fr);
    if (orc != XR_CONNV3_OK || board.g4_wifi_glitched ||
        mb_g4_ext(&board) != 0x05u || arb.bt_rst_phys ||
        board.w_wf != 0u || board.w_pmic != 0u) {
        fprintf(stderr, "FAIL: teardown Wi-Fi coexistence violated ext=0x%x\n", mb_g4_ext(&board));
        return 1;
    }
    return 0;
}

/*
 * Silicon-Exact DW_apb_uart 4.04a FIFO & Bit-Serialization Timing Simulator:
 *   - Models REAL IER.PTIME=0 behavior (LSR.THRE == 1 ONLY when TX FIFO empty!),
 *     USR.TFNF == 1 when TX FIFO < 64, and real bit-serialization timing where
 *     each TX byte moves from shift register -> RX FIFO strictly after
 *     (10 bits / physical_baud) microseconds of delay_us()!
 *   - Specifically catches any non-interleaved TX-then-RX loopback timing bug!
 */
typedef struct SiliconDwUartSim {
    uint32_t phys_clk_hz;
    uint32_t dlf_bits;
    uint32_t lcr;
    uint32_t mcr;
    uint32_t fcr;
    uint32_t dll;
    uint32_t dlh;
    uint32_t dlf;
    uint64_t now_us;
    uint64_t shift_finish_us;
    bool     shift_active;
    uint8_t  shift_byte;
    uint8_t  tx_fifo[64];
    uint32_t tx_head;
    uint32_t tx_tail;
    uint8_t  rx_fifo[16]; /* Deliberately small 16B RX FIFO to catch any overrun! */
    uint32_t rx_head;
    uint32_t rx_tail;
    bool     rx_overrun;
} SiliconDwUartSim;

static uint64_t sim_byte_us(const SiliconDwUartSim *s)
{
    uint32_t quot  = ((s->dlh & 0xFFu) << 8u) | (s->dll & 0xFFu);
    uint32_t mask  = (1u << s->dlf_bits) - 1u;
    uint64_t denom = ((uint64_t)quot << s->dlf_bits) + (uint64_t)(s->dlf & mask);
    if (denom == 0u || s->phys_clk_hz == 0u) return 87ULL;
    uint64_t baud = (((uint64_t)s->phys_clk_hz << s->dlf_bits) / 16ULL) / denom;
    if (baud == 0u) return 10000ULL;
    uint64_t us = (10ULL * 1000000ULL + (baud / 2ULL)) / baud;
    return (us == 0ULL) ? 1ULL : us;
}

static void sim_advance_tx(SiliconDwUartSim *s)
{
    uint64_t bt = sim_byte_us(s);
    while (s->shift_active && s->now_us >= s->shift_finish_us) {
        if ((s->mcr & XR_DW_MCR_LOOP) != 0u) {
            if ((s->rx_head - s->rx_tail) >= 16u) {
                s->rx_overrun = true;
            } else {
                s->rx_fifo[s->rx_head & 15u] = s->shift_byte;
                s->rx_head++;
            }
        }
        if (s->tx_tail < s->tx_head) {
            s->shift_byte = s->tx_fifo[s->tx_tail & 63u];
            s->tx_tail++;
            s->shift_finish_us += bt;
        } else {
            s->shift_active = false;
        }
    }
    if (!s->shift_active && s->tx_tail < s->tx_head) {
        s->shift_byte = s->tx_fifo[s->tx_tail & 63u];
        s->tx_tail++;
        s->shift_active = true;
        s->shift_finish_us = s->now_us + bt;
    }
}

static uint32_t sim_uart_r(void *ctx, uint32_t off)
{
    SiliconDwUartSim *s = (SiliconDwUartSim *)ctx;
    sim_advance_tx(s);
    if (off == XR_DW_UART_LCR) return s->lcr;
    if (off == XR_DW_UART_MCR) return s->mcr;
    if (off == XR_DW_UART_DLF) return s->dlf & ((1u << s->dlf_bits) - 1u);
    if (off == XR_DW_UART_USR) {
        uint32_t u = 0u;
        if ((s->tx_head - s->tx_tail) < 64u) u |= XR_DW_USR_TFNF;
        if (s->shift_active || s->tx_head != s->tx_tail) u |= XR_DW_USR_BUSY;
        return u;
    }
    if (off == XR_DW_UART_LSR) {
        uint32_t lsr = 0u;
        if (s->rx_head > s->rx_tail) lsr |= XR_DW_LSR_DR;
        /* Silicon-exact IER.PTIME=0: THRE=1 ONLY when TX FIFO is empty! */
        if (s->tx_head == s->tx_tail) lsr |= XR_DW_LSR_THRE;
        if (!s->shift_active && s->tx_head == s->tx_tail) lsr |= XR_DW_LSR_TEMT;
        if (s->rx_overrun) lsr |= XR_DW_LSR_OE;
        return lsr;
    }
    if (off == XR_DW_UART_RBR) {
        if ((s->lcr & XR_DW_LCR_DLAB) != 0u) return s->dll;
        if (s->rx_head > s->rx_tail) {
            uint8_t b = s->rx_fifo[s->rx_tail & 15u];
            s->rx_tail++;
            return b;
        }
        return 0u;
    }
    return 0u;
}

static void sim_uart_w(void *ctx, uint32_t off, uint32_t val)
{
    SiliconDwUartSim *s = (SiliconDwUartSim *)ctx;
    sim_advance_tx(s);
    if (off == XR_DW_UART_LCR) { s->lcr = val & 0xFFu; return; }
    if (off == XR_DW_UART_MCR) { s->mcr = val & 0xFFu; return; }
    if (off == XR_DW_UART_DLF) { s->dlf = val & ((1u << s->dlf_bits) - 1u); return; }
    if (off == XR_DW_UART_FCR) {
        s->fcr = val & 0xFFu;
        if (val & XR_DW_FCR_CLEAR_RCVR) { s->rx_head = s->rx_tail = 0u; s->rx_overrun = false; }
        if (val & XR_DW_FCR_CLEAR_XMIT) { s->tx_head = s->tx_tail = 0u; s->shift_active = false; }
        return;
    }
    if (off == XR_DW_UART_THR) {
        if ((s->lcr & XR_DW_LCR_DLAB) != 0u) { s->dll = val & 0xFFu; return; }
        if ((s->tx_head - s->tx_tail) < 64u) {
            s->tx_fifo[s->tx_head & 63u] = (uint8_t)(val & 0xFFu);
            s->tx_head++;
        }
        sim_advance_tx(s);
        return;
    }
    if (off == XR_DW_UART_IER && (s->lcr & XR_DW_LCR_DLAB) != 0u) {
        s->dlh = val & 0xFFu;
        return;
    }
}

static void sim_delay_us(void *ctx, uint32_t us)
{
    SiliconDwUartSim *s = (SiliconDwUartSim *)ctx;
    s->now_us += (uint64_t)us;
    sim_advance_tx(s);
}

static uint64_t sim_now_us(void *ctx)
{
    SiliconDwUartSim *s = (SiliconDwUartSim *)ctx;
    sim_advance_tx(s);
    return s->now_us;
}

static int run_silicon_dwuart_fifo_timing_test(void)
{
    /* Case 1: Nominal 238.738 MHz, 4-bit DLF, 16-byte RX FIFO, strict IER.PTIME=0 THRE */
    {
        SiliconDwUartSim sim;
        memset(&sim, 0, sizeof(sim));
        sim.phys_clk_hz = XR_BT_DWUART3_CLK_HZ;
        sim.dlf_bits    = 4u;
        XrBtUartHwOps ops;
        memset(&ops, 0, sizeof(ops));
        ops.ctx = &sim;
        ops.uart_read32 = sim_uart_r;
        ops.uart_write32 = sim_uart_w;
        ops.delay_us = sim_delay_us;
        ops.now_us = sim_now_us;
        if (xr_bt_uart_set_baud_ex(&ops, XR_BT_DWUART3_CLK_HZ, XR_BT_BAUD_INIT, 4u, false) != XR_BT_OK) {
            fprintf(stderr, "FAIL: silicon sim case1 set_baud\n");
            return 1;
        }
        uint32_t dt = 0u, mb = 0u, mc = 0u;
        int rc = xr_bt_uart_timed_loopback_probe(&ops, XR_BT_DWUART3_CLK_HZ, XR_BT_BAUD_INIT, 4u, &dt, &mb, &mc);
        if (rc != XR_BT_OK || sim.rx_overrun || dt < 2700u || dt > 2860u ||
            mb < 112000u || mb > 118000u || mc < 234000000u || mc > 243000000u) {
            fprintf(stderr, "FAIL: silicon sim case1 rc=%d ovr=%d dt=%u mb=%u mc=%u\n",
                    rc, sim.rx_overrun ? 1 : 0, dt, mb, mc);
            return 1;
        }
    }
    /* Case 2: Mismatched 5.4857 MHz (38.4MHz/7) physical clock, 6-bit DLF, 16-byte RX FIFO */
    {
        SiliconDwUartSim sim;
        memset(&sim, 0, sizeof(sim));
        sim.phys_clk_hz = 5485714u;
        sim.dlf_bits    = 6u;
        XrBtUartHwOps ops;
        memset(&ops, 0, sizeof(ops));
        ops.ctx = &sim;
        ops.uart_read32 = sim_uart_r;
        ops.uart_write32 = sim_uart_w;
        ops.delay_us = sim_delay_us;
        ops.now_us = sim_now_us;
        if (xr_bt_uart_probe_dlf_bits(&ops) != 6u ||
            xr_bt_uart_set_baud_ex(&ops, XR_BT_DWUART3_CLK_HZ, XR_BT_BAUD_INIT, 6u, false) != XR_BT_OK) {
            fprintf(stderr, "FAIL: silicon sim case2 setup\n");
            return 1;
        }
        uint32_t dt = 0u, mb = 0u, mc = 0u;
        int rc = xr_bt_uart_timed_loopback_probe(&ops, XR_BT_DWUART3_CLK_HZ, XR_BT_BAUD_INIT, 6u, &dt, &mb, &mc);
        if (rc != XR_BT_OK || sim.rx_overrun || dt < 118000u || dt > 123000u ||
            mc < 5350000u || mc > 5620000u) {
            fprintf(stderr, "FAIL: silicon sim case2 rc=%d ovr=%d dt=%u mb=%u mc=%u\n",
                    rc, sim.rx_overrun ? 1 : 0, dt, mb, mc);
            return 1;
        }
        /* Reprogram with auto-calibrated mc and confirm re-measured baud == 115200 within 1.5% */
        if (xr_bt_uart_set_baud_ex(&ops, mc, XR_BT_BAUD_INIT, 6u, false) != XR_BT_OK) {
            fprintf(stderr, "FAIL: silicon sim case2 recal set_baud\n");
            return 1;
        }
        uint32_t dt2 = 0u, mb2 = 0u, mc2 = 0u;
        rc = xr_bt_uart_timed_loopback_probe(&ops, mc, XR_BT_BAUD_INIT, 6u, &dt2, &mb2, &mc2);
        if (rc != XR_BT_OK || sim.rx_overrun || mb2 < 113000u || mb2 > 117500u) {
            fprintf(stderr, "FAIL: silicon sim case2 recal rc=%d ovr=%d dt2=%u mb2=%u\n",
                    rc, sim.rx_overrun ? 1 : 0, dt2, mb2);
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    XrMt6639PatchImage *st_img = (XrMt6639PatchImage *)calloc(1u, sizeof(XrMt6639PatchImage));
    XrBtH4Parser       *st_hp  = (XrBtH4Parser *)calloc(1u, sizeof(XrBtH4Parser));
    XrBtHciBridge      *st_br  = (XrBtHciBridge *)calloc(1u, sizeof(XrBtHciBridge));
    XrBtH4Frame        *st_fr  = (XrBtH4Frame *)calloc(1u, sizeof(XrBtH4Frame));
    uint32_t passed = 0u;
    int st_rc = xr_bt_v27a_freestanding_probe(&passed, st_img, st_hp, st_br, st_fr);
    free(st_img); free(st_hp); free(st_br); free(st_fr);

    int sim_rc = run_silicon_dwuart_fifo_timing_test();
    int e2e_rc = 0;
    int rgu_rc = 0;
    if (argc >= 2) {
        e2e_rc = run_real_firmware_and_slice2a_e2e(argv[1]);
        rgu_rc = run_rgu_recovery_e2e(argv[1]);
    }
    int full_rc = (st_rc == 0 && passed == XR_BT_V21_SELFTEST_TOTAL &&
                   sim_rc == 0 && e2e_rc == 0 && rgu_rc == 0) ? 0 : 1;
    printf("[TDD][driver-bt-v2.7a] selftest=%u/%u (rc=%d) silicon_fifo_sim_rc=%d real_fw_slice2a_e2e_rc=%d rgu_recovery_e2e_rc=%d full_suite_rc=%d\n",
           passed, XR_BT_V21_SELFTEST_TOTAL, st_rc, sim_rc, e2e_rc, rgu_rc, full_rc);
    return full_rc;
}

#endif /* __STDC_HOSTED__ */
