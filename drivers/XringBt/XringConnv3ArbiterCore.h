#ifndef XRING_CONNV3_ARBITER_CORE_V2_H
#define XRING_CONNV3_ARBITER_CORE_V2_H

/*
 * XringConnv3ArbiterCore.h (bt@2.3) — Clean-room MT6639 Combo Wi-Fi 7 / BT
 * Power & Reset Coexistence Arbiter for XRING O1 (violin / O81A).
 *
 * bt@2.3 Silicon Upgrades (building on bt@2.2 verified dw_gpio4 DR0/DDR fixes):
 *   - Added guarded dw_gpio3 (0xEC128000, same page as dw_gpio4) helper for
 *     PAD_GPIO_084 (BT_FIND_MY_PHONE / PowerOffBLE exit pulse, bit 3 ONLY,
 *     matching franklin1_o81a_pad_bt_overlay.dtsi & btmtk_proj_sp.c:L1634-1637).
 *   - Explicit 50 ms driven-LOW BT_RST reset hold (SUBSYS_RESET_GPIO_DELAY_TIME)
 *     when force_clean_reset_pulse=true (even if GPIO_114 started as input-PD),
 *     followed by 150 ms BGF ROM boot settle & physical EXT_PORTA readback.
 *   - Added read-only LPIS dw_gpio0/dw_gpio1 (0xE000C000) base constants for
 *     FAULTB (GPIO_003) & BT_WAKE_AP (GPIO_037) telemetry.
 *
 * Verified Android connv3_core.c (L1043-L1075) + XringPcie.cpp Contract:
 *   1. PAD_GPIO_084 (dw_gpio3@0xEC128000 bit 3)  = BT_FMD      [BT ONLY]
 *   2. PAD_GPIO_113 (dw_gpio4@0xEC128080 bit 0)  = WF_RST      [Wi-Fi ONLY]
 *   3. PAD_GPIO_114 (dw_gpio4@0xEC128080 bit 1)  = BT_RST      [BT ONLY]
 *   4. PAD_GPIO_115 (dw_gpio4@0xEC128080 bit 2)  = EP_PMIC_EN  [SHARED]
 *   5. PAD_GPIO_129 (dw_gpio4@0xEC128080 bit 16) = UART3_RXD   [Phase 1 input-enable]
 *   6. clk_32k_o2 (MPMIC 32.768 kHz RTC)                       [SHARED]
 *
 * Hard Coexistence Red Lines:
 *   - BT MUST NEVER write PAD_GPIO_113 (WF_RST) under any circumstance.
 *   - BT MUST NEVER write any bit of dw_gpio3 other than bit 3 (PAD_GPIO_084).
 *   - While Wi-Fi is active (EP_PMIC_EN=1 && WF_RST=1), BT MUST NEVER write
 *     PAD_GPIO_115 (EP_PMIC_EN) or clk_32k_o2 — neither on power-on nor on
 *     power-off / error recovery.
 *   - BT MUST WAIT until XringPcie finishes its early dw_gpio4 setup
 *     (pcie_stage >= 7, or QEMU/standalone 0x00/0xFF) BEFORE touching
 *     dw_gpio4.DR0 (0x08 hiword-masked bit 1) or dw_gpio4.DDR (0x04 bit 1).
 *   - Pure freestanding C11/C++ header: 0 libc/XNU dependencies.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* XRING O1 PERI dw_gpio page (0xEC128000): bank 3 @ +0x00, bank 4 @ +0x80 */
#define XR_CONNV3_GPIO_PAGE_PA          0xEC128000u
#define XR_CONNV3_GPIO_PAGE_SIZE        0x00001000u
#define XR_CONNV3_GPIO3_BANK_OFF        0x0000u /* GPIO_081..112 */
#define XR_CONNV3_GPIO3_BASE_PA         0xEC128000u
#define XR_CONNV3_GPIO4_BANK_OFF        0x0080u /* GPIO_113..144 */
#define XR_CONNV3_GPIO4_BASE_PA         0xEC128080u
#define XR_CONNV3_GPIO4_MAP_SIZE        0x00000080u

