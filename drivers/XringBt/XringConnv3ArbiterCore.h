/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringConnv3ArbiterCore.h — Clean-Room Pure C11 Freestanding Shared-Chip
 * Power & Reset Arbiter for MT6639 Combo Wi-Fi 7 (PCIe1) + Bluetooth (dwuart3)
 * on Xiaomi Pad 7S Pro (violin / O81A / XRING O1).
 *
 * Zero libc dependencies: uses <stdbool.h>, <stddef.h>, <stdint.h> only.
 * Compatible with C11 (-ffreestanding -nostdlib, ASan/UBSan) and XNU C++23.
 *
 * HARD RED LINE INVARIANTS:
 *   1. PAD_GPIO_115 (dw_gpio4 bit 2, EP_PMIC_EN) is physically shared between
 *      PCIe1 MT6639 Wi-Fi 7 and MT6639 Bluetooth. PAD_GPIO_114 (dw_gpio4 bit 1,
 *      BT_RST) shares dw_gpio4's RMW DDR register (+0x04) with PAD_GPIO_113
 *      (WF_RST, bit 0) and PAD_GPIO_115 (bit 2).
 *   2. Whenever Wi-Fi is BRINGING_UP or ACTIVE (ref_mask & XR_CONNV3_CLIENT_WIFI):
 *      - BT attach, detach, reset, and fault handling MUST produce ZERO writes
 *        to PAD_GPIO_113, PAD_GPIO_114, PAD_GPIO_115, or clk_32k_o2.
 *      - Whole-chip and subsystem BT resets are strictly denied.
 *   3. Standalone power-up (0 -> 1) and power-down (1 -> 0) occur ONLY when the
 *      other radio holds zero references and is strictly OFF.
 *   4. QEMU mode (is_qemu=true) and fault-latched state fail closed with ZERO
 *      hardware callback invocations.
 */

#ifndef XRING_CONNV3_ARBITER_CORE_H
#define XRING_CONNV3_ARBITER_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. O81A Connectivity GPIO Bank & Pin Constants (running-fdt.dts)
 *
 * Note: gpio2@E000C100 has only 17 pins (GPIO_064..080), so dw_gpio4@EC128080
 * maps PAD_GPIO_113..144 to bits 0..31. Always address by physical bank + bit.
 * ============================================================================ */

#define XR_CONNV3_GPIO_PAGE_PA          0xEC128000ULL
#define XR_CONNV3_GPIO4_PA              0xEC128080ULL
#define XR_CONNV3_GPIO4_PAGE_OFF        0x0080u
#define XR_CONNV3_GPIO1_PA              0xE000C080ULL
#define XR_CONNV3_GPIO0_PA              0xE000C000ULL

#define XR_GPIO4_BIT_WF_RST             0u   /* PAD_GPIO_113 */
#define XR_GPIO4_BIT_BT_RST             1u   /* PAD_GPIO_114 */
#define XR_GPIO4_BIT_EP_PMIC_EN         2u   /* PAD_GPIO_115 */
#define XR_GPIO1_BIT_BT_WAKE_HOST       5u   /* PAD_GPIO_037 (active low) */
#define XR_GPIO0_BIT_PMIC_FAULTB        3u   /* PAD_GPIO_003 (falling IRQ) */

#define XR_PAD_GPIO_WF_RST              113u
#define XR_PAD_GPIO_BT_RST              114u
#define XR_PAD_GPIO_EP_PMIC_EN          115u
#define XR_PAD_GPIO_BT_WAKE             37u
#define XR_PAD_GPIO_PMIC_FAULTB         3u

#define XR_GPIO_REG_DDR                 0x04u
#define XR_GPIO_REG_DR0                 0x08u
#define XR_GPIO_REG_DR1                 0x0Cu
#define XR_GPIO_REG_EXT_PORTA           0x50u
#define XR_GPIO_REG_VER_ID              0x6Cu
#define XR_GPIO_VER_215A                0x3231352Au
#define XR_GPIO_VER_214A                0x3231342Au

