/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringAudioI2cBe32Core.h — Pure C11 Freestanding DW APB I2C0/1/2 Engine Core
 *                           with PERI_CRG RO Pre-Gate (RED-3), 32-bit Big-Endian
 *                           Register Framing (32/16-bit data), and Halo Bulk Chunker.
 *
 * Verified verbatim against:
 *   - source/UniXNU-xring-o1-common/drivers/XringI2c/XringI2c.cpp
 *   - references/violin-v-oss/platform/O1/DW_apb_i2c_header.h
 *   - references/violin-v-oss/platform/O1/peri_crg.h
 *   - work/ro-phase0-core/audio/XringCs35l43RegCore.h
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/01-audio-audit.md (§2.2, §4.7, §5.2)
 *
 * Hard Fences:
 *   - RED-3: Never touch I2C0/1/2 MMIO unless PERI_CRG CLKGT1/2_RO & RST1/2_RO bits 0..2 are all 1.
 *   - IC_EMPTYFIFO_HOLD_MASTER_EN: explicit RESTART (0x400) on first RX byte and STOP (0x200) on final byte.
 *   - Strictly bounded <= 8 in-flight FIFO entries (16-entry DW APB TX/RX FIFO safety margin).
 *   - Halo bulk transfers auto-chunk at <= 128 bytes (32 words, 4-byte aligned) and drain/abort cleanly on error.
 *   - ro_only mode hard-blocks ALL register writes before any IC_DATA_CMD write is emitted.
 */
#ifndef XRING_AUDIO_I2C_BE32_CORE_H
#define XRING_AUDIO_I2C_BE32_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* XRING O1 Audio I2C controller physical bases & PERI_CRG bits */
#define XRING_AI2C0_PHYS_BASE            0xEC100000ULL
#define XRING_AI2C1_PHYS_BASE            0xEC101000ULL
#define XRING_AI2C2_PHYS_BASE            0xEC102000ULL
#define XRING_AI2C_MMIO_SIZE             0x00001000ULL
#define XRING_AI2C_BUS_COUNT             3u

/* PERI_CRG@0xEC001000 offsets */
#define XRING_AI2C_PERI_CRG_PHYS_BASE    0xEC001000ULL
#define XRING_AI2C_CRG_CLKGT1_RO         0x0018u
#define XRING_AI2C_CRG_CLKGT2_RO         0x0028u
#define XRING_AI2C_CRG_RST1_RO           0x0118u
#define XRING_AI2C_CRG_RST2_RO           0x0128u

/* DW APB I2C Register Offsets (matching XringI2c.cpp) */
#define XRING_AI2C_REG_CON               0x00u
#define XRING_AI2C_REG_TAR               0x04u
#define XRING_AI2C_REG_DATA_CMD          0x10u
#define XRING_AI2C_REG_FS_SCL_HCNT       0x1Cu
#define XRING_AI2C_REG_FS_SCL_LCNT       0x20u
#define XRING_AI2C_REG_INTR_MASK         0x30u
#define XRING_AI2C_REG_RAW_INTR_STAT     0x34u
#define XRING_AI2C_REG_CLR_INTR          0x40u
#define XRING_AI2C_REG_CLR_TX_ABRT       0x54u
#define XRING_AI2C_REG_ENABLE            0x6Cu
#define XRING_AI2C_REG_STATUS            0x70u
#define XRING_AI2C_REG_TXFLR             0x74u
#define XRING_AI2C_REG_RXFLR             0x78u
#define XRING_AI2C_REG_TX_ABRT_SRC       0x80u
#define XRING_AI2C_REG_ENABLE_STATUS     0x9Cu
#define XRING_AI2C_REG_COMP_VERSION      0xF8u
#define XRING_AI2C_REG_COMP_TYPE         0xFCu

#define XRING_AI2C_COMP_TYPE_EXPECTED    0x44570140u
#define XRING_AI2C_CON_FAST_MASTER       ((1u << 0) | (2u << 1) | (1u << 5) | (1u << 6)) /* 0x65 */

