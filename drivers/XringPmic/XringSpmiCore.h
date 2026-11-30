/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringSpmiCore.h — Pure C11 XRING O1 SPMI Channel 1 (Non-Secure) Read-Only Core
 *
 * Verified verbatim against references/violin-v-oss:
 *   - platform/O1/spmi_per.h (BURST0_DATA0=0x0180, BURST0_ENTRY=0x0190,
 *     BURST1_DATA0=0x01A0, BURST1_ENTRY=0x01B0)
 *   - xring-modules/drivers/spmi/xr-spmi-controller.c (lines 24-182)
 *   - xring-modules/drivers/pmic/xr-pmic-spmi.c (SPMI_SEC_REG_MIN = 0x2000)
 *
 * Hard Security Fences:
 *   1. Exclusively uses Channel 1 (0x01A0..0x01B0). NEVER touches Channel 0 (0x0180..0x0190).
 *   2. Exclusively permits read-only Extended Register Read Long (0x38) on non-secure
 *      addresses strictly < 0x2000 (addr + bc <= 0x2000).
 */
#ifndef XRING_SPMI_CORE_H
#define XRING_SPMI_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_SPMI_CH_AP_NS             1u
#define XRING_SPMI_CH_STRIDE            0x20u
#define XRING_SPMI_BURST0_DATA0         0x0180u
#define XRING_SPMI_BURST0_ENTRY         0x0190u
#define XRING_SPMI_CH1_DATA0            (XRING_SPMI_BURST0_DATA0 + XRING_SPMI_CH_STRIDE) /* 0x01A0 */
#define XRING_SPMI_CH1_CMD              (XRING_SPMI_BURST0_ENTRY + XRING_SPMI_CH_STRIDE) /* 0x01B0 */

#define XRING_SPMI_CMD_EN               (1u << 31)
#define XRING_SPMI_TRANS_FAIL           (1u << 30)
#define XRING_SPMI_TRANS_DONE           (1u << 29)
#define XRING_SPMI_SLAVEID_SHIFT        24u
#define XRING_SPMI_SLAVEADDR_SHIFT      8u
#define XRING_SPMI_OPC_EXT_READL        0x38u /* MIPI SPMI Extended Register Read Long */

#define XRING_SPMI_USID_MPMIC           0x0Fu
#define XRING_SPMI_NS_ADDR_LIMIT        0x2000u /* SPMI_SEC_REG_MIN in xr-pmic-spmi.c */
#define XRING_SPMI_MAX_BYTES            16u
#define XRING_SPMI_POLL_STEP_US         5u
#define XRING_SPMI_POLL_MAX_ITERS       200u /* 1000 us total, matching xr-spmi-controller.c */

typedef enum {
    XRING_SPMI_OK = 0,
    XRING_SPMI_ERR_ARG = -1,
    XRING_SPMI_ERR_SECURITY_FENCE = -2,
    XRING_SPMI_ERR_IO = -3,
    XRING_SPMI_ERR_TIMEOUT = -4
} xring_spmi_status_t;

typedef uint32_t (*xring_spmi_rd32_fn)(void *ctx, uint32_t offset);
typedef void (*xring_spmi_wr32_fn)(void *ctx, uint32_t offset, uint32_t value);
typedef void (*xring_spmi_delay_us_fn)(void *ctx, uint32_t us);

static inline bool
xring_spmi_addr_is_ns_safe(uint16_t addr, size_t bc)
{
    if (bc == 0u || bc > XRING_SPMI_MAX_BYTES) {
        return false;
    }
    return ((uint32_t)addr + (uint32_t)bc) <= XRING_SPMI_NS_ADDR_LIMIT;
}