#define XR_CONNV3_PMIC_EN_SETTLE_US     5000u
#define XR_CONNV3_BT_RST_SETTLE_US      100000u
#define XR_CONNV3_BT_RST_PULSE_US       20000u

/* ============================================================================
 * 2. Client Bitmask, Wi-Fi State, Status Codes & Hardware Ops
 * ============================================================================ */

#define XR_CONNV3_CLIENT_NONE           0u
#define XR_CONNV3_CLIENT_WIFI           (1u << 0u)
#define XR_CONNV3_CLIENT_BT             (1u << 1u)

typedef enum XrConnv3WifiState {
    XR_CONNV3_WIFI_OFF          = 0u,
    XR_CONNV3_WIFI_BRINGING_UP  = 1u,
    XR_CONNV3_WIFI_ACTIVE       = 2u
} XrConnv3WifiState;

typedef enum XrConnv3Status {
    XR_CONNV3_OK                         =  0,
    XR_CONNV3_ERR_ARG                    = -1,
    XR_CONNV3_ERR_QEMU_BYPASS            = -2,
    XR_CONNV3_ERR_FAULT_LATCHED          = -3,
    XR_CONNV3_ERR_WIFI_BRINGUP_BUSY      = -4,
    XR_CONNV3_ERR_RESET_DENIED_WIFI_ACTIVE = -5,
    XR_CONNV3_ERR_HW_OP_FAILED           = -6,
    XR_CONNV3_ERR_PMIC_NOT_HIGH          = -7,
    XR_CONNV3_ERR_ALREADY_RELEASED       = -8
} XrConnv3Status;

typedef struct XrConnv3HwOps {
    void *ctx;
    bool (*gpio_set_output)(void *ctx, uint16_t pad_gpio, bool high);
    bool (*gpio_set_input_pd)(void *ctx, uint16_t pad_gpio);
    bool (*gpio_read_pin)(void *ctx, uint16_t pad_gpio, uint32_t *out_val);
    int  (*clk32k_set)(void *ctx, bool enable);
    void (*delay_us)(void *ctx, uint32_t us);
    bool (*query_wifi_state)(void *ctx, XrConnv3WifiState *out_state);
} XrConnv3HwOps;

typedef struct XrConnv3Arbiter {
    uint32_t          ref_mask;
    uint32_t          ref_count;
    XrConnv3WifiState wifi_state;
    bool              is_qemu;
    bool              fault_latched;
    int32_t           fault_code;

    /* Shadow electrical state */
    bool              pmic_en_high;
    bool              bt_rst_high;
    bool              wf_rst_high;
    bool              clk32k_on;
    bool              bt_rst_observed_low_under_wifi;

    /* Audit & invariant counters */
    uint32_t          gpio113_writes;
    uint32_t          gpio114_writes;
    uint32_t          gpio115_writes;
    uint32_t          clk32k_writes;
    uint32_t          bt_attach_count;
    uint32_t          bt_detach_count;
    uint32_t          denied_while_wifi_active;
    uint32_t          denied_while_wifi_bringup;
    uint32_t          fault_trips;
} XrConnv3Arbiter;

/* ============================================================================
 * 3. Pure Helpers (Freestanding Zero, Popcount, Hiword-Masked DR0/DR1 Encoder)
 * ============================================================================ */

static inline void xr_connv3_memzero(void *dst, size_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    if (!d) {
        return;
    }
    for (size_t i = 0u; i < n; ++i) {
        d[i] = 0u;
    }
}

static inline uint32_t xr_connv3_popcount_clients(uint32_t mask)
{
    uint32_t cnt = 0u;
    if ((mask & XR_CONNV3_CLIENT_WIFI) != 0u) cnt++;
    if ((mask & XR_CONNV3_CLIENT_BT) != 0u)   cnt++;
    return cnt;
}