#define XRING_AI2C_CMD_READ              0x100u
#define XRING_AI2C_CMD_STOP              0x200u
#define XRING_AI2C_CMD_RESTART           0x400u

#define XRING_AI2C_STAT_ACTIVITY         (1u << 0)
#define XRING_AI2C_STAT_TFNF             (1u << 1)
#define XRING_AI2C_STAT_TFE              (1u << 2)
#define XRING_AI2C_STAT_RFNE             (1u << 3)
#define XRING_AI2C_STAT_MST_ACTIVITY     (1u << 5)

#define XRING_AI2C_INTR_TX_ABRT          (1u << 6)
#define XRING_AI2C_INTR_STOP_DET         (1u << 9)

#define XRING_AI2C_DEFAULT_FS_HCNT       0x58u
#define XRING_AI2C_DEFAULT_FS_LCNT       0xA4u
#define XRING_AI2C_MAX_INFLIGHT          8u
#define XRING_AI2C_HALO_MAX_CHUNK        128u /* Matches CS35_HALO_TRANSFER_BYTES */
#define XRING_AI2C_DEFAULT_TIMEOUT_US    25000u

typedef enum {
    XRING_AI2C_OK = 0,
    XRING_AI2C_ERR_ARG = -1,
    XRING_AI2C_ERR_CRG_GATED = -2,
    XRING_AI2C_ERR_COMP_TYPE = -3,
    XRING_AI2C_ERR_BUSY = -4,
    XRING_AI2C_ERR_ENABLE = -5,
    XRING_AI2C_ERR_ABORT = -6,
    XRING_AI2C_ERR_TIMEOUT = -7,
    XRING_AI2C_ERR_RO_BLOCKED = -8,
    XRING_AI2C_ERR_ALIGN = -9
} xring_ai2c_status_t;

typedef uint32_t (*xring_ai2c_rd32_fn)(void *ctx, uint32_t offset);
typedef void (*xring_ai2c_wr32_fn)(void *ctx, uint32_t offset, uint32_t val);
typedef void (*xring_ai2c_delay_us_fn)(void *ctx, uint32_t us);

typedef struct {
    uint8_t  bus_id;          /* 0, 1, or 2 */
    uint64_t phys_base;
    uint32_t peri_crg_bit;    /* 0, 1, or 2 */
    uint32_t clk_hz;          /* 1,000,000 for I2C0/1, 400,000 for I2C2 */
    const char *label;
} xring_ai2c_bus_desc_t;

typedef struct {
    xring_ai2c_rd32_fn rd32;
    xring_ai2c_wr32_fn wr32;
    xring_ai2c_delay_us_fn delay_us;
    void *ctx;
    uint8_t bus_id;
    bool ready;
    bool ro_only;
    uint32_t fs_hcnt;
    uint32_t fs_lcnt;
    uint32_t comp_type;
    uint32_t comp_version;
    uint32_t last_abort_src;
    uint32_t timeout_us;
} xring_ai2c_bus_t;

typedef struct {
    uint32_t clkgt1_ro;
    uint32_t clkgt2_ro;
    uint32_t rst1_ro;
    uint32_t rst2_ro;
    uint8_t  ungated_mask;    /* bit i set iff I2C[i] has all 4 CRG bits == 1 */
    uint32_t comp_type[XRING_AI2C_BUS_COUNT];
    uint32_t comp_ver[XRING_AI2C_BUS_COUNT];
    uint32_t ic_con[XRING_AI2C_BUS_COUNT];
    uint32_t ic_status[XRING_AI2C_BUS_COUNT];
} xring_ai2c_ro_snapshot_t;

static inline const xring_ai2c_bus_desc_t *xring_ai2c_bus_table(void)
{
    static const xring_ai2c_bus_desc_t kBuses[XRING_AI2C_BUS_COUNT] = {
        { 0u, XRING_AI2C0_PHYS_BASE, 0u, 1000000u, "i2c0" },
        { 1u, XRING_AI2C1_PHYS_BASE, 1u, 1000000u, "i2c1" },
        { 2u, XRING_AI2C2_PHYS_BASE, 2u,  400000u, "i2c2" }
    };
    return kBuses;
}