/* XRING O1 LPIS AO dw_gpio page (0xE000C000): bank 0 @ +0x00, bank 1 @ +0x80 (read-only diag) */
#define XR_CONNV3_LPIS_GPIO_PAGE_PA     0xE000C000u
#define XR_CONNV3_LPIS_GPIO_PAGE_SIZE   0x00001000u
#define XR_CONNV3_GPIO0_BANK_OFF        0x0000u /* GPIO_000..031 (bit 3 = MT6376_FAULTB) */
#define XR_CONNV3_GPIO1_BANK_OFF        0x0080u /* GPIO_032..063 (bits 3/4 = UART1_4, bit 5 = BT_WAKE_AP) */

/* Exact platform/O1/DW_apb_gpio_header.h register offsets */
#define XR_CONNV3_DW_GPIO_DDR           0x04u /* 1 = output, 0 = input */
#define XR_CONNV3_DW_GPIO_DR0           0x08u /* bits [15:0], hiword write-enable [31:16] */
#define XR_CONNV3_DW_GPIO_DR1           0x0Cu /* bits [31:16], hiword write-enable [31:16] */
#define XR_CONNV3_DW_GPIO_EXT           0x50u /* live pad input readback */
#define XR_CONNV3_DW_GPIO_VER_ID        0x6Cu /* Synopsys DW_apb_gpio version ID */
#define XR_CONNV3_DW_GPIO_VER1          0x3231352Au
#define XR_CONNV3_DW_GPIO_VER2          0x3231342Au

/* Logical pad numbers */
#define XR_PAD_GPIO_BT_FMD              84u  /* dw_gpio3 bit 3: BT_FIND_MY_PHONE / PowerOffBLE */
#define XR_PAD_GPIO_WF_RST              113u /* dw_gpio4 bit 0: Wi-Fi ONLY */
#define XR_PAD_GPIO_BT_RST              114u /* dw_gpio4 bit 1: BT ONLY */
#define XR_PAD_GPIO_EP_PMIC_EN          115u /* dw_gpio4 bit 2: SHARED */
#define XR_PAD_GPIO_UART3_RXD           129u /* dw_gpio4 bit 16: Phase 1 input-enable */

/* Bit positions inside dw_gpio3 (GPIO_081..112 -> bit = pad - 81) */
#define XR_GPIO3_BIT_BT_FMD             3u

/* Bit positions inside dw_gpio4 (GPIO_113..144 -> bit = pad - 113) */
#define XR_GPIO4_BIT_WF_RST             0u
#define XR_GPIO4_BIT_BT_RST             1u
#define XR_GPIO4_BIT_EP_PMIC_EN         2u
#define XR_GPIO4_BIT_UART3_RXD          16u

/* Timing constants (btmtk_proj_sp.c:L562 & btmtktty.c:L1027) */
#define XR_CONNV3_BT_RST_LOW_HOLD_MS    50u  /* SUBSYS_RESET_GPIO_DELAY_TIME */
#define XR_CONNV3_BT_RST_HIGH_SETTLE_MS 150u /* >=100 ms BGF ROM settle with 50 ms margin */

/* XringPcieCore.h ready stage: past dw_gpio4 setup & link up */
#define XR_CONNV3_PCIE_STAGE_READY      7u
#define XR_CONNV3_PCIE_STAGE_QEMU       0xFFu
#define XR_CONNV3_MT6639_VID_DID        0x663914C3u
#define XR_CONNV3_WIFI_FW_READY_BIT     (1u << 21u) /* XringPcie.cpp ws.fw_ready */
#define XR_CONNV3_WIFI_STA_READY_BIT    (1u << 23u) /* XringPcie.cpp sta_activate OK -> en0 up */
#define XR_CONNV3_WIFI_FALLBACK_MS      5000u       /* Proceed safely if stage>=7 persisted >=5s without bit 23 */