/*
 * Encode XRING O1 custom DW APB GPIO DR0 (+0x08) / DR1 (+0x0C) hiword-masked
 * atomic single-bit write: bits [31:16] = write enable mask, bits [15:0] = data.
 */
static inline bool xr_connv3_encode_dw_gpio_dr(uint32_t bank_bit,
                                               bool high,
                                               uint32_t *out_reg_off,
                                               uint32_t *out_val)
{
    if (bank_bit >= 32u || !out_reg_off || !out_val) {
        return false;
    }
    uint32_t sub = bank_bit & 15u;
    *out_reg_off = (bank_bit < 16u) ? XR_GPIO_REG_DR0 : XR_GPIO_REG_DR1;
    *out_val = (1u << (sub + 16u)) | (high ? (1u << sub) : 0u);
    return true;
}

static inline bool xr_connv3_wifi_guards_active(const XrConnv3Arbiter *arb)
{
    if (!arb) {
        return true;
    }
    return (arb->wifi_state != XR_CONNV3_WIFI_OFF) ||
           ((arb->ref_mask & XR_CONNV3_CLIENT_WIFI) != 0u);
}

/* PCIe1 Wi-Fi 7 (`XringPcie.cpp`) live telemetry constants */
#define XR_CONNV3_PCIE1_MT6639_VID_DID  0x663914C3u
#define XR_CONNV3_PCIE1_STAGE_READY     7u
#define XR_CONNV3_PCIE1_QEMU_STANDBY    0x00FF0000u
#define XR_CONNV3_PCIE1_STAGE_QEMU      0xFFu

/*
 * Classify live PCIe1 Wi-Fi 7 bring-up/active state from `xring_pcie1_stats[0..1]`,
 * boot-arg `xring-pcie`, QEMU mode, and optional read-only dw_gpio4 EXT_PORTA sample.
 *
 * Critical co-existence invariant:
 *   When `xring-pcie=1` is present in boot-args on real silicon, `pcieBringUpThread`
 *   sleeps 3.5s and then toggles GPIO_115/113 BEFORE calling `publishStats()` (so
 *   `s0 == 0` throughout that entire window). Treat `pcie_boot_enabled && !is_qemu
 *   && s0 == 0` as XR_CONNV3_WIFI_BRINGING_UP (fail-closed BUSY, ZERO GPIO writes).
 *   Conversely, `s0 == 0x00FF0000` (stage 0xFF) is QEMU standby and is NEVER active.
 */
static inline XrConnv3WifiState xr_connv3_classify_pcie1_wifi_state(
    bool pcie_boot_enabled,
    bool is_qemu,
    uint32_t s0,
    uint32_t s1,
    bool hw_gpio_sampled,
    bool hw_wf_rst_high,
    bool hw_pmic_en_high,
    XrConnv3WifiState latched_state)
{
    uint32_t stage = (s0 >> 16u) & 0xFFFFu;

    if (is_qemu || s0 == XR_CONNV3_PCIE1_QEMU_STANDBY || stage == XR_CONNV3_PCIE1_STAGE_QEMU) {
        return XR_CONNV3_WIFI_OFF;
    }
    if (stage == XR_CONNV3_PCIE1_STAGE_READY && s1 == XR_CONNV3_PCIE1_MT6639_VID_DID) {
        return XR_CONNV3_WIFI_ACTIVE;
    }
    if (pcie_boot_enabled && s0 == 0u) {
        return XR_CONNV3_WIFI_BRINGING_UP;
    }
    if (stage >= 1u && stage < XR_CONNV3_PCIE1_STAGE_READY) {
        return XR_CONNV3_WIFI_BRINGING_UP;
    }
    if (hw_gpio_sampled && hw_wf_rst_high && hw_pmic_en_high) {
        return XR_CONNV3_WIFI_ACTIVE;
    }
    if (stage == 0u && (s0 & 0xFFFFu) != 0u) {
        /* Explicit early-abort error published by pcieBringUpThread (e.g. mapAllWindows fail) */
        return XR_CONNV3_WIFI_OFF;
    }
    return latched_state;
}