static inline bool xring_ai2c_crg_bit_active(uint8_t bus_id,
                                             uint32_t clkgt1_ro,
                                             uint32_t clkgt2_ro,
                                             uint32_t rst1_ro,
                                             uint32_t rst2_ro)
{
    if (bus_id >= XRING_AI2C_BUS_COUNT) {
        return false;
    }
    uint32_t m = 1u << bus_id;
    return ((clkgt1_ro & m) != 0u) && ((clkgt2_ro & m) != 0u) &&
           ((rst1_ro & m) != 0u) && ((rst2_ro & m) != 0u);
}

/* Strictly read-only PERI_CRG check + conditional IC_COMP_TYPE probe (RED-3 compliant). */
static inline xring_ai2c_status_t xring_ai2c_ro_probe_bus(uint8_t bus_id,
                                                          xring_ai2c_rd32_fn crg_rd32,
                                                          void *crg_ctx,
                                                          xring_ai2c_rd32_fn i2c_rd32,
                                                          void *i2c_ctx,
                                                          xring_ai2c_ro_snapshot_t *snap)
{
    if (bus_id >= XRING_AI2C_BUS_COUNT || crg_rd32 == NULL || snap == NULL) {
        return XRING_AI2C_ERR_ARG;
    }
    snap->clkgt1_ro = crg_rd32(crg_ctx, XRING_AI2C_CRG_CLKGT1_RO);
    snap->clkgt2_ro = crg_rd32(crg_ctx, XRING_AI2C_CRG_CLKGT2_RO);
    snap->rst1_ro   = crg_rd32(crg_ctx, XRING_AI2C_CRG_RST1_RO);
    snap->rst2_ro   = crg_rd32(crg_ctx, XRING_AI2C_CRG_RST2_RO);

    if (!xring_ai2c_crg_bit_active(bus_id, snap->clkgt1_ro, snap->clkgt2_ro,
                                   snap->rst1_ro, snap->rst2_ro)) {
        snap->ungated_mask &= (uint8_t)~(1u << bus_id);
        snap->comp_type[bus_id] = 0u;
        snap->comp_ver[bus_id]  = 0u;
        snap->ic_con[bus_id]    = 0u;
        snap->ic_status[bus_id] = 0u;
        return XRING_AI2C_ERR_CRG_GATED;
    }

    snap->ungated_mask |= (uint8_t)(1u << bus_id);
    if (i2c_rd32 == NULL) {
        return XRING_AI2C_ERR_ARG;
    }
    uint32_t ctype = i2c_rd32(i2c_ctx, XRING_AI2C_REG_COMP_TYPE);
    snap->comp_type[bus_id] = ctype;
    snap->comp_ver[bus_id]  = i2c_rd32(i2c_ctx, XRING_AI2C_REG_COMP_VERSION);
    snap->ic_con[bus_id]    = i2c_rd32(i2c_ctx, XRING_AI2C_REG_CON);
    snap->ic_status[bus_id] = i2c_rd32(i2c_ctx, XRING_AI2C_REG_STATUS);
    return (ctype == XRING_AI2C_COMP_TYPE_EXPECTED) ? XRING_AI2C_OK : XRING_AI2C_ERR_COMP_TYPE;
}

