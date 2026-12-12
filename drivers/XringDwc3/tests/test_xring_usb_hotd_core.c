/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host TDD suite for XringDualCdcCore.h + XringHotdProtoCore.h.
 * Covers Dual-CDC IAD descriptors, XRING O1 TxFIFO validation, non-coherent WC DMA
 * flush ordering, mock DWC3 v2.00a Port 0 + Port 1 state machine, HW NAK backpressure,
 * ClearStall recovery, SPSC wraparound, HOT1/HOTR streaming CRC32 framing, and 16-way
 * tunnel ABI.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "XringDualCdcCore.h"
#include "XringHotdProtoCore.h"

/* ---- Mock DWC3 v2.00a register file + non-coherent DMA verifier ---- */
struct MockDwc3 {
    uint32_t regs[0x10000u / 4u];
    uint32_t depcmd_calls;
    uint32_t clearstall_mask;
    uint32_t startxfer_mask;
    uint32_t endxfer_mask;
    uint32_t setepcfg_mask;
    uint32_t fifo_seen[16];
    uint32_t depcfg_p1_seen[16];
    uint32_t depstartcfg_p2_count;
    uint32_t dma_flushes;
    uint64_t last_flush_va;
    size_t   last_flush_len;
    uint8_t  p0_rx[4096];
    size_t   p0_rx_len;
    uint8_t  p1_rx[65536];
    size_t   p1_rx_len;
    uint32_t p1_wakeups;
    uint32_t state_changes;
    uint8_t *p0_dma;
    uint8_t *p1_dma;
    uint32_t ev_wr_off;
};

static uint32_t mock_rd32(void *ctx, uint32_t off)
{
    struct MockDwc3 *m = (struct MockDwc3 *)ctx;
    assert(off < sizeof(m->regs) && (off & 3u) == 0u);
    return m->regs[off / 4u];
}

static void mock_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct MockDwc3 *m = (struct MockDwc3 *)ctx;
    assert(off < sizeof(m->regs) && (off & 3u) == 0u);
    if (off == XR_DCDC_GEVNTCOUNT0) {
        uint32_t cur = m->regs[off / 4u] & 0xFFFFu;
        uint32_t dec = val & 0xFFFFu;
        m->regs[off / 4u] = (dec <= cur) ? (cur - dec) : 0u;
        return;
    }
    if (off == XR_DCDC_DCTL) {
        m->regs[off / 4u] = val & ~XR_DCDC_DCTL_CSFTRST;
        if ((val & XR_DCDC_DCTL_RUN_STOP) == 0u) {
            m->regs[XR_DCDC_DSTS / 4u] |= XR_DCDC_DSTS_DEVCTRLHLT;
        } else {
            m->regs[XR_DCDC_DSTS / 4u] &= ~XR_DCDC_DSTS_DEVCTRLHLT;
        }
        return;
    }
    if (off >= XR_DCDC_DEPCMD_BASE && off < XR_DCDC_DEPCMD_BASE + 16u * 0x10u) {
        uint32_t ep = (off - XR_DCDC_DEPCMD_BASE) / 0x10u;
        uint32_t reg_in_ep = (off - XR_DCDC_DEPCMD_BASE) % 0x10u;
        if (reg_in_ep == 0x0Cu && (val & XR_DCDC_DEPCMD_CMDACT)) {
            uint32_t cmd = val & 0xFu;
            m->depcmd_calls++;
            if (cmd == XR_DCDC_DEPCMD_SETEPCONFIG) {
                m->setepcfg_mask |= (1u << ep);
                uint32_t p0 = m->regs[(off - 0x0Cu + 0x08u) / 4u];
                uint32_t p1 = m->regs[(off - 0x0Cu + 0x04u) / 4u];
                m->fifo_seen[ep] = (p0 >> 17u) & 0x1Fu;
                m->depcfg_p1_seen[ep] = p1;
            } else if (cmd == XR_DCDC_DEPCMD_DEPSTARTCFG) {
                if (((val >> 16u) & 0xFFFFu) == 2u) {
                    m->depstartcfg_p2_count++;
                }
            } else if (cmd == XR_DCDC_DEPCMD_STARTTRANSFER) {
                m->startxfer_mask |= (1u << ep);
                /* Return non-zero resource index (ep + 1) in bits [22:16] */
                m->regs[off / 4u] = ((ep + 1u) << 16u);
                return;
            } else if (cmd == XR_DCDC_DEPCMD_ENDTRANSFER) {
                m->endxfer_mask |= (1u << ep);
            } else if (cmd == XR_DCDC_DEPCMD_CLEARSTALL) {
                m->clearstall_mask |= (1u << ep);
            }
            m->regs[off / 4u] = val & ~XR_DCDC_DEPCMD_CMDACT;
            return;
        }
    }
    m->regs[off / 4u] = val;
}