/* ============================================================================
 * 4. Lifecycle, Wi-Fi Synchronization & Reference-Counted BT Arbitration
 * ============================================================================ */

static inline void xr_connv3_init(XrConnv3Arbiter *arb, bool is_qemu)
{
    if (!arb) {
        return;
    }
    xr_connv3_memzero(arb, sizeof(*arb));
    arb->is_qemu = is_qemu;
    arb->wifi_state = XR_CONNV3_WIFI_OFF;
}

static inline void xr_connv3_sync_external_wifi(XrConnv3Arbiter *arb,
                                                XrConnv3WifiState state)
{
    if (!arb) {
        return;
    }
    arb->wifi_state = state;
    if (state == XR_CONNV3_WIFI_ACTIVE) {
        arb->ref_mask |= XR_CONNV3_CLIENT_WIFI;
        arb->pmic_en_high = true;
        arb->wf_rst_high = true;
        arb->clk32k_on = true;
    } else if (state == XR_CONNV3_WIFI_OFF) {
        arb->ref_mask &= ~XR_CONNV3_CLIENT_WIFI;
    }
    arb->ref_count = xr_connv3_popcount_clients(arb->ref_mask);
}

static inline void xr_connv3_poll_live_wifi(XrConnv3Arbiter *arb,
                                            const XrConnv3HwOps *ops)
{
    XrConnv3WifiState live = XR_CONNV3_WIFI_OFF;
    if (!arb || !ops || !ops->query_wifi_state) {
        return;
    }
    if (ops->query_wifi_state(ops->ctx, &live)) {
        xr_connv3_sync_external_wifi(arb, live);
    }
}

static inline XrConnv3Status xr_connv3_wifi_begin_bringup(XrConnv3Arbiter *arb)
{
    if (!arb) {
        return XR_CONNV3_ERR_ARG;
    }
    if (arb->is_qemu) {
        return XR_CONNV3_ERR_QEMU_BYPASS;
    }
    if (arb->fault_latched) {
        return XR_CONNV3_ERR_FAULT_LATCHED;
    }
    arb->wifi_state = XR_CONNV3_WIFI_BRINGING_UP;
    return XR_CONNV3_OK;
}

static inline XrConnv3Status xr_connv3_wifi_finish_bringup(XrConnv3Arbiter *arb,
                                                           bool success)
{
    if (!arb) {
        return XR_CONNV3_ERR_ARG;
    }
    if (success) {
        xr_connv3_sync_external_wifi(arb, XR_CONNV3_WIFI_ACTIVE);
    } else {
        xr_connv3_sync_external_wifi(arb, XR_CONNV3_WIFI_OFF);
    }
    return XR_CONNV3_OK;
}

static inline XrConnv3Status xr_connv3_wifi_release(XrConnv3Arbiter *arb,
                                                    const XrConnv3HwOps *ops)
{
    if (!arb) {
        return XR_CONNV3_ERR_ARG;
    }
    if (arb->is_qemu) {
        return XR_CONNV3_ERR_QEMU_BYPASS;
    }
    if ((arb->ref_mask & XR_CONNV3_CLIENT_WIFI) == 0u &&
        arb->wifi_state == XR_CONNV3_WIFI_OFF) {
        return XR_CONNV3_ERR_ALREADY_RELEASED;
    }

    arb->ref_mask &= ~XR_CONNV3_CLIENT_WIFI;
    arb->wifi_state = XR_CONNV3_WIFI_OFF;
    arb->ref_count = xr_connv3_popcount_clients(arb->ref_mask);

    /* Only drop shared power/clock when the LAST client (ref_count == 0) exits */
    if (arb->ref_count == 0u && ops) {
        if (ops->clk32k_set && arb->clk32k_on) {
            (void)ops->clk32k_set(ops->ctx, false);
            arb->clk32k_writes++;
            arb->clk32k_on = false;
        }
        if (ops->gpio_set_input_pd && arb->bt_rst_high) {
            (void)ops->gpio_set_input_pd(ops->ctx, XR_PAD_GPIO_BT_RST);
            arb->gpio114_writes++;
            arb->bt_rst_high = false;
        }
        if (ops->gpio_set_output && arb->pmic_en_high) {
            (void)ops->gpio_set_output(ops->ctx, XR_PAD_GPIO_EP_PMIC_EN, false);
            arb->gpio115_writes++;
            arb->pmic_en_high = false;
        }
    }
    return XR_CONNV3_OK;
}