static inline xring_ai2c_status_t xring_ai2c_init(xring_ai2c_bus_t *bus,
                                                  uint8_t bus_id,
                                                  xring_ai2c_rd32_fn crg_rd32,
                                                  void *crg_ctx,
                                                  xring_ai2c_rd32_fn rd32,
                                                  xring_ai2c_wr32_fn wr32,
                                                  xring_ai2c_delay_us_fn delay_us,
                                                  void *ctx,
                                                  bool ro_only)
{
    if (bus == NULL || bus_id >= XRING_AI2C_BUS_COUNT || crg_rd32 == NULL ||
        rd32 == NULL || (!ro_only && wr32 == NULL)) {
        return XRING_AI2C_ERR_ARG;
    }
    bus->rd32 = rd32;
    bus->wr32 = wr32;
    bus->delay_us = delay_us;
    bus->ctx = ctx;
    bus->bus_id = bus_id;
    bus->ready = false;
    bus->ro_only = ro_only;
    bus->last_abort_src = 0u;
    bus->timeout_us = XRING_AI2C_DEFAULT_TIMEOUT_US;

    uint32_t c1 = crg_rd32(crg_ctx, XRING_AI2C_CRG_CLKGT1_RO);
    uint32_t c2 = crg_rd32(crg_ctx, XRING_AI2C_CRG_CLKGT2_RO);
    uint32_t r1 = crg_rd32(crg_ctx, XRING_AI2C_CRG_RST1_RO);
    uint32_t r2 = crg_rd32(crg_ctx, XRING_AI2C_CRG_RST2_RO);
    if (!xring_ai2c_crg_bit_active(bus_id, c1, c2, r1, r2)) {
        return XRING_AI2C_ERR_CRG_GATED;
    }

    uint32_t ctype = rd32(ctx, XRING_AI2C_REG_COMP_TYPE);
    if (ctype != XRING_AI2C_COMP_TYPE_EXPECTED) {
        return XRING_AI2C_ERR_COMP_TYPE;
    }
    bus->comp_type = ctype;
    bus->comp_version = rd32(ctx, XRING_AI2C_REG_COMP_VERSION);
    uint32_t fsh = rd32(ctx, XRING_AI2C_REG_FS_SCL_HCNT);
    uint32_t fsl = rd32(ctx, XRING_AI2C_REG_FS_SCL_LCNT);
    bus->fs_hcnt = (fsh >= 6u && fsh <= 0xFFFFu) ? fsh : XRING_AI2C_DEFAULT_FS_HCNT;
    bus->fs_lcnt = (fsl >= 8u && fsl <= 0xFFFFu) ? fsl : XRING_AI2C_DEFAULT_FS_LCNT;
    bus->ready = true;
    return XRING_AI2C_OK;
}

static inline bool xring_ai2c_disable(xring_ai2c_bus_t *bus)
{
    for (uint32_t i = 0u; i < 100u; ++i) {
        bus->wr32(bus->ctx, XRING_AI2C_REG_ENABLE, 0u);
        if ((bus->rd32(bus->ctx, XRING_AI2C_REG_ENABLE_STATUS) & 1u) == 0u) {
            return true;
        }
        if (bus->delay_us != NULL) {
            bus->delay_us(bus->ctx, 25u);
        }
    }
    return false;
}

static inline bool xring_ai2c_enable(xring_ai2c_bus_t *bus)
{
    bus->wr32(bus->ctx, XRING_AI2C_REG_ENABLE, 1u);
    for (uint32_t i = 0u; i < 400u; ++i) {
        if ((bus->rd32(bus->ctx, XRING_AI2C_REG_ENABLE_STATUS) & 1u) != 0u) {
            return true;
        }
        if (bus->delay_us != NULL) {
            bus->delay_us(bus->ctx, 10u);
        }
    }
    return false;
}

static inline bool xring_ai2c_wait_idle(xring_ai2c_bus_t *bus)
{
    uint32_t limit = (bus->timeout_us != 0u) ? bus->timeout_us : XRING_AI2C_DEFAULT_TIMEOUT_US;
    for (uint32_t elapsed = 0u; elapsed < limit; elapsed += 10u) {
        uint32_t st = bus->rd32(bus->ctx, XRING_AI2C_REG_STATUS);
        if ((st & (XRING_AI2C_STAT_ACTIVITY | XRING_AI2C_STAT_MST_ACTIVITY)) == 0u) {
            return true;
        }
        if (bus->delay_us != NULL) {
            bus->delay_us(bus->ctx, 10u);
        }
    }
    return false;
}

