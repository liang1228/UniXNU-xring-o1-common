/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringSpi9Core.h — Pure C11 polled PIO driver core for XRING O1 SPI9
 * (xring,dw-apb-ssi @ 0xE1507000 with GPIO_080 software CS on dw_gpio2).
 */
#ifndef XRING_SPI9_CORE_H
#define XRING_SPI9_CORE_H

#include <stddef.h>
#include <stdint.h>

#define XRING_SPI9_PHYS_BASE        0xE1507000ULL
#define XRING_SPI9_MMIO_SIZE        0x1000ULL
#define XRING_DW_GPIO2_PHYS_BASE    0xE000C100ULL
#define XRING_DW_GPIO2_MMIO_SIZE    0x100ULL
#define XRING_SPI9_CS_GPIO_BIT      16u /* GPIO_080, active-low */
#define XRING_TOUCH_IRQ_GPIO_BIT    12u /* GPIO_076, active-low */

/* DW APB SSI register offsets (dw_apb_ssi.h / spi_dma_wrap.h) */
#define XRING_DW_SPI_CTRLR0         0x00u
#define XRING_DW_SPI_CTRLR1         0x04u
#define XRING_DW_SPI_SSIENR         0x08u
#define XRING_DW_SPI_SER            0x10u
#define XRING_DW_SPI_BAUDR          0x14u
#define XRING_DW_SPI_TXFTLR         0x18u
#define XRING_DW_SPI_RXFTLR         0x1Cu
#define XRING_DW_SPI_TXFLR          0x20u
#define XRING_DW_SPI_RXFLR          0x24u
#define XRING_DW_SPI_SR             0x28u
#define XRING_DW_SPI_IMR            0x2Cu
#define XRING_DW_SPI_ICR            0x48u
#define XRING_DW_SPI_DMACR          0x4Cu
#define XRING_DW_SPI_IDR            0x58u
#define XRING_DW_SPI_VERSION        0x5Cu
#define XRING_DW_SPI_DR             0x60u
#define XRING_DW_SPI_RX_SAMPLE_DLY  0xF0u
#define XRING_SPI_DMA_WRAP_SEL      0x160u
#define XRING_SPI_DMA_WRAP_INT_MASK 0x180u

/* DW APB SSI status bits */
#define XRING_SPI_SR_BUSY           (1u << 0)
#define XRING_SPI_SR_TFNF           (1u << 1)
#define XRING_SPI_SR_TFE            (1u << 2)
#define XRING_SPI_SR_RFNE           (1u << 3)

/* CTRLR0 fields (spi-dw-core.c: dfs_offset=16, TMOD=0 TR, SPI Mode 0) */
#define XRING_SPI_CTRLR0_DFS8_32    (7u << 16)
#define XRING_SPI_CTRLR0_ENDIANNESS (1u << 25)
#define XRING_SPI_MAX_INFLIGHT      16u
#define XRING_SPI_POLL_LIMIT        200000u

struct XringSpi9Ops {
    uint32_t (*rd32)(void *ctx, uint32_t off);
    void (*wr32)(void *ctx, uint32_t off, uint32_t val);
    void (*set_cs)(void *ctx, int asserted); /* 1 = CS LOW (active), 0 = CS HIGH */
    void (*delay_us)(void *ctx, uint32_t us);
    void *ctx;
};

struct XringSpi9 {
    struct XringSpi9Ops ops;
    uint32_t idr;
    uint32_t version;
    uint32_t baudr;
    uint32_t fifo_len;
    int use_endian_bit;
    int initialized;
};