static inline void xr_connv3_trip_fault(XrConnv3Arbiter *arb, int32_t code)
{
    if (!arb) {
        return;
    }
    /* Never drop shared rails on fault (protects active Wi-Fi unconditionally). */
    arb->fault_latched = true;
    arb->fault_code = code;
    arb->fault_trips++;
}

static inline void xr_connv3_clear_fault(XrConnv3Arbiter *arb)
{
    if (!arb) {
        return;
    }
    arb->fault_latched = false;
    arb->fault_code = 0;
}

/*
 * Acquire MT6639 combo resources for Bluetooth.
 * - Wi-Fi BRINGING_UP -> immediate deny (BUSY), ZERO GPIO writes.
 * - Wi-Fi ACTIVE      -> ref_count 1->2, read-only PMIC_EN verification,
 *                        ZERO writes to GPIO_113/114/115 or clk_32k_o2!
 * - Wi-Fi OFF (0->1)  -> standalone power-up: PMIC_EN(115) -> 5ms ->
 *                        BT_RST(114) -> 100ms -> clk_32k_o2.
 */
static inline XrConnv3Status xr_connv3_bt_acquire(XrConnv3Arbiter *arb,
                                                  const XrConnv3HwOps *ops)
{
    if (!arb) {
        return XR_CONNV3_ERR_ARG;
    }
    if (arb->is_qemu) {
        return XR_CONNV3_ERR_QEMU_BYPASS;
    }
    if (arb->fault_latched) {
        return XR_CONNV3_ERR_FAULT_LATCHED;
    }

    xr_connv3_poll_live_wifi(arb, ops);

    if (arb->wifi_state == XR_CONNV3_WIFI_BRINGING_UP) {
        arb->denied_while_wifi_bringup++;
        return XR_CONNV3_ERR_WIFI_BRINGUP_BUSY;
    }

    /* Idempotent when BT already holds a reference */
    if ((arb->ref_mask & XR_CONNV3_CLIENT_BT) != 0u) {
        return XR_CONNV3_OK;
    }

    /* HARD RED LINE: Wi-Fi is active -> ZERO writes to GPIO 113/114/115 or clk32k */
    if (xr_connv3_wifi_guards_active(arb)) {
        if (ops && ops->gpio_read_pin) {
            uint32_t pmic_val = 0u;
            uint32_t btrst_val = 0u;
            if (!ops->gpio_read_pin(ops->ctx, XR_PAD_GPIO_EP_PMIC_EN, &pmic_val) ||
                pmic_val == 0u) {
                return XR_CONNV3_ERR_PMIC_NOT_HIGH;
            }
            arb->pmic_en_high = true;
            if (ops->gpio_read_pin(ops->ctx, XR_PAD_GPIO_BT_RST, &btrst_val)) {
                arb->bt_rst_high = (btrst_val != 0u);
                arb->bt_rst_observed_low_under_wifi = (btrst_val == 0u);
            }
        }
        arb->ref_mask |= XR_CONNV3_CLIENT_BT;
        arb->ref_count = xr_connv3_popcount_clients(arb->ref_mask);
        arb->bt_attach_count++;
        return XR_CONNV3_OK;
    }

    /* Standalone 0 -> 1 bring-up (Wi-Fi strictly OFF, ref_count == 0) */
    if (!ops || !ops->gpio_set_output) {
        return XR_CONNV3_ERR_ARG;
    }

    if (!ops->gpio_set_output(ops->ctx, XR_PAD_GPIO_EP_PMIC_EN, true)) {
        xr_connv3_trip_fault(arb, XR_CONNV3_ERR_HW_OP_FAILED);
        return XR_CONNV3_ERR_HW_OP_FAILED;
    }
    arb->gpio115_writes++;
    arb->pmic_en_high = true;
    if (ops->delay_us) {
        ops->delay_us(ops->ctx, XR_CONNV3_PMIC_EN_SETTLE_US);
    }

    if (!ops->gpio_set_output(ops->ctx, XR_PAD_GPIO_BT_RST, true)) {
        (void)ops->gpio_set_output(ops->ctx, XR_PAD_GPIO_EP_PMIC_EN, false);
        arb->gpio115_writes++;
        arb->pmic_en_high = false;
        xr_connv3_trip_fault(arb, XR_CONNV3_ERR_HW_OP_FAILED);
        return XR_CONNV3_ERR_HW_OP_FAILED;
    }
    arb->gpio114_writes++;
    arb->bt_rst_high = true;
    if (ops->delay_us) {
        ops->delay_us(ops->ctx, XR_CONNV3_BT_RST_SETTLE_US);
    }

    if (ops->clk32k_set) {
        if (ops->clk32k_set(ops->ctx, true) != 0) {
            if (ops->gpio_set_input_pd) {
                (void)ops->gpio_set_input_pd(ops->ctx, XR_PAD_GPIO_BT_RST);
            } else {
                (void)ops->gpio_set_output(ops->ctx, XR_PAD_GPIO_BT_RST, false);
            }
            arb->gpio114_writes++;
            arb->bt_rst_high = false;
            (void)ops->gpio_set_output(ops->ctx, XR_PAD_GPIO_EP_PMIC_EN, false);
            arb->gpio115_writes++;
            arb->pmic_en_high = false;
            xr_connv3_trip_fault(arb, XR_CONNV3_ERR_HW_OP_FAILED);
            return XR_CONNV3_ERR_HW_OP_FAILED;
        }
        arb->clk32k_writes++;
        arb->clk32k_on = true;
    }

    arb->ref_mask |= XR_CONNV3_CLIENT_BT;
    arb->ref_count = xr_connv3_popcount_clients(arb->ref_mask);
    arb->bt_attach_count++;
    return XR_CONNV3_OK;
}

