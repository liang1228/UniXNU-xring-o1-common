/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "XringFfaCore.h"
#include "XringSpi9Core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct MockFfa {
    unsigned calls;
    unsigned intr_once;
    uint64_t last_fid;
    uint64_t gate_mask;
    uint32_t rst_packed[4];
    unsigned rst_count;
    int pinctrl_called;
    uint32_t ioc_mux[128];
    uint32_t ioc_cfg[128];
};

static void mock_smc(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                     uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                     uint64_t out[8], void *ctx)
{
    struct MockFfa *m = (struct MockFfa *)ctx;
    (void)a2; (void)a7;
    ++m->calls;
    memset(out, 0, sizeof(uint64_t) * 8);
    if (a0 == XRING_FFA_VERSION_32) {
        assert(a1 == XRING_FFA_VERSION_1_0);
        out[0] = XRING_FFA_VERSION_1_0;
        return;
    }
    if (a0 == XRING_FFA_ID_GET_32) {
        out[0] = XRING_FFA_SUCCESS_32;
        out[2] = 0x0000u;
        return;
    }
    if (a0 == XRING_SMC_FID_SPI_PINCTRL) {
        assert(a1 == XRING_SPI_PINCTRL_DEFAULT);
        m->pinctrl_called = 1;
        out[0] = 0;
        return;
    }
    if (a0 == XRING_FFA_DIRECT_REQ_64) {
        assert(a1 == 0x00008001ULL);
        m->last_fid = a3;
        if (m->intr_once && a3 == XRING_FFA_FID_CLK_SECGATE) {
            m->intr_once = 0;
            out[0] = XRING_FFA_INTERRUPT_32;
            out[1] = 0x80010000ULL;
            return;
        }
        out[0] = XRING_FFA_DIRECT_RESP_64;
        if (a3 == XRING_FFA_FID_IOC_FUNC_GET) {
            assert(a4 < 128u);
            out[3] = 0;
            out[5] = m->ioc_mux[a4];
        } else if (a3 == XRING_FFA_FID_IOC_FUNC_SET) {
            assert(a4 < 128u);
            m->ioc_mux[a4] = (uint32_t)a5;
            out[3] = 0;
        } else if (a3 == XRING_FFA_FID_IOC_CFG_GET) {
            assert(a4 < 128u);
            out[3] = 0;
            out[5] = m->ioc_cfg[a4];
        } else if (a3 == XRING_FFA_FID_IOC_CFG_SET) {
            assert(a4 < 128u);
            m->ioc_cfg[a4] = (uint32_t)a5;
            out[3] = 0;
        } else if (a3 == XRING_FFA_FID_CLK_SECGATE) {
            assert(a5 == XRING_FFA_CLK_OPS_WRITE && a6 == 1ULL);
            m->gate_mask |= (1ULL << a4);
            out[3] = 0;
        } else if (a3 == XRING_FFA_FID_CLK_SECDIV) {
            assert(a4 == XRING_SAFE_DIV_CLK_SPI_DMA && a5 == XRING_FFA_CLK_OPS_READ);
            out[3] = 4ULL; /* div_val = 4 -> /5 */
        } else if (a3 == XRING_FFA_FID_RESET_SET) {
            assert(a4 == XRING_RST_OP_DEASSERT && a5 == XRING_RST_METHOD_SCR);
            m->rst_packed[m->rst_count++] = (uint32_t)a6;
            out[3] = 0;
        }
        return;
    }
    if (a0 == XRING_FFA_RUN_32) {
        assert(a1 == 0x80010000ULL);
        out[0] = XRING_FFA_DIRECT_RESP_64;
        if (m->last_fid == XRING_FFA_FID_CLK_SECGATE) {
            m->gate_mask |= (1ULL << XRING_SAFE_PCLK_SPI_DMA_GT);
        }
        out[3] = 0;
        return;
    }
    assert(0 && "Unexpected SMC");
}

struct MockSpi9 {
    uint32_t regs[0x200 / 4];
    uint8_t fifo[64];
    unsigned fifo_head, fifo_tail, fifo_cnt;
    int cs_asserted;
    unsigned cs_toggles;
    uint8_t captured_tx[256];
    size_t captured_len;
};