static inline xring_ai2c_status_t xring_ai2c_prepare(xring_ai2c_bus_t *bus, uint8_t addr7)
{
    bus->last_abort_src = 0u;
    if (!xring_ai2c_wait_idle(bus)) {
        return XRING_AI2C_ERR_BUSY;
    }
    if (!xring_ai2c_disable(bus)) {
        return XRING_AI2C_ERR_ENABLE;
    }
    bus->wr32(bus->ctx, XRING_AI2C_REG_INTR_MASK, 0u);
    bus->wr32(bus->ctx, XRING_AI2C_REG_CON, XRING_AI2C_CON_FAST_MASTER);
    bus->wr32(bus->ctx, XRING_AI2C_REG_FS_SCL_HCNT, bus->fs_hcnt);
    bus->wr32(bus->ctx, XRING_AI2C_REG_FS_SCL_LCNT, bus->fs_lcnt);
    bus->wr32(bus->ctx, XRING_AI2C_REG_TAR, (uint32_t)(addr7 & 0x7Fu));
    (void)bus->rd32(bus->ctx, XRING_AI2C_REG_ENABLE_STATUS);
    (void)bus->rd32(bus->ctx, XRING_AI2C_REG_CLR_INTR);
    if (!xring_ai2c_enable(bus)) {
        return XRING_AI2C_ERR_ENABLE;
    }
    for (uint32_t i = 0u; i < 64u && (bus->rd32(bus->ctx, XRING_AI2C_REG_RXFLR) != 0u); ++i) {
        (void)bus->rd32(bus->ctx, XRING_AI2C_REG_DATA_CMD);
    }
    return XRING_AI2C_OK;
}

static inline void xring_ai2c_cleanup(xring_ai2c_bus_t *bus)
{
    for (uint32_t i = 0u; i < 64u && (bus->rd32(bus->ctx, XRING_AI2C_REG_RXFLR) != 0u); ++i) {
        (void)bus->rd32(bus->ctx, XRING_AI2C_REG_DATA_CMD);
    }
    (void)bus->rd32(bus->ctx, XRING_AI2C_REG_CLR_INTR);
    (void)xring_ai2c_disable(bus);
}

/*
 * Generic DW APB I2C single-transaction write-only or write-then-read transfer.
 *   - tx_len >= 1 (e.g. 4-byte BE32 reg addr, or 4-byte addr + payload bytes).
 *   - If rx_len == 0: emits tx[0..tx_len-1] with STOP on tx[tx_len-1].
 *   - If rx_len > 0: emits tx[0..tx_len-1] (no STOP), then rx_len READ cmds with
 *     RESTART on the first READ and STOP on the final READ.
 *   - Note: read transactions on I2C still write the 4-byte register address on the wire,
 *     so ro_only permits rx_len > 0 (register reads) while strictly blocking rx_len == 0 (writes).
 */