/* Return codes */
#define XR_CONNV3_OK                    0
#define XR_CONNV3_ERR_ARG               -1
#define XR_CONNV3_ERR_WIFI_BUSY         -2 /* Wi-Fi mid-bringup (0 < stage < 7), retry later */
#define XR_CONNV3_ERR_GPIO_FAIL         -3
#define XR_CONNV3_ERR_FORBIDDEN_PIN     -4 /* Attempt to write WF_RST or shared PMIC while Wi-Fi owns it */
#define XR_CONNV3_ERR_PMIC_OFF          -5 /* Standalone power-on disabled & EP_PMIC_EN==0 */

/* Bitmask of logical radios tracked by arbiter */
#define XR_CONNV3_RADIO_WIFI            (1u << 0u)
#define XR_CONNV3_RADIO_BT              (1u << 1u)

typedef struct XrConnv3HwOps {
    void *ctx;
    bool (*gpio_read)(void *ctx, uint32_t pad, uint32_t *val_out);
    bool (*gpio_write)(void *ctx, uint32_t pad, bool high);
    void (*sleep_ms)(void *ctx, uint32_t ms);
} XrConnv3HwOps;

typedef struct XrConnv3Arbiter {
    uint32_t active_radios;
    bool     wifi_owns_pmic;      /* true if EP_PMIC_EN was already high (Wi-Fi active) */
    bool     bt_raised_pmic;      /* true ONLY if BT raised EP_PMIC_EN in standalone mode */
    bool     bt_rst_high;         /* logical BT_RST state */
    bool     bt_rst_phys;         /* last live EXT_PORTA physical readback of GPIO_114 */
    bool     allow_standalone_pmic;
    uint32_t wifi_wait_retries;
    uint32_t pmic_touches_blocked;
    uint32_t wf_rst_touches_blocked;
    uint32_t bt_rst_raises;
    uint32_t bt_rst_drops;
} XrConnv3Arbiter;

static inline bool xr_connv3_is_valid_gpio_ver(uint32_t ver)
{
    return (ver == XR_CONNV3_DW_GPIO_VER1) || (ver == XR_CONNV3_DW_GPIO_VER2);
}

static inline void xr_connv3_arbiter_init(XrConnv3Arbiter *arb,
                                          bool allow_standalone_pmic)
{
    if (!arb) {
        return;
    }
    arb->active_radios          = 0u;
    arb->wifi_owns_pmic         = false;
    arb->bt_raised_pmic         = false;
    arb->bt_rst_high            = false;
    arb->bt_rst_phys            = false;
    arb->allow_standalone_pmic  = allow_standalone_pmic;
    arb->wifi_wait_retries      = 0u;
    arb->pmic_touches_blocked   = 0u;
    arb->wf_rst_touches_blocked = 0u;
    arb->bt_rst_raises          = 0u;
    arb->bt_rst_drops           = 0u;
}

/*
 * Encode Synopsys/XRING dw_gpio hiword-masked DR write.
 * Only the single addressed bit is modified in hardware; all other 15 bits in
 * the bank half are masked off by hardware write-enable bits [31:16].
 * Verified against platform/O1/DW_apb_gpio_header.h:
 *   DR0 = 0x08 (bits 0..15), DR1 = 0x0C (bits 16..31).
 */
static inline bool xr_connv3_encode_dw_gpio_dr(uint32_t bit,
                                               bool high,
                                               uint32_t *reg_off_out,
                                               uint32_t *reg_val_out)
{
    if (!reg_off_out || !reg_val_out || bit >= 32u) {
        return false;
    }
    if (bit < 16u) {
        *reg_off_out = XR_CONNV3_DW_GPIO_DR0;
        *reg_val_out = (1u << (16u + bit)) | (high ? (1u << bit) : 0u);
    } else {
        uint32_t sub = bit - 16u;
        *reg_off_out = XR_CONNV3_DW_GPIO_DR1;
        *reg_val_out = (1u << (16u + sub)) | (high ? (1u << sub) : 0u);
    }
    return true;
}