static uint32_t mock_rd32(void *ctx, uint32_t off)
{
    struct MockSpi9 *s = (struct MockSpi9 *)ctx;
    if (off == XRING_DW_SPI_SR) {
        uint32_t sr = 0;
        if (s->fifo_cnt < 32u) sr |= XRING_SPI_SR_TFNF;
        if (s->fifo_cnt == 0u) sr |= XRING_SPI_SR_TFE;
        if (s->fifo_cnt > 0u)  sr |= XRING_SPI_SR_RFNE;
        return sr;
    }
    if (off == XRING_DW_SPI_DR) {
        assert(s->fifo_cnt > 0u);
        uint8_t v = s->fifo[s->fifo_head];
        s->fifo_head = (s->fifo_head + 1u) % 64u;
        --s->fifo_cnt;
        return (uint32_t)(v ^ 0xA5u); /* loopback transform */
    }
    return s->regs[off / 4u];
}

static void mock_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct MockSpi9 *s = (struct MockSpi9 *)ctx;
    if (off == XRING_DW_SPI_TXFTLR) {
        s->regs[off / 4u] = (val < 32u) ? val : 31u;
        return;
    }
    if (off == XRING_DW_SPI_DR) {
        assert(s->cs_asserted == 1);
        assert(s->fifo_cnt < 32u);
        s->fifo[s->fifo_tail] = (uint8_t)(val & 0xFFu);
        s->fifo_tail = (s->fifo_tail + 1u) % 64u;
        ++s->fifo_cnt;
        if (s->captured_len < sizeof(s->captured_tx)) {
            s->captured_tx[s->captured_len++] = (uint8_t)(val & 0xFFu);
        }
        return;
    }
    s->regs[off / 4u] = val;
}

static void mock_set_cs(void *ctx, int asserted)
{
    struct MockSpi9 *s = (struct MockSpi9 *)ctx;
    s->cs_asserted = asserted;
    ++s->cs_toggles;
}

static void test_ffa_power_up(void)
{
    struct MockFfa m = {0};
    m.intr_once = 1;
    struct XringFfaClient cli;
    assert(xring_ffa_init(&cli, mock_smc, &m) == 0);
    assert(cli.version == XRING_FFA_VERSION_1_0);
    assert(cli.dest_id == 0x8001u);

    uint64_t div = 0;
    assert(xring_spi9_secure_power_up(&cli, &div) == 0);
    assert(m.pinctrl_called == 1);
    assert((m.ioc_mux[76] & 7u) == 0u);
    assert((m.ioc_mux[77] & 7u) == 4u);
    assert((m.ioc_mux[78] & 7u) == 4u);
    assert((m.ioc_mux[79] & 7u) == 4u);
    assert((m.ioc_mux[80] & 7u) == 0u);
    assert((m.ioc_cfg[77] & 0xFCu) == 0x40u);
    assert((m.gate_mask & (1ULL << 6)) != 0);
    assert((m.gate_mask & (1ULL << 8)) != 0);
    assert(div == 4ULL);
    assert(m.rst_count == 2);
    assert(m.rst_packed[0] == 0x01082008u);
    assert(m.rst_packed[1] == 0x01082013u);
}

static void test_spi9_pio(void)
{
    struct MockSpi9 hw = {0};
    hw.regs[XRING_DW_SPI_IDR / 4] = 0xFFFFFFFFu;
    hw.regs[XRING_DW_SPI_VERSION / 4] = 0x3430322Au;

    struct XringSpi9Ops ops = {mock_rd32, mock_wr32, mock_set_cs, NULL, &hw};
    struct XringSpi9 spi;
    assert(xring_spi9_init(&spi, &ops, 7, 0) == -2); /* odd baudr rejected */
    assert(xring_spi9_init(&spi, &ops, 8, 1) == 0);
    assert(spi.fifo_len == 32u);
    assert(hw.regs[XRING_DW_SPI_CTRLR0 / 4] == (XRING_SPI_CTRLR0_DFS8_32 | XRING_SPI_CTRLR0_ENDIANNESS));
    assert(hw.regs[XRING_DW_SPI_BAUDR / 4] == 8u);
    assert(hw.regs[XRING_DW_SPI_RX_SAMPLE_DLY / 4] == 0u);
    assert(hw.regs[XRING_DW_SPI_SSIENR / 4] == 1u);

    uint8_t tx[64], rx[64];
    for (size_t i = 0; i < sizeof(tx); ++i) tx[i] = (uint8_t)(i * 3u + 1u);
    assert(xring_spi9_xfer(&spi, tx, rx, sizeof(tx)) == 0);
    assert(hw.cs_asserted == 0);
    assert(hw.captured_len == sizeof(tx));
    for (size_t i = 0; i < sizeof(tx); ++i) {
        assert(hw.captured_tx[i] == tx[i]);
        assert(rx[i] == (uint8_t)(tx[i] ^ 0xA5u));
    }
}

int main(void)
{
    test_ffa_power_up();
    test_spi9_pio();
    printf("PASS: test_xring_spi9_core (2/2)\n");
    return 0;
}