/*
 * Release Bluetooth's reference.
 * - If Wi-Fi is active or bringing up: ZERO writes to GPIO 113/114/115 or clk32k!
 * - If Wi-Fi is OFF (last ref 1 -> 0): cleanly drops clk32k, BT_RST(114), PMIC_EN(115).
 */
static inline XrConnv3Status xr_connv3_bt_release(XrConnv3Arbiter *arb,
                                                  const XrConnv3HwOps *ops)
{
    if (!arb) {
        return XR_CONNV3_ERR_ARG;
    }
    if (arb->is_qemu) {
        return XR_CONNV3_ERR_QEMU_BYPASS;
    }
    if ((arb->ref_mask & XR_CONNV3_CLIENT_BT) == 0u) {
        return XR_CONNV3_ERR_ALREADY_RELEASED;
    }

    xr_connv3_poll_live_wifi(arb, ops);

    arb->ref_mask &= ~XR_CONNV3_CLIENT_BT;
    arb->ref_count = xr_connv3_popcount_clients(arb->ref_mask);
    arb->bt_detach_count++;

    /* HARD RED LINE: Wi-Fi still holds or is acquiring the chip -> ZERO GPIO writes */
    if (xr_connv3_wifi_guards_active(arb)) {
        return XR_CONNV3_OK;
    }

    /* Standalone last-client 1 -> 0 teardown */
    if (ops) {
        if (ops->clk32k_set && arb->clk32k_on) {
            (void)ops->clk32k_set(ops->ctx, false);
            arb->clk32k_writes++;
            arb->clk32k_on = false;
        }
        if (arb->bt_rst_high) {
            if (ops->gpio_set_input_pd) {
                (void)ops->gpio_set_input_pd(ops->ctx, XR_PAD_GPIO_BT_RST);
            } else if (ops->gpio_set_output) {
                (void)ops->gpio_set_output(ops->ctx, XR_PAD_GPIO_BT_RST, false);
            }
            arb->gpio114_writes++;
            arb->bt_rst_high = false;
        }
        if (ops->gpio_set_output && arb->pmic_en_high) {
            (void)ops->gpio_set_output(ops->ctx, XR_PAD_GPIO_EP_PMIC_EN, false);
            arb->gpio115_writes++;
            arb->pmic_en_high = false;
        }
    }
    return XR_CONNV3_OK;
}