/*
 * Register-level glitch-free DW_apb_gpio bank 4 output write matching
 * pinctrl-xr-main.c:xr_gpio_direction_output() (L726-731) and
 * XringPcie.cpp:cbGpioSet() (L728-731):
 *   1. Hard-refuse bit 0 (XR_GPIO4_BIT_WF_RST).
 *   2. Write hiword-masked DR0 (0x08) / DR1 (0x0C) FIRST.
 *   3. Set DDR (0x04) output bit ONLY if not already 1.
 */
static inline bool xr_connv3_dw_gpio_write_pin(uint32_t (*rd32)(void *ctx, uint32_t off),
                                               void (*wr32)(void *ctx, uint32_t off, uint32_t val),
                                               void *ctx,
                                               uint32_t bit,
                                               bool high)
{
    if (!rd32 || !wr32 || bit >= 32u || bit == XR_GPIO4_BIT_WF_RST) {
        return false;
    }
    uint32_t dr_off = 0u, dr_val = 0u;
    if (!xr_connv3_encode_dw_gpio_dr(bit, high, &dr_off, &dr_val)) {
        return false;
    }
    wr32(ctx, dr_off, dr_val);
    uint32_t ddr = rd32(ctx, XR_CONNV3_DW_GPIO_DDR);
    if ((ddr & (1u << bit)) == 0u) {
        wr32(ctx, XR_CONNV3_DW_GPIO_DDR, ddr | (1u << bit));
    }
    return true;
}

/*
 * Register-level guarded DW_apb_gpio bank 3 (0xEC128000) output write:
 * STRICTLY allows ONLY bit 3 (PAD_GPIO_084 = BT_FIND_MY_PHONE / PowerOffBLE).
 * Hard-refuses every other bit in dw_gpio3! Glitch-free DR0-before-DDR order.
 */
static inline bool xr_connv3_dw_gpio3_write_fmd_pin(uint32_t (*rd32)(void *ctx, uint32_t off),
                                                    void (*wr32)(void *ctx, uint32_t off, uint32_t val),
                                                    void *ctx,
                                                    uint32_t bit,
                                                    bool high)
{
    if (!rd32 || !wr32 || bit != XR_GPIO3_BIT_BT_FMD) {
        return false;
    }
    uint32_t dr_off = 0u, dr_val = 0u;
    if (!xr_connv3_encode_dw_gpio_dr(bit, high, &dr_off, &dr_val)) {
        return false;
    }
    wr32(ctx, dr_off, dr_val);
    uint32_t ddr = rd32(ctx, XR_CONNV3_DW_GPIO_DDR);
    if ((ddr & (1u << bit)) == 0u) {
        wr32(ctx, XR_CONNV3_DW_GPIO_DDR, ddr | (1u << bit));
    }
    return true;
}

/*
 * Register-level DW_apb_gpio input-enable helper (e.g. PAD_GPIO_129 bit 16
 * for Phase 1 uart3_4_rxd_init). Hard-refuses Wi-Fi/BT/PMIC control bits 0..2.
 */
static inline bool xr_connv3_dw_gpio_set_input_bit(uint32_t (*rd32)(void *ctx, uint32_t off),
                                                   void (*wr32)(void *ctx, uint32_t off, uint32_t val),
                                                   void *ctx,
                                                   uint32_t bit)
{
    if (!rd32 || !wr32 || bit >= 32u ||
        bit == XR_GPIO4_BIT_WF_RST ||
        bit == XR_GPIO4_BIT_BT_RST ||
        bit == XR_GPIO4_BIT_EP_PMIC_EN) {
        return false;
    }
    uint32_t ddr = rd32(ctx, XR_CONNV3_DW_GPIO_DDR);
    if ((ddr & (1u << bit)) != 0u) {
        wr32(ctx, XR_CONNV3_DW_GPIO_DDR, ddr & ~(1u << bit));
    }
    return true;
}

/*
 * Check whether XringPcie is currently inside its early dw_gpio4 setup window.
 * Returns true if safe for BT to perform a bit-1-only dw_gpio4 operation.
 */
static inline bool xr_connv3_pcie_stage_safe_for_bt(uint32_t pcie_stage)
{
    return (pcie_stage == 0u) ||
           (pcie_stage >= XR_CONNV3_PCIE_STAGE_READY) ||
           (pcie_stage == XR_CONNV3_PCIE_STAGE_QEMU);
}