static inline int xring_spi9_init(struct XringSpi9 *spi, const struct XringSpi9Ops *ops,
                                  uint32_t baudr, int use_endian_bit)
{
    if (!spi || !ops || !ops->rd32 || !ops->wr32 || !ops->set_cs) {
        return -1;
    }
    if (baudr < 2u || (baudr & 1u) != 0u || baudr > 65534u) {
        return -2;
    }
    spi->ops = *ops;
    spi->baudr = baudr;
    spi->use_endian_bit = use_endian_bit ? 1 : 0;
    spi->initialized = 0;

    /* Ensure CS is deasserted (HIGH) before configuring controller */
    ops->set_cs(ops->ctx, 0);

    /* Disable SSI, mask all interrupts, clear sticky status, disable DMA */
    ops->wr32(ops->ctx, XRING_DW_SPI_SSIENR, 0u);
    ops->wr32(ops->ctx, XRING_DW_SPI_IMR, 0u);
    ops->wr32(ops->ctx, XRING_SPI_DMA_WRAP_INT_MASK, 0x3u);
    ops->wr32(ops->ctx, XRING_SPI_DMA_WRAP_SEL, 0u);
    ops->wr32(ops->ctx, XRING_DW_SPI_DMACR, 0u);
    (void)ops->rd32(ops->ctx, XRING_DW_SPI_ICR);
    ops->wr32(ops->ctx, XRING_DW_SPI_SER, 0u);

    spi->idr = ops->rd32(ops->ctx, XRING_DW_SPI_IDR);
    spi->version = ops->rd32(ops->ctx, XRING_DW_SPI_VERSION);

    /* Detect FIFO depth (bounded to 64) */
    uint32_t fifo = 1u;
    for (; fifo < 64u; ++fifo) {
        ops->wr32(ops->ctx, XRING_DW_SPI_TXFTLR, fifo);
        if (ops->rd32(ops->ctx, XRING_DW_SPI_TXFTLR) != fifo) {
            break;
        }
    }
    ops->wr32(ops->ctx, XRING_DW_SPI_TXFTLR, 0u);
    ops->wr32(ops->ctx, XRING_DW_SPI_RXFTLR, 0u);
    spi->fifo_len = (fifo <= 1u) ? 16u : fifo;

    /* Configure 8-bit full-duplex SPI Mode 0 (CPOL=0, CPHA=0, SSTE=0) */
    uint32_t cr0 = XRING_SPI_CTRLR0_DFS8_32;
    if (spi->use_endian_bit) {
        cr0 |= XRING_SPI_CTRLR0_ENDIANNESS;
    }
    ops->wr32(ops->ctx, XRING_DW_SPI_CTRLR0, cr0);
    ops->wr32(ops->ctx, XRING_DW_SPI_CTRLR1, 0u);
    ops->wr32(ops->ctx, XRING_DW_SPI_BAUDR, baudr);
    ops->wr32(ops->ctx, XRING_DW_SPI_RX_SAMPLE_DLY, 0u);
    ops->wr32(ops->ctx, XRING_DW_SPI_SER, 1u);
    ops->wr32(ops->ctx, XRING_DW_SPI_SSIENR, 1u);

    spi->initialized = 1;
    return 0;
}

static inline int xring_spi9_xfer(struct XringSpi9 *spi, const uint8_t *tx, uint8_t *rx, size_t len)
{
    if (!spi || !spi->initialized || len == 0u || (!tx && !rx)) {
        return -1;
    }
    const struct XringSpi9Ops *ops = &spi->ops;
    uint32_t max_inflight = spi->fifo_len / 2u;
    if (max_inflight < 1u) max_inflight = 1u;
    if (max_inflight > XRING_SPI_MAX_INFLIGHT) max_inflight = XRING_SPI_MAX_INFLIGHT;

    /* Drain any stale RX bytes before asserting CS */
    for (unsigned drain = 0u; drain < 256u && (ops->rd32(ops->ctx, XRING_DW_SPI_SR) & XRING_SPI_SR_RFNE); ++drain) {
        (void)ops->rd32(ops->ctx, XRING_DW_SPI_DR);
    }

    ops->set_cs(ops->ctx, 1);
    if (ops->delay_us) ops->delay_us(ops->ctx, 1u);

    size_t tx_done = 0u;
    size_t rx_done = 0u;
    unsigned stalls = 0u;

    while (rx_done < len) {
        int progressed = 0;
        uint32_t sr = ops->rd32(ops->ctx, XRING_DW_SPI_SR);

        while (tx_done < len && (tx_done - rx_done) < max_inflight && (sr & XRING_SPI_SR_TFNF)) {
            uint8_t b = tx ? tx[tx_done] : 0u;
            ops->wr32(ops->ctx, XRING_DW_SPI_DR, (uint32_t)b);
            ++tx_done;
            progressed = 1;
            sr = ops->rd32(ops->ctx, XRING_DW_SPI_SR);
        }

        while (rx_done < tx_done && (sr & XRING_SPI_SR_RFNE)) {
            uint8_t b = (uint8_t)(ops->rd32(ops->ctx, XRING_DW_SPI_DR) & 0xFFu);
            if (rx) rx[rx_done] = b;
            ++rx_done;
            progressed = 1;
            sr = ops->rd32(ops->ctx, XRING_DW_SPI_SR);
        }

        if (progressed) {
            stalls = 0u;
        } else {
            if (++stalls > XRING_SPI_POLL_LIMIT) {
                ops->set_cs(ops->ctx, 0);
                return -2;
            }
        }
    }

    for (unsigned wait = 0u; wait < XRING_SPI_POLL_LIMIT; ++wait) {
        uint32_t sr = ops->rd32(ops->ctx, XRING_DW_SPI_SR);
        if ((sr & XRING_SPI_SR_TFE) && !(sr & XRING_SPI_SR_BUSY)) {
            break;
        }
    }

    if (ops->delay_us) ops->delay_us(ops->ctx, 1u);
    ops->set_cs(ops->ctx, 0);
    return 0;
}

#endif /* XRING_SPI9_CORE_H */