static inline xring_ai2c_status_t xring_ai2c_xfer_raw(xring_ai2c_bus_t *bus,
                                                      uint8_t addr7,
                                                      const uint8_t *tx,
                                                      size_t tx_len,
                                                      uint8_t *rx,
                                                      size_t rx_len)
{
    if (bus == NULL || !bus->ready || bus->rd32 == NULL ||
        tx == NULL || tx_len == 0u || addr7 > 0x7Fu) {
        return XRING_AI2C_ERR_ARG;
    }
    if (rx_len > 0u && rx == NULL) {
        return XRING_AI2C_ERR_ARG;
    }
    if (rx_len == 0u && bus->ro_only) {
        return XRING_AI2C_ERR_RO_BLOCKED;
    }
    if (bus->wr32 == NULL) {
        return XRING_AI2C_ERR_ARG;
    }
    if (tx_len > (4u + XRING_AI2C_HALO_MAX_CHUNK) || rx_len > XRING_AI2C_HALO_MAX_CHUNK) {
        return XRING_AI2C_ERR_ARG;
    }

    xring_ai2c_status_t pst = xring_ai2c_prepare(bus, addr7);
    if (pst != XRING_AI2C_OK) {
        return pst;
    }

    uint32_t timeout = (bus->timeout_us != 0u) ? bus->timeout_us : XRING_AI2C_DEFAULT_TIMEOUT_US;
    uint32_t budget = timeout + (uint32_t)(tx_len + rx_len) * 2000u;
    uint32_t elapsed = 0u;
    xring_ai2c_status_t st = XRING_AI2C_OK;

    /* Phase 1: emit TX bytes respecting TFNF / 16-entry FIFO bound */
    size_t tx_sent = 0u;
    while (tx_sent < tx_len) {
        uint32_t raw = bus->rd32(bus->ctx, XRING_AI2C_REG_RAW_INTR_STAT);
        if ((raw & XRING_AI2C_INTR_TX_ABRT) != 0u) {
            bus->last_abort_src = bus->rd32(bus->ctx, XRING_AI2C_REG_TX_ABRT_SRC);
            (void)bus->rd32(bus->ctx, XRING_AI2C_REG_CLR_TX_ABRT);
            st = XRING_AI2C_ERR_ABORT;
            break;
        }
        uint32_t hw_st = bus->rd32(bus->ctx, XRING_AI2C_REG_STATUS);
        if ((hw_st & XRING_AI2C_STAT_TFNF) != 0u) {
            uint32_t cmd = (uint32_t)tx[tx_sent];
            if (rx_len == 0u && (tx_sent + 1u == tx_len)) {
                cmd |= XRING_AI2C_CMD_STOP;
            }
            bus->wr32(bus->ctx, XRING_AI2C_REG_DATA_CMD, cmd);
            tx_sent++;
            continue;
        }
        if (elapsed >= budget) {
            st = XRING_AI2C_ERR_TIMEOUT;
            break;
        }
        if (bus->delay_us != NULL) {
            bus->delay_us(bus->ctx, 10u);
        }
        elapsed += 10u;
    }

    /* Phase 2: if rx_len > 0, emit READ cmds (<= 8 in flight) & drain RX FIFO */
    if (st == XRING_AI2C_OK && rx_len > 0u) {
        size_t rx_issued = 0u;
        size_t rx_got = 0u;
        while (rx_got < rx_len) {
            uint32_t raw = bus->rd32(bus->ctx, XRING_AI2C_REG_RAW_INTR_STAT);
            if ((raw & XRING_AI2C_INTR_TX_ABRT) != 0u) {
                bus->last_abort_src = bus->rd32(bus->ctx, XRING_AI2C_REG_TX_ABRT_SRC);
                (void)bus->rd32(bus->ctx, XRING_AI2C_REG_CLR_TX_ABRT);
                st = XRING_AI2C_ERR_ABORT;
                break;
            }
            while (rx_issued < rx_len && (rx_issued - rx_got) < XRING_AI2C_MAX_INFLIGHT &&
                   (bus->rd32(bus->ctx, XRING_AI2C_REG_STATUS) & XRING_AI2C_STAT_TFNF) != 0u) {
                uint32_t cmd = XRING_AI2C_CMD_READ;
                if (rx_issued == 0u) {
                    cmd |= XRING_AI2C_CMD_RESTART;
                }
                if (rx_issued + 1u == rx_len) {
                    cmd |= XRING_AI2C_CMD_STOP;
                }
                bus->wr32(bus->ctx, XRING_AI2C_REG_DATA_CMD, cmd);
                rx_issued++;
            }
            bool progressed = false;
            while (rx_got < rx_len &&
                   (bus->rd32(bus->ctx, XRING_AI2C_REG_STATUS) & XRING_AI2C_STAT_RFNE) != 0u) {
                rx[rx_got++] = (uint8_t)(bus->rd32(bus->ctx, XRING_AI2C_REG_DATA_CMD) & 0xFFu);
                progressed = true;
            }
            if (!progressed && rx_got < rx_len) {
                if (elapsed >= budget) {
                    st = XRING_AI2C_ERR_TIMEOUT;
                    break;
                }
                if (bus->delay_us != NULL) {
                    bus->delay_us(bus->ctx, 10u);
                }
                elapsed += 10u;
            }
        }
    }

    /* Phase 3: wait for STOP_DET + TFE (for writes) + MST_ACTIVITY == 0 */
    if (st == XRING_AI2C_OK) {
        bool stopped = false;
        for (uint32_t s = 0u; s < timeout; s += 10u) {
            uint32_t raw = bus->rd32(bus->ctx, XRING_AI2C_REG_RAW_INTR_STAT);
            if ((raw & XRING_AI2C_INTR_TX_ABRT) != 0u) {
                bus->last_abort_src = bus->rd32(bus->ctx, XRING_AI2C_REG_TX_ABRT_SRC);
                (void)bus->rd32(bus->ctx, XRING_AI2C_REG_CLR_TX_ABRT);
                st = XRING_AI2C_ERR_ABORT;
                break;
            }
            uint32_t hw_st = bus->rd32(bus->ctx, XRING_AI2C_REG_STATUS);
            bool tx_done = (rx_len > 0u) || ((hw_st & XRING_AI2C_STAT_TFE) != 0u);
            if ((raw & XRING_AI2C_INTR_STOP_DET) != 0u && tx_done &&
                (hw_st & XRING_AI2C_STAT_MST_ACTIVITY) == 0u) {
                stopped = true;
                break;
            }
            if (bus->delay_us != NULL) {
                bus->delay_us(bus->ctx, 10u);
            }
        }
        if (st == XRING_AI2C_OK && !stopped) {
            st = XRING_AI2C_ERR_TIMEOUT;
        }
    }

    xring_ai2c_cleanup(bus);
    return st;
}