/*
 * Strict cold-boot Wi-Fi 7 readiness barrier (bt@2.7):
 *   - When XringPcie/Wi-Fi 7 is enabled (pcie_expected == true), NEVER return true
 *     for pcie_stage 0..6 (eliminating any cold-boot dw_gpio4 / BAR0 race with XringPcie!).
 *   - Waits until PCIe1 stage >= 7, MT6639 VID/DID enumerated, AND Wi-Fi STA activation
 *     completed (stats[3] bit 23 == 1), with a 5 s fallback after stage >= 7 in case Wi-Fi
 *     FW is absent so BT can still bring up cleanly without hanging.
 */
static inline bool xr_connv3_wifi_boot_ready(bool pcie_expected,
                                             uint32_t pcie_stage,
                                             uint32_t ep_vid_did,
                                             uint32_t wifi_stats3,
                                             uint32_t pcie7_elapsed_ms)
{
    if (!pcie_expected) {
        return xr_connv3_pcie_stage_safe_for_bt(pcie_stage);
    }
    if (pcie_stage < XR_CONNV3_PCIE_STAGE_READY ||
        pcie_stage == XR_CONNV3_PCIE_STAGE_QEMU ||
        ep_vid_did != XR_CONNV3_MT6639_VID_DID) {
        return false;
    }
    if ((wifi_stats3 & XR_CONNV3_WIFI_STA_READY_BIT) != 0u) {
        return true;
    }
    return pcie7_elapsed_ms >= XR_CONNV3_WIFI_FALLBACK_MS;
}

/*
 * Read-only hardware snapshot of MT6639 combo GPIO state.
 */
static inline int xr_connv3_probe_live_state(XrConnv3Arbiter *arb,
                                             const XrConnv3HwOps *ops,
                                             uint32_t *wf_rst_out,
                                             uint32_t *bt_rst_out,
                                             uint32_t *pmic_en_out)
{
    if (!arb || !ops || !ops->gpio_read) {
        return XR_CONNV3_ERR_ARG;
    }
    uint32_t wf = 0u, bt = 0u, pmic = 0u;
    if (!ops->gpio_read(ops->ctx, XR_PAD_GPIO_WF_RST, &wf) ||
        !ops->gpio_read(ops->ctx, XR_PAD_GPIO_BT_RST, &bt) ||
        !ops->gpio_read(ops->ctx, XR_PAD_GPIO_EP_PMIC_EN, &pmic)) {
        return XR_CONNV3_ERR_GPIO_FAIL;
    }
    if (wf != 0u) {
        arb->active_radios |= XR_CONNV3_RADIO_WIFI;
    } else {
        arb->active_radios &= ~XR_CONNV3_RADIO_WIFI;
    }
    if (pmic != 0u && !arb->bt_raised_pmic) {
        arb->wifi_owns_pmic = true;
    }
    arb->bt_rst_high = (bt != 0u);
    arb->bt_rst_phys = (bt != 0u);
    if (wf_rst_out)  *wf_rst_out  = (wf != 0u) ? 1u : 0u;
    if (bt_rst_out)  *bt_rst_out  = (bt != 0u) ? 1u : 0u;
    if (pmic_en_out) *pmic_en_out = (pmic != 0u) ? 1u : 0u;
    return XR_CONNV3_OK;
}

/*
 * Guarded single-pin write helper enforcing coexistence red lines.
 */
