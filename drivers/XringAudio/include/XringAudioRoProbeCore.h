/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringAudioRoProbeCore.h — Pure C11 Freestanding Wave 3A Boot-Time Zero-Write
 *                           Hardware Inventory Probe (violin_audio_ro_probe=1).
 *
 * Strictly zero hardware writes. Inspects:
 *   1. PERI_CRG@0xEC001000 CLKGT1/2_RO & RST1/2_RO (I2C0/1/2 bits 0..2);
 *      ONLY reads I2C0/1/2 IC_COMP_TYPE (+0xFC == 0x44570140) when all 4 bits == 1 (RED-3).
 *   2. LPIS_ACTRL@0xE1508000 (+0xA0/+0xA4/+0xB0/+0xB8) & vote_mng@0xE0106000 (+0x04 ACK);
 *      independently gated LMS_CRG@0xE0000000 (+0x08/+0x0C, XR_CLK_CODEC bit 10).
 *   3. NS Pinmux (<0x800) & FF-A xsp1=0x8001 (>=0x800: I2C2 227/228, IRQ 061/069/070) (RED-1).
 *   4. SPMI Ch1 (<0x2000) read-only mldo8 (0x0A1C PWR_REG, 0x0A1D LP_REG, 0x0A1E VR_VSET) (RED-2).
 *   5. XringGpio read-only levels for PAD_GPIO_109/110/122/155/081 (indices 124/125/137/170/96).
 *   6. Bank-0 0x41680000 (ADSP preloaded image head 64 B), 0x49180000 (mailbox head 64 B),
 *      and PERI_IPC1_NS@0xEC011000 IPCMPERIPHID0..3 == 0x00041320.
 */
#ifndef XRING_AUDIO_RO_PROBE_CORE_H
#define XRING_AUDIO_RO_PROBE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringAdspBootCore.h"
#include "XringPl320IpcCore.h"
#include "XringAudioI2cBe32Core.h"
#include "XringAudioPinctrlCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* LMS_CRG@0xE0000000 (independently gated RO probe) */
#define XRING_LMS_CRG_PHYS_BASE          0xE0000000ULL
#define XRING_LMS_CRG_SIZE               0x00001000ULL
#define XRING_LMS_CRG_CLKGT0_RO_OFF      0x0008u
#define XRING_LMS_CRG_CLKST0_OFF         0x000Cu
#define XRING_LMS_CRG_CODEC_CLK_BIT      (1u << 10)

/* MLDO8 exact SPMI addresses (verified verbatim from platform/O1/pmic/top_reg.h:737-752) */
#define XRING_SPMI_MLDO8_PWR_REG         0x0A1Cu /* bit 7 = VR_MLDO8_EN (RO), bit 0 = SW_MLDO8_PWR_EN */
#define XRING_SPMI_MLDO8_LP_REG          0x0A1Du /* bit 7 = VR_MLDO8_LP_EN (RO) */
#define XRING_SPMI_MLDO8_VR_VSET         0x0A1Eu /* bits 4:0, mV = 1650 + val*10 */
#define XRING_SPMI_MLDO8_SW_VSET         0x0A1Fu
#define XRING_SPMI_MLDO8_VR_EN_MASK      0x80u
#define XRING_SPMI_MLDO8_VSET_MASK       0x1Fu
#define XRING_SPMI_MLDO8_MIN_MV          1650u
#define XRING_SPMI_MLDO8_STEP_MV         10u

#define XRING_AUDIO_RO_HEAD_BYTES        64u
#define XRING_AUDIO_RO_GPIO_COUNT        5u