static void mock_delay_us(void *ctx, uint32_t us)
{
    (void)ctx;
    (void)us;
}

static void mock_dma_flush(void *ctx, const void *va, size_t len)
{
    struct MockDwc3 *m = (struct MockDwc3 *)ctx;
    assert(va != NULL && len > 0u);
    m->dma_flushes++;
    m->last_flush_va = (uint64_t)(uintptr_t)va;
    m->last_flush_len = len;
}

static void mock_p0_rx(void *ctx, const uint8_t *data, uint32_t len)
{
    struct MockDwc3 *m = (struct MockDwc3 *)ctx;
    if (m->p0_rx_len + len <= sizeof(m->p0_rx)) {
        memcpy(m->p0_rx + m->p0_rx_len, data, len);
        m->p0_rx_len += len;
    }
}

static void mock_p0_state(void *ctx, bool configured, bool dtr, uint32_t speed)
{
    struct MockDwc3 *m = (struct MockDwc3 *)ctx;
    (void)configured;
    (void)dtr;
    (void)speed;
    m->state_changes++;
}

static void mock_p1_rx(void *ctx, const uint8_t *data, uint32_t len)
{
    struct MockDwc3 *m = (struct MockDwc3 *)ctx;
    if (m->p1_rx_len + len <= sizeof(m->p1_rx)) {
        memcpy(m->p1_rx + m->p1_rx_len, data, len);
        m->p1_rx_len += len;
    }
}

static void mock_p1_wake(void *ctx)
{
    struct MockDwc3 *m = (struct MockDwc3 *)ctx;
    m->p1_wakeups++;
}

static void mock_push_evt(struct MockDwc3 *m, uint32_t evt)
{
    uint32_t off = m->ev_wr_off;
    memcpy(m->p0_dma + XR_DCDC_P0_OFF_EVNT + off, &evt, 4u);
    m->ev_wr_off = (off + 4u) % XR_DCDC_P0_EVNT_BYTES;
    m->regs[XR_DCDC_GEVNTCOUNT0 / 4u] += 4u;
}

static uint32_t mk_devt(uint32_t ev) { return 1u | (ev << 8u); }
static uint32_t mk_epevt(uint32_t ep, uint32_t ev, uint32_t status)
{
    return (ep << 1u) | (ev << 6u) | (status << 12u);
}