static inline int xr_connv3_guarded_gpio_write(XrConnv3Arbiter *arb,
                                               const XrConnv3HwOps *ops,
                                               uint32_t pad,
                                               bool high)
{
    if (!arb || !ops || !ops->gpio_write) {
        return XR_CONNV3_ERR_ARG;
    }
    if (pad == XR_PAD_GPIO_WF_RST) {
        arb->wf_rst_touches_blocked++;
        return XR_CONNV3_ERR_FORBIDDEN_PIN;
    }
    if (pad == XR_PAD_GPIO_EP_PMIC_EN) {
        if (arb->wifi_owns_pmic || ((arb->active_radios & XR_CONNV3_RADIO_WIFI) != 0u)) {
            arb->pmic_touches_blocked++;
            return XR_CONNV3_ERR_FORBIDDEN_PIN;
        }
        if (!arb->allow_standalone_pmic) {
            arb->pmic_touches_blocked++;
            return XR_CONNV3_ERR_FORBIDDEN_PIN;
        }
    }
    if (!ops->gpio_write(ops->ctx, pad, high)) {
        return XR_CONNV3_ERR_GPIO_FAIL;
    }
    return XR_CONNV3_OK;
}

/*
 * Wi-Fi-Safe MT6639 Bluetooth Power-On (Raises ONLY PAD_GPIO_114 BT_RST when
 * Wi-Fi is active; never touches GPIO_113 WF_RST or GPIO_115 EP_PMIC_EN).
 *
 * Caller MUST have already:
 *   1. Configured host dwuart3 (115200 8N1, MCR=DTR|RTS|OUT2 -> RTS_N=LOW).
 *   2. Configured Phase 1 pinmux (UART3_TXD/CTS/RTS -> UART3_4; UART3_RXD -> GPIO PD input).
 *
 * When force_clean_reset_pulse=true, explicitly drives PAD_GPIO_114 output-LOW
 * for 50 ms (SUBSYS_RESET_GPIO_DELAY_TIME) so MT6639 always sees a clean driven
 * LOW->HIGH transition while UART3_TXD=HIGH and UART3_RTS_N=LOW, then waits
 * 150 ms for BGF ROM settle and verifies physical EXT_PORTA bit 1 == 1.
 */
static inline int xr_connv3_bt_power_on(XrConnv3Arbiter *arb,
                                        const XrConnv3HwOps *ops,
                                        uint32_t pcie_stage,
                                        bool force_clean_reset_pulse)
{
    if (!arb || !ops || !ops->gpio_read || !ops->gpio_write) {
        return XR_CONNV3_ERR_ARG;
    }
    if (!xr_connv3_pcie_stage_safe_for_bt(pcie_stage)) {
        arb->wifi_wait_retries++;
        return XR_CONNV3_ERR_WIFI_BUSY;
    }

    uint32_t wf = 0u, bt = 0u, pmic = 0u;
    int rc = xr_connv3_probe_live_state(arb, ops, &wf, &bt, &pmic);
    if (rc != XR_CONNV3_OK) {
        return rc;
    }

    if (pmic != 0u) {
        /*
         * Second-radio case (normal O81A path with Wi-Fi 7 running):
         * MT6376 PMIC (GPIO_115) and clk_32k_o2 are ALREADY ON.
         * NEVER touch GPIO_115, GPIO_113, or clk_32k_o2!
         */
        arb->wifi_owns_pmic = true;
    } else {
        /* Standalone BT (Wi-Fi off and EP_PMIC_EN low) */
        if (wf != 0u) {
            arb->pmic_touches_blocked++;
            return XR_CONNV3_ERR_FORBIDDEN_PIN;
        }
        if (!arb->allow_standalone_pmic) {
            return XR_CONNV3_ERR_PMIC_OFF;
        }
        rc = xr_connv3_guarded_gpio_write(arb, ops, XR_PAD_GPIO_EP_PMIC_EN, true);
        if (rc != XR_CONNV3_OK) {
            return rc;
        }
        arb->bt_raised_pmic = true;
        if (ops->sleep_ms) {
            ops->sleep_ms(ops->ctx, 20u); /* MT6376 rail settle (f1_pmic.c) */
        }
    }

    /*
     * Clean driven-LOW reset hold (50 ms SUBSYS_RESET_GPIO_DELAY_TIME) whenever
     * requested (matching btmtk_set_gpio_default() before bt_rst_on), guaranteeing
     * a crisp driven LOW->HIGH edge on PAD_GPIO_114 even if UEFI left it input-PD!
     */
    if (force_clean_reset_pulse) {
        rc = xr_connv3_guarded_gpio_write(arb, ops, XR_PAD_GPIO_BT_RST, false);
        if (rc != XR_CONNV3_OK) {
            return rc;
        }
        arb->bt_rst_high = false;
        arb->bt_rst_phys = false;
        arb->bt_rst_drops++;
        if (ops->sleep_ms) {
            ops->sleep_ms(ops->ctx, XR_CONNV3_BT_RST_LOW_HOLD_MS);
        }
    }

    /* Raise ONLY PAD_GPIO_114 (BT_RST) */
    rc = xr_connv3_guarded_gpio_write(arb, ops, XR_PAD_GPIO_BT_RST, true);
    if (rc != XR_CONNV3_OK) {
        return rc;
    }
    arb->bt_rst_raises++;

    /* Mandatory >=100 ms (150 ms with margin) BGF boot ROM settle before Phase 2 RXD */
    if (ops->sleep_ms) {
        ops->sleep_ms(ops->ctx, XR_CONNV3_BT_RST_HIGH_SETTLE_MS);
    }

    /* Verify live physical EXT_PORTA bit 1 actually went HIGH on silicon! */
    uint32_t bt_rb = 0u;
    if (!ops->gpio_read(ops->ctx, XR_PAD_GPIO_BT_RST, &bt_rb) || bt_rb == 0u) {
        arb->bt_rst_high = false;
        arb->bt_rst_phys = false;
        return XR_CONNV3_ERR_GPIO_FAIL;
    }
    arb->bt_rst_high = true;
    arb->bt_rst_phys = true;
    arb->active_radios |= XR_CONNV3_RADIO_BT;
    return XR_CONNV3_OK;
}