typedef struct {
    bool     enabled;
    bool     probed_lms;
    /* 1. PERI_CRG & I2C0/1/2 */
    xring_ai2c_ro_snapshot_t i2c;
    /* 2. LPIS_ACTRL, vote_mng, optional LMS_CRG */
    xring_adsp_ro_snapshot_t adsp;
    uint32_t lms_clkgt0_ro;
    uint32_t lms_clkst0;
    bool     lms_codec_clk_on;
    /* 3. Pinmux RO counts & key sampled raw mux values */
    uint32_t pin_ns_ok;
    uint32_t pin_ffa_ok;
    uint32_t pin_err_cnt;
    uint32_t i2c0_mux_raw[2];
    uint32_t i2c1_mux_raw[2];
    uint32_t i2c2_mux_raw[2];
    uint32_t i2s7_mux_raw[4];
    uint32_t cdc_clk_mux_raw;
    uint32_t sec_irq_mux_raw[3]; /* PAD_GPIO_061, 069, 070 */
    /* 4. SPMI Ch1 mldo8 */
    bool     mldo8_ok;
    uint8_t  mldo8_pwr_raw;
    uint8_t  mldo8_lp_raw;
    uint8_t  mldo8_vset_raw;
    bool     mldo8_enabled;
    uint16_t mldo8_mv;
    /* 5. GPIO levels (109, 110, 122, 155, 081) */
    uint8_t  gpio_ok_mask;
    uint8_t  gpio_val_mask;
    /* 6. Bank-0 preloaded ADSP head, share head, PERI_IPC1_NS ID */
    bool     adsp_img_mapped;
    uint32_t adsp_img_nonzero_bytes;
    uint32_t adsp_img_fnv1a;
    uint32_t adsp_img_first_words[4];
    bool     adsp_share_mapped;
    uint32_t adsp_share_nonzero_bytes;
    uint32_t adsp_share_fnv1a;
    bool     ipc1_ok;
    uint32_t ipc1_periphid;
} xring_audio_ro_report_t;

typedef struct {
    xring_ai2c_rd32_fn crg_rd32;
    void *crg_ctx;
    xring_ai2c_rd32_fn i2c_rd32[XRING_AI2C_BUS_COUNT];
    void *i2c_ctx[XRING_AI2C_BUS_COUNT];
    xring_adsp_rd32_fn lpis_rd32;
    void *lpis_ctx;
    xring_adsp_rd32_fn vote_rd32;
    void *vote_ctx;
    xring_adsp_rd32_fn lms_rd32; /* NULL unless violin_audio_ro_lms=1 */
    void *lms_ctx;
    xring_pl320_rd32_fn ipc1_rd32;
    void *ipc1_ctx;
    xring_audio_pinctrl_t *pinctrl; /* MUST have ro_only=true */
    int (*spmi_ro_read)(void *ctx, uint16_t addr, uint8_t *out, size_t len);
    void *spmi_ctx;
    bool (*gpio_read)(void *ctx, uint32_t xring_gpio_idx, uint32_t *out_val);
    void *gpio_ctx;
    bool (*phys_ro_read64)(void *ctx, uint64_t pa, uint8_t out64[XRING_AUDIO_RO_HEAD_BYTES]);
    void *phys_ctx;
} xring_audio_ro_probe_ops_t;

static inline uint32_t xring_audio_fnv1a_32(const uint8_t *data, size_t len, uint32_t *out_nonzero)
{
    uint32_t h = 2166136261u;
    uint32_t nz = 0u;
    for (size_t i = 0u; i < len; ++i) {
        if (data[i] != 0u) {
            nz++;
        }
        h ^= (uint32_t)data[i];
        h *= 16777619u;
    }
    if (out_nonzero != NULL) {
        *out_nonzero = nz;
    }
    return h;
}

static inline uint16_t xring_audio_decode_mldo8_mv(uint8_t vset_raw)
{
    return (uint16_t)(XRING_SPMI_MLDO8_MIN_MV +
                      (uint16_t)(vset_raw & XRING_SPMI_MLDO8_VSET_MASK) * XRING_SPMI_MLDO8_STEP_MV);
}

static inline bool xring_audio_mldo8_spmi_addr_safe(uint16_t addr, size_t len)
{
    return (len > 0u) && ((uint32_t)addr + (uint32_t)len <= 0x2000u);
}

static inline void xring_audio_ro_zero(uint8_t *p, size_t n)
{
    for (size_t i = 0u; i < n; ++i) {
        p[i] = 0u;
    }
}