static inline void xring_ai2c_put_be32(uint8_t out[4], uint32_t v)
{
    out[0] = (uint8_t)((v >> 24) & 0xFFu);
    out[1] = (uint8_t)((v >> 16) & 0xFFu);
    out[2] = (uint8_t)((v >> 8) & 0xFFu);
    out[3] = (uint8_t)(v & 0xFFu);
}

static inline uint32_t xring_ai2c_get_be32(const uint8_t in[4])
{
    return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) |
           ((uint32_t)in[2] << 8)  | (uint32_t)in[3];
}

static inline void xring_ai2c_put_be16(uint8_t out[2], uint16_t v)
{
    out[0] = (uint8_t)((v >> 8) & 0xFFu);
    out[1] = (uint8_t)(v & 0xFFu);
}

static inline uint16_t xring_ai2c_get_be16(const uint8_t in[2])
{
    return (uint16_t)(((uint16_t)in[0] << 8) | (uint16_t)in[1]);
}

/* CS35L43 32-bit BE register read/write */
static inline xring_ai2c_status_t xring_ai2c_read32_be(xring_ai2c_bus_t *bus,
                                                       uint8_t addr7,
                                                       uint32_t reg,
                                                       uint32_t *out_val)
{
    if (out_val == NULL) {
        return XRING_AI2C_ERR_ARG;
    }
    uint8_t tx[4], rx[4] = {0};
    xring_ai2c_put_be32(tx, reg);
    xring_ai2c_status_t st = xring_ai2c_xfer_raw(bus, addr7, tx, 4u, rx, 4u);
    if (st == XRING_AI2C_OK) {
        *out_val = xring_ai2c_get_be32(rx);
    }
    return st;
}

static inline xring_ai2c_status_t xring_ai2c_write32_be(xring_ai2c_bus_t *bus,
                                                        uint8_t addr7,
                                                        uint32_t reg,
                                                        uint32_t val)
{
    uint8_t tx[8];
    xring_ai2c_put_be32(tx, reg);
    xring_ai2c_put_be32(tx + 4u, val);
    return xring_ai2c_xfer_raw(bus, addr7, tx, 8u, NULL, 0u);
}

/* CS47L92 32-bit BE register address + 16-bit BE data read/write */
static inline xring_ai2c_status_t xring_ai2c_read16_be(xring_ai2c_bus_t *bus,
                                                       uint8_t addr7,
                                                       uint32_t reg,
                                                       uint16_t *out_val)
{
    if (out_val == NULL) {
        return XRING_AI2C_ERR_ARG;
    }
    uint8_t tx[4], rx[2] = {0};
    xring_ai2c_put_be32(tx, reg);
    xring_ai2c_status_t st = xring_ai2c_xfer_raw(bus, addr7, tx, 4u, rx, 2u);
    if (st == XRING_AI2C_OK) {
        *out_val = xring_ai2c_get_be16(rx);
    }
    return st;
}