/*
 * Arbitrate BT reset requests (both L0.5 subsys reset and L0 whole-chip reset).
 * HARD RED LINE: Always denied when Wi-Fi is active or bringing up (ZERO GPIO writes).
 */
static inline XrConnv3Status xr_connv3_request_bt_reset(XrConnv3Arbiter *arb,
                                                        const XrConnv3HwOps *ops,
                                                        bool is_whole_chip_reset)
{
    if (!arb) {
        return XR_CONNV3_ERR_ARG;
    }
    if (arb->is_qemu) {
        return XR_CONNV3_ERR_QEMU_BYPASS;
    }
    if (arb->fault_latched) {
        return XR_CONNV3_ERR_FAULT_LATCHED;
    }

    xr_connv3_poll_live_wifi(arb, ops);

    if (arb->wifi_state == XR_CONNV3_WIFI_BRINGING_UP) {
        arb->denied_while_wifi_bringup++;
        return XR_CONNV3_ERR_WIFI_BRINGUP_BUSY;
    }
    if (xr_connv3_wifi_guards_active(arb)) {
        arb->denied_while_wifi_active++;
        return XR_CONNV3_ERR_RESET_DENIED_WIFI_ACTIVE;
    }

    if (!ops || !ops->gpio_set_output) {
        return XR_CONNV3_ERR_ARG;
    }

    /* Wi-Fi is OFF: safe standalone reset pulse */
    if (is_whole_chip_reset) {
        if (!ops->gpio_set_output(ops->ctx, XR_PAD_GPIO_EP_PMIC_EN, false)) {
            return XR_CONNV3_ERR_HW_OP_FAILED;
        }
        arb->gpio115_writes++;
        arb->pmic_en_high = false;
        if (ops->delay_us) {
            ops->delay_us(ops->ctx, XR_CONNV3_BT_RST_PULSE_US);
        }
        if (!ops->gpio_set_output(ops->ctx, XR_PAD_GPIO_EP_PMIC_EN, true)) {
            return XR_CONNV3_ERR_HW_OP_FAILED;
        }
        arb->gpio115_writes++;
        arb->pmic_en_high = true;
        if (ops->delay_us) {
            ops->delay_us(ops->ctx, XR_CONNV3_PMIC_EN_SETTLE_US);
        }
    }

    if (!ops->gpio_set_output(ops->ctx, XR_PAD_GPIO_BT_RST, false)) {
        return XR_CONNV3_ERR_HW_OP_FAILED;
    }
    arb->gpio114_writes++;
    arb->bt_rst_high = false;
    if (ops->delay_us) {
        ops->delay_us(ops->ctx, XR_CONNV3_BT_RST_PULSE_US);
    }
    if (!ops->gpio_set_output(ops->ctx, XR_PAD_GPIO_BT_RST, true)) {
        return XR_CONNV3_ERR_HW_OP_FAILED;
    }
    arb->gpio114_writes++;
    arb->bt_rst_high = true;
    if (ops->delay_us) {
        ops->delay_us(ops->ctx, XR_CONNV3_BT_RST_SETTLE_US);
    }
    return XR_CONNV3_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_CONNV3_ARBITER_CORE_H */