/*
 * Run the complete Wave 3A strictly read-only hardware inventory probe.
 * Guarantees ZERO register writes across all subsystems.
 */
static inline int xring_audio_run_ro_probe(const xring_audio_ro_probe_ops_t *ops,
                                           bool probe_lms_crg,
                                           xring_audio_ro_report_t *rep)
{
    if (ops == NULL || rep == NULL) {
        return -1;
    }
    xring_audio_ro_zero((uint8_t *)rep, sizeof(*rep));
    rep->enabled = true;

    /* 1. PERI_CRG & conditional I2C0/1/2 IC_COMP_TYPE (RED-3) */
    if (ops->crg_rd32 != NULL) {
        for (uint8_t b = 0u; b < XRING_AI2C_BUS_COUNT; ++b) {
            (void)xring_ai2c_ro_probe_bus(b, ops->crg_rd32, ops->crg_ctx,
                                          ops->i2c_rd32[b], ops->i2c_ctx[b], &rep->i2c);
        }
    }

    /* 2. LPIS_ACTRL + vote_mng + optional isolated LMS_CRG */
    if (ops->lpis_rd32 != NULL && ops->vote_rd32 != NULL) {
        (void)xring_adsp_ro_probe(ops->lpis_rd32, ops->lpis_ctx,
                                  ops->vote_rd32, ops->vote_ctx,
                                  XRING_VOTE_MNG_ASP_CH, &rep->adsp);
    }
    if (probe_lms_crg && ops->lms_rd32 != NULL) {
        rep->probed_lms = true;
        rep->lms_clkgt0_ro = ops->lms_rd32(ops->lms_ctx, XRING_LMS_CRG_CLKGT0_RO_OFF);
        rep->lms_clkst0    = ops->lms_rd32(ops->lms_ctx, XRING_LMS_CRG_CLKST0_OFF);
        rep->lms_codec_clk_on = ((rep->lms_clkgt0_ro & XRING_LMS_CRG_CODEC_CLK_BIT) != 0u) &&
                                ((rep->lms_clkst0 & XRING_LMS_CRG_CODEC_CLK_BIT) != 0u);
    }

    /* 3. NS (<0x800) & FF-A (>=0x800) Pinmux RO query (RED-1) */
    if (ops->pinctrl != NULL && ops->pinctrl->ro_only) {
        static const uint16_t kKeyPads[] = {
            116u, 117u, 120u, 121u, 227u, 228u,
            41u, 42u, 43u, 44u, 60u,
            61u, 69u, 70u, 109u, 110u, 122u, 155u, 81u
        };
        for (uint32_t i = 0u; i < (uint32_t)(sizeof(kKeyPads) / sizeof(kKeyPads[0])); ++i) {
            const xring_audio_pin_entry_t *pin = xring_audio_pin_find(kKeyPads[i]);
            if (pin == NULL) {
                continue;
            }
            uint32_t mux = 0u, cfg = 0u;
            xring_apin_status_t sm = xring_apinctrl_get_mux(ops->pinctrl, pin, &mux);
            xring_apin_status_t sc = xring_apinctrl_get_cfg(ops->pinctrl, pin, &cfg);
            if (sm == XRING_APIN_OK && sc == XRING_APIN_OK) {
                if (xring_apinctrl_reg_is_secure(pin->mux_reg) || xring_apinctrl_reg_is_secure(pin->cfg_reg)) {
                    rep->pin_ffa_ok++;
                } else {
                    rep->pin_ns_ok++;
                }
                if (pin->pad_id == 116u) rep->i2c0_mux_raw[0] = mux;
                else if (pin->pad_id == 117u) rep->i2c0_mux_raw[1] = mux;
                else if (pin->pad_id == 120u) rep->i2c1_mux_raw[0] = mux;
                else if (pin->pad_id == 121u) rep->i2c1_mux_raw[1] = mux;
                else if (pin->pad_id == 227u) rep->i2c2_mux_raw[0] = mux;
                else if (pin->pad_id == 228u) rep->i2c2_mux_raw[1] = mux;
                else if (pin->pad_id >= 41u && pin->pad_id <= 44u) rep->i2s7_mux_raw[pin->pad_id - 41u] = mux;
                else if (pin->pad_id == 60u) rep->cdc_clk_mux_raw = mux;
                else if (pin->pad_id == 61u) rep->sec_irq_mux_raw[0] = mux;
                else if (pin->pad_id == 69u) rep->sec_irq_mux_raw[1] = mux;
                else if (pin->pad_id == 70u) rep->sec_irq_mux_raw[2] = mux;
            } else {
                rep->pin_err_cnt++;
            }
        }
    }

    /* 4. SPMI Ch1 (<0x2000) RO read of mldo8 (RED-2) */
    if (ops->spmi_ro_read != NULL &&
        xring_audio_mldo8_spmi_addr_safe(XRING_SPMI_MLDO8_PWR_REG, 3u)) {
        uint8_t regs[3] = {0u, 0u, 0u};
        if (ops->spmi_ro_read(ops->spmi_ctx, XRING_SPMI_MLDO8_PWR_REG, regs, 3u) == 0) {
            rep->mldo8_ok = true;
            rep->mldo8_pwr_raw = regs[0];
            rep->mldo8_lp_raw = regs[1];
            rep->mldo8_vset_raw = regs[2];
            rep->mldo8_enabled = (regs[0] & XRING_SPMI_MLDO8_VR_EN_MASK) != 0u;
            rep->mldo8_mv = xring_audio_decode_mldo8_mv(regs[2]);
        }
    }

    /* 5. GPIO RO levels for PAD_GPIO_109/110/122/155/081 (exact XringGpio bank indices!) */
    if (ops->gpio_read != NULL) {
        static const uint16_t kGpioPads[XRING_AUDIO_RO_GPIO_COUNT] = { 109u, 110u, 122u, 155u, 81u };
        for (uint32_t i = 0u; i < XRING_AUDIO_RO_GPIO_COUNT; ++i) {
            uint16_t idx = xring_pad_to_xring_gpio(kGpioPads[i]);
            uint32_t val = 0u;
            if (idx != XRING_PIN_GPIO_INVALID && ops->gpio_read(ops->gpio_ctx, (uint32_t)idx, &val)) {
                rep->gpio_ok_mask |= (uint8_t)(1u << i);
                if (val != 0u) {
                    rep->gpio_val_mask |= (uint8_t)(1u << i);
                }
            }
        }
    }

    /* 6. Bank-0 ADSP preloaded image head (0x41680000), mailbox head (0x49180000), PERI_IPC1_NS */
    if (ops->phys_ro_read64 != NULL) {
        uint8_t head[XRING_AUDIO_RO_HEAD_BYTES];
        if (ops->phys_ro_read64(ops->phys_ctx, XRING_ADSP_IMG_SRC_BASE, head)) {
            rep->adsp_img_mapped = true;
            rep->adsp_img_fnv1a = xring_audio_fnv1a_32(head, XRING_AUDIO_RO_HEAD_BYTES,
                                                       &rep->adsp_img_nonzero_bytes);
            for (uint32_t w = 0u; w < 4u; ++w) {
                const uint8_t *p = head + (w * 4u);
                rep->adsp_img_first_words[w] = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                                               ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
            }
        }
        if (ops->phys_ro_read64(ops->phys_ctx, XRING_ADSP_STATIC_SHARE_BASE, head)) {
            rep->adsp_share_mapped = true;
            rep->adsp_share_fnv1a = xring_audio_fnv1a_32(head, XRING_AUDIO_RO_HEAD_BYTES,
                                                         &rep->adsp_share_nonzero_bytes);
        }
    }
    if (ops->ipc1_rd32 != NULL) {
        uint32_t pid = 0u;
        xring_ipc_status_t ist = xring_pl320_probe_id(ops->ipc1_rd32, ops->ipc1_ctx, &pid);
        rep->ipc1_periphid = pid;
        rep->ipc1_ok = (ist == XRING_IPC_OK);
    }

    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_AUDIO_RO_PROBE_CORE_H */