static void test_descriptors_and_txfifo(void)
{
    uint8_t dev_single[18], dev_dual[18];
    xr_dcdc_build_device_desc(dev_single, false);
    xr_dcdc_build_device_desc(dev_dual, true);
    assert(dev_single[0] == 18 && dev_single[1] == 1);
    assert(dev_single[4] == 0xEF && dev_single[5] == 0x02 && dev_single[6] == 0x01);
    assert((uint16_t)(dev_single[8] | (dev_single[9] << 8)) == XR_DCDC_VID);
    assert((uint16_t)(dev_single[10] | (dev_single[11] << 8)) == XR_DCDC_PID_SINGLE);
    assert((uint16_t)(dev_dual[10] | (dev_dual[11] << 8)) == XR_DCDC_PID_DUAL);
    assert(dev_dual[12] == 0x00 && dev_dual[13] == 0x02); /* bcdDevice 0x0200 */

    uint8_t cfg[256];
    size_t n_single = xr_dcdc_build_config_desc(cfg, sizeof(cfg), false, false, false);
    assert(n_single == XR_DCDC_CFG_LEN_SINGLE);
    assert(cfg[2] == 75u && cfg[4] == 2u);

    size_t n_dual_hs = xr_dcdc_build_config_desc(cfg, sizeof(cfg), true, false, false);
    assert(n_dual_hs == XR_DCDC_CFG_LEN_DUAL);
    assert(cfg[1] == 2u && cfg[2] == 141u && cfg[3] == 0u && cfg[4] == 4u);
    /* Verify IAD #0 at offset 9 and IAD #1 at offset 9+66=75 */
    assert(cfg[9] == 8u && cfg[10] == 0x0Bu && cfg[11] == 0u && cfg[12] == 2u);
    assert(cfg[75] == 8u && cfg[76] == 0x0Bu && cfg[77] == 2u && cfg[78] == 2u);
    /* Verify Port 1 endpoints: EP3 IN 0x83, EP4 OUT 0x04, EP4 IN 0x84, HS MPS=512 */
    assert(cfg[75 + 36 + 2] == 0x83u);
    assert(cfg[75 + 52 + 2] == 0x04u && cfg[75 + 52 + 4] == 0x00u && cfg[75 + 52 + 5] == 0x02u);
    assert(cfg[75 + 59 + 2] == 0x84u && cfg[75 + 59 + 4] == 0x00u && cfg[75 + 59 + 5] == 0x02u);

    /* Full-speed other-speed descriptor */
    size_t n_dual_fs = xr_dcdc_build_config_desc(cfg, sizeof(cfg), true, true, true);
    assert(n_dual_fs == XR_DCDC_CFG_LEN_DUAL);
    assert(cfg[1] == 7u);
    assert(cfg[75 + 52 + 4] == 64u && cfg[75 + 52 + 5] == 0u);

    /* XRING O1 real factory GTXFIFOSIZ1..4 values from DWC_usb31_header.h */
    assert(xr_dcdc_validate_txfifo_map(0x00238109u, 0x012C8109u, 0x02358109u, 0x033E8109u));
    /* Overlapping FIFO must be rejected */
    assert(!xr_dcdc_validate_txfifo_map(0x00238109u, 0x00508109u, 0x02358109u, 0x033E8109u));
    /* Zero-depth FIFO must be rejected */
    assert(!xr_dcdc_validate_txfifo_map(0x00238109u, 0x012C8109u, 0x02358000u, 0x033E8109u));
}

static size_t mock_tx_pop(void *ctx, uint8_t *dst, size_t max_len)
{
    XringHotdSpsc *ring = (XringHotdSpsc *)ctx;
    return xr_hotd_spsc_pop(ring, dst, max_len);
}