static inline xring_spmi_status_t
xring_spmi_encode_ext_readl(uint8_t usid, uint16_t addr, size_t bc, uint32_t *out_cmd)
{
    if (out_cmd == NULL || usid > 0x0Fu || bc == 0u || bc > XRING_SPMI_MAX_BYTES) {
        return XRING_SPMI_ERR_ARG;
    }
    if (!xring_spmi_addr_is_ns_safe(addr, bc)) {
        return XRING_SPMI_ERR_SECURITY_FENCE;
    }
    uint8_t op_code = (uint8_t)(XRING_SPMI_OPC_EXT_READL | ((uint8_t)(bc - 1u) & 0x0Fu));
    *out_cmd = XRING_SPMI_CMD_EN
             | (((uint32_t)usid & 0x0Fu) << XRING_SPMI_SLAVEID_SHIFT)
             | (((uint32_t)addr & 0xFFFFu) << XRING_SPMI_SLAVEADDR_SHIFT)
             | (uint32_t)op_code;
    return XRING_SPMI_OK;
}

static inline void
xring_spmi_unpack_rdata(const uint32_t words[4], uint8_t *out_buf, size_t bc)
{
    for (size_t i = 0u; i < bc && i < XRING_SPMI_MAX_BYTES; ++i) {
        out_buf[i] = (uint8_t)((words[i >> 2] >> ((i & 3u) * 8u)) & 0xFFu);
    }
}

/*
 * Execute a read-only Extended Register Read Long transaction on non-secure Channel 1.
 * Follows the exact double-read TRANS_DONE handshake from xr-spmi-controller.c:89-106.
 */
static inline xring_spmi_status_t
xring_spmi_ch1_read_extl(xring_spmi_rd32_fn rd32,
                         xring_spmi_wr32_fn wr32,
                         xring_spmi_delay_us_fn delay_us,
                         void *ctx,
                         uint8_t usid,
                         uint16_t addr,
                         uint8_t *out_buf,
                         size_t bc)
{
    if (rd32 == NULL || wr32 == NULL || out_buf == NULL) {
        return XRING_SPMI_ERR_ARG;
    }
    uint32_t cmd = 0u;
    xring_spmi_status_t st = xring_spmi_encode_ext_readl(usid, addr, bc, &cmd);
    if (st != XRING_SPMI_OK) {
        return st;
    }

    wr32(ctx, XRING_SPMI_CH1_CMD, cmd);

    bool done_ok = false;
    for (uint32_t iter = 0u; iter < XRING_SPMI_POLL_MAX_ITERS; ++iter) {
        uint32_t status = rd32(ctx, XRING_SPMI_CH1_CMD);
        bool fail = (status & XRING_SPMI_TRANS_FAIL) != 0u;
        bool done = (status & XRING_SPMI_TRANS_DONE) != 0u;

        if (!fail && !done) {
            if (delay_us != NULL) {
                delay_us(ctx, XRING_SPMI_POLL_STEP_US);
            }
            continue;
        }
        if (!fail && done) {
            uint32_t status2 = rd32(ctx, XRING_SPMI_CH1_CMD);
            bool fail2 = (status2 & XRING_SPMI_TRANS_FAIL) != 0u;
            bool done2 = (status2 & XRING_SPMI_TRANS_DONE) != 0u;
            if (!fail2 && !done2) {
                done_ok = true;
                break;
            }
            if (fail2 && !done2) {
                return XRING_SPMI_ERR_IO;
            }
            continue;
        }
        if (fail && !done) {
            (void)rd32(ctx, XRING_SPMI_CH1_CMD);
        }
        return XRING_SPMI_ERR_IO;
    }

    if (!done_ok) {
        return XRING_SPMI_ERR_TIMEOUT;
    }

    uint32_t words[4] = { 0u, 0u, 0u, 0u };
    size_t nwords = (bc + 3u) >> 2;
    for (size_t w = 0u; w < nwords && w < 4u; ++w) {
        words[w] = rd32(ctx, XRING_SPMI_CH1_DATA0 + (uint32_t)(w * 4u));
    }
    xring_spmi_unpack_rdata(words, out_buf, bc);
    return XRING_SPMI_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_SPMI_CORE_H */