/*
 * Wi-Fi-Safe MT6639 Bluetooth Power-Off:
 *   - Pulls ONLY PAD_GPIO_114 (BT_RST) low.
 *   - Drops PAD_GPIO_115 (EP_PMIC_EN) ONLY if BT itself raised it in standalone
 *     mode AND Wi-Fi is still inactive. Never touches GPIO_115 if Wi-Fi is up.
 */
static inline int xr_connv3_bt_power_off(XrConnv3Arbiter *arb,
                                         const XrConnv3HwOps *ops,
                                         uint32_t pcie_stage)
{
    if (!arb || !ops || !ops->gpio_read || !ops->gpio_write) {
        return XR_CONNV3_ERR_ARG;
    }
    if (!xr_connv3_pcie_stage_safe_for_bt(pcie_stage)) {
        arb->wifi_wait_retries++;
        return XR_CONNV3_ERR_WIFI_BUSY;
    }

    uint32_t wf = 0u, bt = 0u, pmic = 0u;
    int rc = xr_connv3_probe_live_state(arb, ops, &wf, &bt, &pmic);
    if (rc != XR_CONNV3_OK) {
        return rc;
    }

    rc = xr_connv3_guarded_gpio_write(arb, ops, XR_PAD_GPIO_BT_RST, false);
    if (rc != XR_CONNV3_OK) {
        return rc;
    }
    arb->bt_rst_high = false;
    arb->bt_rst_drops++;
    arb->active_radios &= ~XR_CONNV3_RADIO_BT;

    uint32_t bt_rb = 0u;
    if (ops->gpio_read(ops->ctx, XR_PAD_GPIO_BT_RST, &bt_rb)) {
        arb->bt_rst_phys = (bt_rb != 0u);
    } else {
        arb->bt_rst_phys = false;
    }

    /* Drop shared PMIC ONLY if BT raised it standalone AND Wi-Fi is confirmed off */
    if (arb->bt_raised_pmic && !arb->wifi_owns_pmic && wf == 0u) {
        if (ops->sleep_ms) {
            ops->sleep_ms(ops->ctx, 10u);
        }
        (void)xr_connv3_guarded_gpio_write(arb, ops, XR_PAD_GPIO_EP_PMIC_EN, false);
        arb->bt_raised_pmic = false;
    }
    return XR_CONNV3_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_CONNV3_ARBITER_CORE_V2_H */