static void test_mock_dwc3_dual_cdc_lifecycle(void)
{
    struct MockDwc3 *m = (struct MockDwc3 *)calloc(1, sizeof(*m));
    uint8_t *p0_dma = (uint8_t *)aligned_alloc(4096, XR_DCDC_P0_DMA_BYTES);
    uint8_t *p1_dma = (uint8_t *)aligned_alloc(4096, XR_DCDC_P1_DMA_BYTES);
    assert(p0_dma != NULL && p1_dma != NULL);
    memset(p0_dma, 0, XR_DCDC_P0_DMA_BYTES);
    memset(p1_dma, 0, XR_DCDC_P1_DMA_BYTES);
    m->p0_dma = p0_dma;
    m->p1_dma = p1_dma;

    /* Populate XRING O1 DWC_usb31 v2.00a identity + factory TxFIFOs */
    m->regs[XR_DCDC_GSNPSID / 4u] = 0x33313230u; /* USB31 */
    m->regs[XR_DCDC_GHWPARAMS3 / 4u] = (32u << 12u) | (16u << 18u);
    m->regs[XR_DCDC_GTXFIFOSIZ1 / 4u] = 0x00238109u;
    m->regs[XR_DCDC_GTXFIFOSIZ2 / 4u] = 0x012C8109u;
    m->regs[XR_DCDC_GTXFIFOSIZ3 / 4u] = 0x02358109u;
    m->regs[XR_DCDC_GTXFIFOSIZ4 / 4u] = 0x033E8109u;
    m->regs[XR_DCDC_DCTL / 4u] = (1u << 19u); /* Pre-set KEEP_CONNECT to verify init clears it */
    m->regs[XR_DCDC_DSTS / 4u] = XR_DCDC_DSTS_DEVCTRLHLT | XR_DCDC_DSTS_HIGHSPEED;

    XringDualCdcOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx = m;
    ops.dwc3_rd32 = mock_rd32;
    ops.dwc3_wr32 = mock_wr32;
    ops.delay_us = mock_delay_us;
    ops.dma_clean_inv = mock_dma_flush;
    ops.on_p0_rx = mock_p0_rx;
    ops.on_p0_state = mock_p0_state;
    ops.on_p1_rx = mock_p1_rx;
    ops.on_p1_wake = mock_p1_wake;

    XringDualCdc *cdc = (XringDualCdc *)calloc(1, sizeof(*cdc));
    assert(xring_dual_cdc_init(cdc, &ops, p0_dma, 0x80000000ULL, p1_dma, 0x80100000ULL, "<device-serial>"));
    assert(cdc->initialized && cdc->running);
    assert(m->regs[XR_DCDC_DALEPENA / 4u] == 0x3u);
    /* Verify KEEP_CONNECT (BIT19) cleared and EP0 SETUP armed before RUN_STOP */
    assert((m->regs[XR_DCDC_DCTL / 4u] & (1u << 19u)) == 0u);
    assert((m->regs[XR_DCDC_DCTL / 4u] & XR_DCDC_DCTL_RUN_STOP) != 0u);
    assert(cdc->ep_active[0] == 1u);
    /* Verify XFER_NRDY_EN (bit 10) set ONLY on EP0/EP1, NEVER on Bulk/Intr EPs 3..9 */
    assert((m->depcfg_p1_seen[0] & (1u << 10u)) != 0u);
    assert((m->depcfg_p1_seen[1] & (1u << 10u)) != 0u);
    assert((m->depcfg_p1_seen[3] & (1u << 10u)) == 0u);
    assert((m->depcfg_p1_seen[4] & (1u << 10u)) == 0u);
    assert((m->depcfg_p1_seen[5] & (1u << 10u)) == 0u);
    assert((m->depcfg_p1_seen[7] & (1u << 10u)) == 0u);
    assert((m->depcfg_p1_seen[8] & (1u << 10u)) == 0u);
    assert((m->depcfg_p1_seen[9] & (1u << 10u)) == 0u);
    /* Verify FIFO_NUMBER assignment for all IN endpoints: pep3->1, pep5->2, pep7->3, pep9->4 */
    assert(m->fifo_seen[3] == 1u);
    assert(m->fifo_seen[5] == 2u);
    assert(m->fifo_seen[7] == 3u);
    assert(m->fifo_seen[9] == 4u);

    /* Simulate USBRST + CONNECTDONE (HS) */
    mock_push_evt(m, mk_devt(XR_DCDC_DEVT_USBRST));
    mock_push_evt(m, mk_devt(XR_DCDC_DEVT_CONNECTDONE));
    assert(xring_dual_cdc_poll(cdc, 16u) == 2u);
    assert(cdc->mps == 512u && !cdc->full_speed);

    /* Simulate GET_DESCRIPTOR(CONFIG, 141 B) */
    uint8_t setup_cfg[8] = {0x80, 0x06, 0x00, 0x02, 0x00, 0x00, 141, 0x00};
    memcpy(p0_dma + XR_DCDC_P0_OFF_EP0_BUF, setup_cfg, 8u);
    ((XringDualCdcTrb *)(void *)(p0_dma + XR_DCDC_P0_OFF_EP0_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(0u, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    mock_push_evt(m, mk_epevt(1u, XR_DCDC_DEPEVT_XFERNOTREADY, 1u));
    assert(xring_dual_cdc_poll(cdc, 16u) == 2u);
    assert(cdc->ep0_in_len == 141u);
    assert(p0_dma[XR_DCDC_P0_OFF_EP0_BUF + 2] == 141u && p0_dma[XR_DCDC_P0_OFF_EP0_BUF + 4] == 4u);
    /* Finish DATA IN + STATUS OUT */
    ((XringDualCdcTrb *)(void *)(p0_dma + XR_DCDC_P0_OFF_EP1_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(1u, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    mock_push_evt(m, mk_epevt(0u, XR_DCDC_DEPEVT_XFERNOTREADY, 2u));
    ((XringDualCdcTrb *)(void *)(p0_dma + XR_DCDC_P0_OFF_EP0_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(0u, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    assert(xring_dual_cdc_poll(cdc, 16u) == 3u);

    /* Simulate SET_CONFIGURATION(1) -> DALEPENA must become 0x3BB */
    uint8_t setup_setcfg[8] = {0x00, 0x09, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00};
    memcpy(p0_dma + XR_DCDC_P0_OFF_EP0_BUF, setup_setcfg, 8u);
    ((XringDualCdcTrb *)(void *)(p0_dma + XR_DCDC_P0_OFF_EP0_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(0u, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    mock_push_evt(m, mk_epevt(1u, XR_DCDC_DEPEVT_XFERNOTREADY, 2u));
    ((XringDualCdcTrb *)(void *)(p0_dma + XR_DCDC_P0_OFF_EP1_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(1u, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    assert(xring_dual_cdc_poll(cdc, 16u) == 3u);
    assert(cdc->configured && m->regs[XR_DCDC_DALEPENA / 4u] == XR_DCDC_DALEPENA_DUAL);
    assert(m->depstartcfg_p2_count >= 1u); /* DEPSTARTCFG(param=2) resets non-ctrl EPs */
    assert(cdc->p0_out_busy); /* Port 0 bulk OUT auto-armed */
    assert(!cdc->p1_out_busy); /* Port 1 bulk OUT NOT armed until pump verifies >=32KiB free */

    /* Set DTR on IF2 (Port 1) WITHOUT affecting IF0 (Port 0) */
    uint8_t setup_dtr2[8] = {0x21, 0x22, 0x03, 0x00, 0x02, 0x00, 0x00, 0x00};
    memcpy(p0_dma + XR_DCDC_P0_OFF_EP0_BUF, setup_dtr2, 8u);
    ((XringDualCdcTrb *)(void *)(p0_dma + XR_DCDC_P0_OFF_EP0_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(0u, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    mock_push_evt(m, mk_epevt(1u, XR_DCDC_DEPEVT_XFERNOTREADY, 2u));
    ((XringDualCdcTrb *)(void *)(p0_dma + XR_DCDC_P0_OFF_EP1_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(1u, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    assert(xring_dual_cdc_poll(cdc, 16u) == 3u);
    assert(!cdc->p0_dtr && cdc->p1_dtr);

    /* Test Hardware NAK Backpressure on EP8 Bulk OUT: ring_free < 32768 -> must NOT arm */
    XringHotdSpsc *tx_ring = (XringHotdSpsc *)calloc(1, sizeof(*tx_ring));
    xr_hotd_spsc_init(tx_ring);
    assert(!xring_dual_cdc_p1_pump(cdc, 32767u, mock_tx_pop, tx_ring));
    assert(!cdc->p1_out_busy);
    /* Now ring_free >= 32768 -> MUST arm EP8 */
    (void)xring_dual_cdc_p1_pump(cdc, 32768u, mock_tx_pop, tx_ring);
    assert(cdc->p1_out_busy);

    /* Deliver 1024 B on Port 1 EP8 Bulk OUT */
    uint8_t rx_pat[1024];
    for (size_t i = 0; i < sizeof(rx_pat); i++) rx_pat[i] = (uint8_t)(i ^ 0x5Au);
    memcpy(p1_dma + XR_DCDC_OFF_EP8_BUF, rx_pat, sizeof(rx_pat));
    ((XringDualCdcTrb *)(void *)(p1_dma + XR_DCDC_OFF_EP8_TRB))->size = XR_DCDC_DATA_EP_BYTES - 1024u;
    uint32_t flushes_before = m->dma_flushes;
    mock_push_evt(m, mk_epevt(XR_DCDC_PEP_P1_OUT, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    assert(xring_dual_cdc_poll(cdc, 16u) == 1u);
    assert(m->dma_flushes > flushes_before); /* Non-coherent dc civac enforced! */
    assert(m->p1_rx_len == 1024u && memcmp(m->p1_rx, rx_pat, 1024u) == 0);
    assert(cdc->p1_rx_bytes == 1024ULL);

    /* Test Port 1 Bulk IN exact 512B multiple -> ZLP generation */
    uint8_t tx_pat[512];
    memset(tx_pat, 0xA5, sizeof(tx_pat));
    assert(xr_hotd_spsc_push(tx_ring, tx_pat, sizeof(tx_pat)) == 512u);
    assert(xring_dual_cdc_p1_pump(cdc, 65536u, mock_tx_pop, tx_ring));
    assert(cdc->p1_in_busy && cdc->p1_in_len == 512u);
    assert(memcmp(p1_dma + XR_DCDC_OFF_EP9_BUF, tx_pat, 512u) == 0);
    /* Complete 512B TX -> ZLP pending */
    ((XringDualCdcTrb *)(void *)(p1_dma + XR_DCDC_OFF_EP9_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(XR_DCDC_PEP_P1_IN, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    assert(xring_dual_cdc_poll(cdc, 16u) == 1u);
    assert(!cdc->p1_in_busy && cdc->p1_zlp_pending && cdc->p1_tx_bytes == 512ULL);
    /* Next pump must send 0-byte ZLP */
    assert(xring_dual_cdc_p1_pump(cdc, 65536u, mock_tx_pop, tx_ring));
    assert(cdc->p1_in_busy && cdc->p1_in_len == 0u && !cdc->p1_zlp_pending && cdc->p1_tx_zlp == 1ULL);
    /* Complete ZLP */
    ((XringDualCdcTrb *)(void *)(p1_dma + XR_DCDC_OFF_EP9_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(XR_DCDC_PEP_P1_IN, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    assert(xring_dual_cdc_poll(cdc, 16u) == 1u);
    assert(!cdc->p1_in_busy && !cdc->p1_zlp_pending);

    /* Test 32768 + 20 B transfer: trailing 20 B short packet MUST clear p1_zlp_pending -> ZERO spurious ZLP! */
    uint8_t *big_tx = (uint8_t *)calloc(1, 32788u);
    assert(big_tx != NULL);
    memset(big_tx, 0x3Cu, 32788u);
    assert(xr_hotd_spsc_push(tx_ring, big_tx, 32788u) == 32788u);
    /* Chunk 1: full 32768 B */
    assert(xring_dual_cdc_p1_pump(cdc, 65536u, mock_tx_pop, tx_ring));
    assert(cdc->p1_in_busy && cdc->p1_in_len == 32768u);
    ((XringDualCdcTrb *)(void *)(p1_dma + XR_DCDC_OFF_EP9_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(XR_DCDC_PEP_P1_IN, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    assert(xring_dual_cdc_poll(cdc, 16u) == 1u);
    assert(!cdc->p1_in_busy && cdc->p1_zlp_pending);
    /* Chunk 2: trailing 20 B short packet clears p1_zlp_pending */
    assert(xring_dual_cdc_p1_pump(cdc, 65536u, mock_tx_pop, tx_ring));
    assert(cdc->p1_in_busy && cdc->p1_in_len == 20u && !cdc->p1_zlp_pending && cdc->p1_tx_zlp == 1ULL);
    ((XringDualCdcTrb *)(void *)(p1_dma + XR_DCDC_OFF_EP9_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(XR_DCDC_PEP_P1_IN, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    assert(xring_dual_cdc_poll(cdc, 16u) == 1u);
    assert(!cdc->p1_in_busy && !cdc->p1_zlp_pending);
    /* Next pump must NOT emit a spurious ZLP */
    assert(!xring_dual_cdc_p1_pump(cdc, 65536u, mock_tx_pop, tx_ring));
    assert(!cdc->p1_in_busy && cdc->p1_tx_zlp == 1ULL);
    free(big_tx);

    /* Test CLEAR_FEATURE(ENDPOINT_HALT) on EP4 IN (0x84, pep 9) */
    uint8_t setup_cs[8] = {0x02, 0x01, 0x00, 0x00, 0x84, 0x00, 0x00, 0x00};
    memcpy(p0_dma + XR_DCDC_P0_OFF_EP0_BUF, setup_cs, 8u);
    ((XringDualCdcTrb *)(void *)(p0_dma + XR_DCDC_P0_OFF_EP0_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(0u, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    mock_push_evt(m, mk_epevt(1u, XR_DCDC_DEPEVT_XFERNOTREADY, 2u));
    ((XringDualCdcTrb *)(void *)(p0_dma + XR_DCDC_P0_OFF_EP1_TRB))->size = 0u;
    mock_push_evt(m, mk_epevt(1u, XR_DCDC_DEPEVT_XFERCOMPLETE, 0u));
    assert(xring_dual_cdc_poll(cdc, 16u) == 3u);
    assert((m->clearstall_mask & (1u << XR_DCDC_PEP_P1_IN)) != 0u);
    assert(!cdc->p1_in_busy && cdc->clear_stalls >= 1u);

    free(tx_ring);
    free(cdc);
    free(p0_dma);
    free(p1_dma);
    free(m);
}

static void test_hotd_protocol_and_selftest(void)
{
    /* Standard IEEE 802.3 CRC-32 check vector */
    assert(xr_hotd_crc32((const uint8_t *)"123456789", 9u) == 0xCBF43926u);

    /* Encode + decode with junk prefix, 1-byte fragmentation, and 512B short-packet pad */
    uint8_t payload[500];
    for (size_t i = 0; i < sizeof(payload); i++) payload[i] = (uint8_t)(i * 7u + 3u);
    uint8_t wire[1024];
    size_t wlen = xr_hotd_encode_frame(wire, sizeof(wire), true, XR_HOTD_OP_RUN, 42u, payload, sizeof(payload));
    assert(wlen == XR_HOTD_HDR_BYTES + sizeof(payload));

    XringHotdFrameDecoder dec;
    uint8_t out_payload[1024];
    xr_hotd_decoder_init(&dec, true, out_payload, sizeof(out_payload));
    const uint8_t junk[5] = {0x00, 'H', 'O', 'X', 0xFF};
    for (size_t i = 0; i < sizeof(junk); i++) {
        assert(xr_hotd_decoder_feed(&dec, &junk[i], 1u) == XR_HOTD_DEC_NEED_MORE);
    }
    int rc = XR_HOTD_DEC_NEED_MORE;
    for (size_t i = 0; i < wlen; i++) {
        rc = xr_hotd_decoder_feed(&dec, &wire[i], 1u);
        if (i + 1u < wlen) assert(rc == XR_HOTD_DEC_NEED_MORE);
    }
    assert(rc == XR_HOTD_DEC_OK);
    assert(dec.op_or_status == XR_HOTD_OP_RUN && dec.seq == 42u && dec.payload_len == sizeof(payload));
    assert(memcmp(out_payload, payload, sizeof(payload)) == 0);

    /* Corrupt 1 bit -> must return CRC error */
    wire[XR_HOTD_HDR_BYTES + 10] ^= 0x01u;
    xr_hotd_decoder_init(&dec, true, out_payload, sizeof(out_payload));
    assert(xr_hotd_decoder_feed(&dec, wire, wlen) == XR_HOTD_DEC_CRC_ERR);

    /* Safe pull chunk size avoids (28 + n) % 512 == 0 */
    assert(xr_hotd_choose_safe_pull_chunk(32736u) == 32736u);
    assert(xr_hotd_choose_safe_pull_chunk(32740u) == 32736u);
    assert(xr_hotd_choose_safe_pull_chunk(100u) == XR_HOTD_PULL_MIN_CHUNK);
    assert(xr_hotd_choose_safe_pull_chunk(999999u) == XR_HOTD_PULL_MAX_CHUNK);

    /* Built-in 16/16 kernel selftest */
    uint32_t passed = 0u;
    assert(xring_hotd_core_selftest(&passed) == 0);
    assert(passed == XR_HOTD_SELFTEST_EXPECTED);

    /* Zero-heap diag.hotd formatter */
    XringHotdDiagSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    snap.dual_cdc_knob = 1u;
    snap.dual_cdc_active = 1u;
    snap.devfs_ready = 1u;
    snap.data_ready = 1u;
    snap.open_count = 1u;
    snap.selftest_ok = 1u;
    snap.rx_bytes = 1234567ULL;
    snap.tx_bytes = 7654321ULL;
    char line[512];
    size_t llen = xr_hotd_format_diag_line(line, sizeof(line), &snap);
    assert(llen > 20u && llen < sizeof(line));
    assert(strstr(line, "[XRING_HOTD]") != NULL);
    assert(strstr(line, "dual=1/1") != NULL);
    assert(strstr(line, "devfs=1") != NULL);
}

int main(void)
{
    test_descriptors_and_txfifo();
    test_mock_dwc3_dual_cdc_lifecycle();
    test_hotd_protocol_and_selftest();
    printf("[PASS] test_xring_usb_hotd_core (all Dual-CDC + HOT1/HOTR + 16/16 selftest checks green)\n");
    return 0;
}