static inline xring_ai2c_status_t xring_ai2c_write16_be(xring_ai2c_bus_t *bus,
                                                        uint8_t addr7,
                                                        uint32_t reg,
                                                        uint16_t val)
{
    uint8_t tx[6];
    xring_ai2c_put_be32(tx, reg);
    xring_ai2c_put_be16(tx + 4u, val);
    return xring_ai2c_xfer_raw(bus, addr7, tx, 6u, NULL, 0u);
}

/*
 * Halo DSP bulk chunked BE32 read/write:
 *   - Enforces 4-byte alignment on reg and nbytes.
 *   - Automatically splits large payloads (e.g. 39 KiB .wmfw / 14 KiB .bin) into
 *     <= 128-byte (CS35_HALO_TRANSFER_BYTES) bounded transactions, advancing reg += chunk.
 */
static inline xring_ai2c_status_t xring_ai2c_burst_read_be32(xring_ai2c_bus_t *bus,
                                                             uint8_t addr7,
                                                             uint32_t reg,
                                                             uint8_t *out_buf,
                                                             uint32_t nbytes,
                                                             uint32_t max_chunk)
{
    if (out_buf == NULL || nbytes == 0u) {
        return XRING_AI2C_ERR_ARG;
    }
    if ((reg & 3u) != 0u || (nbytes & 3u) != 0u) {
        return XRING_AI2C_ERR_ALIGN;
    }
    uint32_t chunk_lim = (max_chunk == 0u || max_chunk > XRING_AI2C_HALO_MAX_CHUNK)
                       ? XRING_AI2C_HALO_MAX_CHUNK : (max_chunk & ~3u);
    if (chunk_lim == 0u) {
        return XRING_AI2C_ERR_ALIGN;
    }
    uint32_t at = 0u;
    while (at < nbytes) {
        uint32_t take = nbytes - at;
        if (take > chunk_lim) {
            take = chunk_lim;
        }
        if (reg > UINT32_MAX - at) {
            return XRING_AI2C_ERR_ARG;
        }
        uint8_t tx[4];
        xring_ai2c_put_be32(tx, reg + at);
        xring_ai2c_status_t st = xring_ai2c_xfer_raw(bus, addr7, tx, 4u, out_buf + at, take);
        if (st != XRING_AI2C_OK) {
            return st;
        }
        at += take;
    }
    return XRING_AI2C_OK;
}

static inline xring_ai2c_status_t xring_ai2c_burst_write_be32(xring_ai2c_bus_t *bus,
                                                              uint8_t addr7,
                                                              uint32_t reg,
                                                              const uint8_t *data,
                                                              uint32_t nbytes,
                                                              uint32_t max_chunk)
{
    if (bus == NULL || data == NULL || nbytes == 0u) {
        return XRING_AI2C_ERR_ARG;
    }
    if (bus->ro_only) {
        return XRING_AI2C_ERR_RO_BLOCKED;
    }
    if ((reg & 3u) != 0u || (nbytes & 3u) != 0u) {
        return XRING_AI2C_ERR_ALIGN;
    }
    uint32_t chunk_lim = (max_chunk == 0u || max_chunk > XRING_AI2C_HALO_MAX_CHUNK)
                       ? XRING_AI2C_HALO_MAX_CHUNK : (max_chunk & ~3u);
    if (chunk_lim == 0u) {
        return XRING_AI2C_ERR_ALIGN;
    }
    uint8_t tx[4u + XRING_AI2C_HALO_MAX_CHUNK];
    uint32_t at = 0u;
    while (at < nbytes) {
        uint32_t take = nbytes - at;
        if (take > chunk_lim) {
            take = chunk_lim;
        }
        if (reg > UINT32_MAX - at) {
            return XRING_AI2C_ERR_ARG;
        }
        xring_ai2c_put_be32(tx, reg + at);
        for (uint32_t i = 0u; i < take; ++i) {
            tx[4u + i] = data[at + i];
        }
        xring_ai2c_status_t st = xring_ai2c_xfer_raw(bus, addr7, tx, 4u + take, NULL, 0u);
        if (st != XRING_AI2C_OK) {
            return st;
        }
        at += take;
    }
    return XRING_AI2C_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_AUDIO_I2C_BE32_CORE_H */
