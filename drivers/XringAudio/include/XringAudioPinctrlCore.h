/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringAudioPinctrlCore.h — Pure C11 Freestanding Unified XRING O1 Audio Pinmux &
 *                           Pad-Config Dispatcher (< 0x800 NS MMIO vs >= 0x800 FF-A xsp1=0x8001).
 *
 * Verified verbatim against:
 *   - references/violin-v-oss/xring-modules/drivers/pinctrl/pinctrl-o1.c
 *   - references/violin-v-oss/xring-modules/drivers/pinctrl/pinctrl-xr-main.c
 *   - references/violin-v-oss/platform/O1/ioc_reg.h
 *   - outputs/device-baseline-20261124/running-fdt.dts (gpio-ranges & gpio-line-names)
 *   - source/UniXNU-xring-o1-common/drivers/XringSpi/XringFfaCore.h
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/01-audio-audit.md (§2.2(B), §4.2, §5.2 RED-1)
 *
 * Hard Security Fence (RED-1):
 *   - Any cfg_reg >= 0x800 or mux_reg >= 0x800 (specifically I2C2 PAD_GPIO_227/228 @ HSS2 0x810/0x814,
 *     CS47L92 IRQ PAD_GPIO_061 @ LPIS 0x83C, TLH/TLL IRQ PAD_GPIO_069/070 @ LPIS 0x848/0x84C)
 *     MUST NEVER touch NS MMIO; dispatcher unconditionally routes to XringFfaCore (xsp1 = 0x8001).
 *   - Verified exact XringGpio bank-mapped indices (gpio2 has only 17 pins 64..80!):
 *       PAD_GPIO_081 -> gpio3[0]  = 96    PAD_GPIO_109 -> gpio3[28] = 124
 *       PAD_GPIO_110 -> gpio3[29] = 125   PAD_GPIO_122 -> gpio4[9]  = 137
 *       PAD_GPIO_155 -> gpio5[10] = 170
 */
#ifndef XRING_AUDIO_PINCTRL_CORE_H
#define XRING_AUDIO_PINCTRL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringFfaCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 8 XRING O1 IOC/IOM Tiles (running-fdt.dts:1518-1519) */
#define XRING_PIN_TILE_PERIL_IOC         0u /* 0xEC138000 */
#define XRING_PIN_TILE_PERIR_IOC         1u /* 0xEC139000 */
#define XRING_PIN_TILE_CSI_IOC           2u /* 0xE6603000 */
#define XRING_PIN_TILE_PERI_IOM          3u /* 0xEC130000 */
#define XRING_PIN_TILE_LPIS_IOC          4u /* 0xE000D000 */
#define XRING_PIN_TILE_LPIS_IOM          5u /* 0xE1506000 */
#define XRING_PIN_TILE_HSS2_IOC          6u /* 0xCF000000 */
#define XRING_PIN_TILE_HSS2_IOM          7u /* 0xCF001000 */
#define XRING_PIN_TILE_COUNT             8u

#define XRING_PIN_NS_SIZE_LIMIT          0x0800u
#define XRING_PIN_GPIO_INVALID           0xFFFFu

/* ioc_reg.h bitfield definitions (verified verbatim) */
#define XRING_IOC_MUX_SEL_SHIFT          0u
#define XRING_IOC_MUX_SEL_MASK           0x00000007u
#define XRING_IOC_CFG_SL_SHIFT           0u
#define XRING_IOC_CFG_SL_MASK            0x00000001u
#define XRING_IOC_CFG_ST_SHIFT           1u
#define XRING_IOC_CFG_ST_MASK            0x00000002u
#define XRING_IOC_CFG_PULL_SHIFT         2u
#define XRING_IOC_CFG_PULL_MASK          0x0000000Cu
#define XRING_IOC_CFG_DS_SHIFT           4u
#define XRING_IOC_CFG_DS_MASK            0x000000F0u

#define XRING_IOC_PULL_NONE              0u
#define XRING_IOC_PULL_DOWN              1u
#define XRING_IOC_PULL_UP                2u
#define XRING_IOC_PULL_KEEPER            3u

/* Audio functional groups */
typedef enum {
    XRING_APIN_GRP_I2C0       = 0u, /* PAD_GPIO_116/117 (NS, func=1) */
    XRING_APIN_GRP_I2C1       = 1u, /* PAD_GPIO_120/121 (NS, func=1) */
    XRING_APIN_GRP_I2C2       = 2u, /* PAD_GPIO_227/228 (SECURE FF-A, func=1) */
    XRING_APIN_GRP_I2S7       = 3u, /* PAD_GPIO_041..044 (NS, func=2) */
    XRING_APIN_GRP_I2S8       = 4u, /* PAD_GPIO_045..048 (NS, func=2) */
    XRING_APIN_GRP_I2S9       = 5u, /* PAD_GPIO_062..065 (NS, func=2) */
    XRING_APIN_GRP_CDC_CLK    = 6u, /* PAD_GPIO_060 (NS, func=1) */
    XRING_APIN_GRP_PA_ENABLE  = 7u, /* PAD_GPIO_109/110/122 (NS, func=0 GPIO) */
    XRING_APIN_GRP_PA_RESET   = 8u, /* PAD_GPIO_155 (NS, func=0 GPIO) */
    XRING_APIN_GRP_CDC_RESET  = 9u, /* PAD_GPIO_081 (NS, func=0 GPIO) */
    XRING_APIN_GRP_PA_IRQ_NS  = 10u, /* PAD_GPIO_006/025/026/040 (NS, func=0 GPIO) */
    XRING_APIN_GRP_PA_IRQ_SEC = 11u, /* PAD_GPIO_069/070 (SECURE FF-A, func=0 GPIO) */
    XRING_APIN_GRP_CDC_IRQ_SEC= 12u, /* PAD_GPIO_061 (SECURE FF-A, func=0 GPIO) */
    XRING_APIN_GRP_I2S5_AUX   = 13u, /* PAD_GPIO_052..054,066 (NS, func=2) */
    XRING_APIN_GRP_I2S6_AUX   = 14u  /* PAD_GPIO_031..034 (NS, func=2) */
} xring_audio_pin_group_t;

typedef enum {
    XRING_APIN_OK = 0,
    XRING_APIN_ERR_ARG = -1,
    XRING_APIN_ERR_SECURITY_FENCE = -2,
    XRING_APIN_ERR_FFA = -3,
    XRING_APIN_ERR_MMIO_MISSING = -4,
    XRING_APIN_ERR_RO_BLOCKED = -5,
    XRING_APIN_ERR_NOT_FOUND = -6
} xring_apin_status_t;

typedef struct {
    const char *name;
    uint16_t pad_id;          /* Pin group index in pinctrl-o1.c (also FF-A data0 group id) */
    uint8_t  group_id;        /* xring_audio_pin_group_t */
    uint8_t  cfg_tile;        /* 0..7 */
    uint8_t  mux_tile;        /* 0..7 */
    uint16_t cfg_reg;         /* Byte offset in cfg_tile (<0x800 NS, >=0x800 FF-A) */
    uint16_t mux_reg;         /* Byte offset in mux_tile (<0x800 NS, >=0x800 FF-A) */
    uint8_t  target_func;     /* Active audio mux function (0..7) */
    uint8_t  target_pull;     /* XRING_IOC_PULL_* */
    uint8_t  target_ds;       /* Drive strength level 0..7 */
    uint16_t xring_gpio_idx;  /* Exact XringGpio bank*32+bit index, or XRING_PIN_GPIO_INVALID */
} xring_audio_pin_entry_t;

typedef uint32_t (*xring_apin_mmio_rd32_fn)(void *ctx, uint8_t tile, uint16_t offset);
typedef void (*xring_apin_mmio_wr32_fn)(void *ctx, uint8_t tile, uint16_t offset, uint32_t val);

typedef struct {
    xring_apin_mmio_rd32_fn mmio_rd32;
    xring_apin_mmio_wr32_fn mmio_wr32;
    void *mmio_ctx;
    struct XringFfaClient *ffa;
    bool ro_only;
    uint32_t ns_reads;
    uint32_t ns_writes;
    uint32_t ffa_reads;
    uint32_t ffa_writes;
} xring_audio_pinctrl_t;

#define XRING_AUDIO_PIN_COUNT 37u

static inline uint64_t xring_audio_pin_tile_phys(uint8_t tile)
{
    static const uint64_t kBases[XRING_PIN_TILE_COUNT] = {
        0xEC138000ULL, /* 0: PERIL_IOC */
        0xEC139000ULL, /* 1: PERIR_IOC */
        0xE6603000ULL, /* 2: CSI_IOC */
        0xEC130000ULL, /* 3: PERI_IOM */
        0xE000D000ULL, /* 4: LPIS_IOC */
        0xE1506000ULL, /* 5: LPIS_IOM */
        0xCF000000ULL, /* 6: HSS2_IOC */
        0xCF001000ULL  /* 7: HSS2_IOM */
    };
    return (tile < XRING_PIN_TILE_COUNT) ? kBases[tile] : 0ULL;
}

/*
 * Exact PAD_GPIO -> XringGpio (bank*32 + bit) mapping verified verbatim from running-fdt.dts:1540-1663:
 *   gpio0 (0..31):  PAD_GPIO_000..031 -> idx = pad
 *   gpio1 (32..63): PAD_GPIO_032..063 -> idx = pad
 *   gpio2 (64..80): PAD_GPIO_064..080 -> idx = pad (ONLY 17 pins!)
 *   gpio3 (96..127):  PAD_GPIO_081..112 -> idx = 96  + (pad - 81)
 *   gpio4 (128..159): PAD_GPIO_113..144 -> idx = 128 + (pad - 113)
 *   gpio5 (160..185): PAD_GPIO_145..170 -> idx = 160 + (pad - 145)
 *   gpio5 (186..191): PAD_GPIO_177..182 -> idx = 186 + (pad - 177)
 */
static inline uint16_t xring_pad_to_xring_gpio(uint16_t pad_id)
{
    if (pad_id <= 80u) {
        return pad_id;
    }
    if (pad_id <= 112u) {
        return (uint16_t)(96u + (pad_id - 81u));
    }
    if (pad_id <= 144u) {
        return (uint16_t)(128u + (pad_id - 113u));
    }
    if (pad_id <= 170u) {
        return (uint16_t)(160u + (pad_id - 145u));
    }
    if (pad_id >= 177u && pad_id <= 182u) {
        return (uint16_t)(186u + (pad_id - 177u));
    }
    return XRING_PIN_GPIO_INVALID;
}

/* Complete 37-pin O81A audio pin table verified against pinctrl-o1.c & running-fdt.dts */
static inline const xring_audio_pin_entry_t *xring_audio_pin_table(void)
{
    static const xring_audio_pin_entry_t kPins[XRING_AUDIO_PIN_COUNT] = {
        /* I2C0 (6x CS35L43 BRL/BLL/BLH): NS (<0x800), func=1 I2C0 */
        { "PAD_GPIO_116", 116u, XRING_APIN_GRP_I2C0, 1u, 3u,  108u,  216u, 1u, XRING_IOC_PULL_NONE, 4u, 131u },
        { "PAD_GPIO_117", 117u, XRING_APIN_GRP_I2C0, 1u, 3u,  112u,  220u, 1u, XRING_IOC_PULL_NONE, 4u, 132u },
        /* I2C1 (6x CS35L43 TRL/TLH/TLL): NS (<0x800), func=1 I2C1 */
        { "PAD_GPIO_120", 120u, XRING_APIN_GRP_I2C1, 1u, 3u,  124u,  232u, 1u, XRING_IOC_PULL_NONE, 4u, 135u },
        { "PAD_GPIO_121", 121u, XRING_APIN_GRP_I2C1, 1u, 3u,  128u,  236u, 1u, XRING_IOC_PULL_NONE, 4u, 136u },
        /* I2C2 (CS47L92 + buckboost2): SECURE (>=0x800 -> FF-A xsp1=0x8001!), func=1 I2C2 */
        { "PAD_GPIO_227", 227u, XRING_APIN_GRP_I2C2, 6u, 7u, 2064u, 2064u, 1u, XRING_IOC_PULL_NONE, 4u, XRING_PIN_GPIO_INVALID },
        { "PAD_GPIO_228", 228u, XRING_APIN_GRP_I2C2, 6u, 7u, 2068u, 2068u, 1u, XRING_IOC_PULL_NONE, 4u, XRING_PIN_GPIO_INVALID },
        /* I2S7 / XR_TDM7 (6x CS35L43): NS (<0x800), func=2 I2S7 */
        { "PAD_GPIO_041",  41u, XRING_APIN_GRP_I2S7, 4u, 5u,  188u,  188u, 2u, XRING_IOC_PULL_NONE, 4u,  41u },
        { "PAD_GPIO_042",  42u, XRING_APIN_GRP_I2S7, 4u, 5u,  192u,  192u, 2u, XRING_IOC_PULL_NONE, 4u,  42u },
        { "PAD_GPIO_043",  43u, XRING_APIN_GRP_I2S7, 4u, 5u,  196u,  196u, 2u, XRING_IOC_PULL_NONE, 4u,  43u },
        { "PAD_GPIO_044",  44u, XRING_APIN_GRP_I2S7, 4u, 5u,  200u,  200u, 2u, XRING_IOC_PULL_NONE, 4u,  44u },
        /* I2S8 / XR_TDM8: NS (<0x800), func=2 I2S8 */
        { "PAD_GPIO_045",  45u, XRING_APIN_GRP_I2S8, 4u, 5u,  204u,  204u, 2u, XRING_IOC_PULL_NONE, 4u,  45u },
        { "PAD_GPIO_046",  46u, XRING_APIN_GRP_I2S8, 4u, 5u,  208u,  208u, 2u, XRING_IOC_PULL_NONE, 4u,  46u },
        { "PAD_GPIO_047",  47u, XRING_APIN_GRP_I2S8, 4u, 5u,  212u,  212u, 2u, XRING_IOC_PULL_NONE, 4u,  47u },
        { "PAD_GPIO_048",  48u, XRING_APIN_GRP_I2S8, 4u, 5u,  216u,  216u, 2u, XRING_IOC_PULL_NONE, 4u,  48u },
        /* I2S9 / XR_TDM9 (CS47L92): NS (<0x800), func=2 I2S9 */
        { "PAD_GPIO_062",  62u, XRING_APIN_GRP_I2S9, 4u, 5u,  260u,  260u, 2u, XRING_IOC_PULL_NONE, 4u,  62u },
        { "PAD_GPIO_063",  63u, XRING_APIN_GRP_I2S9, 4u, 5u,  264u,  264u, 2u, XRING_IOC_PULL_NONE, 4u,  63u },
        { "PAD_GPIO_064",  64u, XRING_APIN_GRP_I2S9, 4u, 5u,  268u,  268u, 2u, XRING_IOC_PULL_NONE, 4u,  64u },
        { "PAD_GPIO_065",  65u, XRING_APIN_GRP_I2S9, 4u, 5u,  272u,  272u, 2u, XRING_IOC_PULL_NONE, 4u,  65u },
        /* CDC_CLK (12.288 MHz MCLK): NS (<0x800), func=1 CDC_CLK */
        { "PAD_GPIO_060",  60u, XRING_APIN_GRP_CDC_CLK, 4u, 5u, 256u, 256u, 1u, XRING_IOC_PULL_NONE, 4u, 60u },
        /* PA gpio_len_enable (109/110/122): NS (<0x800), func=0 GPIO */
        { "PAD_GPIO_109", 109u, XRING_APIN_GRP_PA_ENABLE, 1u, 3u,  88u, 196u, 0u, XRING_IOC_PULL_NONE, 2u, 124u },
        { "PAD_GPIO_110", 110u, XRING_APIN_GRP_PA_ENABLE, 1u, 3u,  92u, 200u, 0u, XRING_IOC_PULL_NONE, 2u, 125u },
        { "PAD_GPIO_122", 122u, XRING_APIN_GRP_PA_ENABLE, 1u, 3u, 132u, 240u, 0u, XRING_IOC_PULL_NONE, 2u, 137u },
        /* PA shared reset (155): NS (<0x800), func=0 GPIO */
        { "PAD_GPIO_155", 155u, XRING_APIN_GRP_PA_RESET,  0u, 3u,  92u,  92u, 0u, XRING_IOC_PULL_NONE, 2u, 170u },
        /* CS47L92 reset (081): NS (<0x800), func=0 GPIO */
        { "PAD_GPIO_081",  81u, XRING_APIN_GRP_CDC_RESET, 0u, 3u,  16u,  16u, 0u, XRING_IOC_PULL_NONE, 2u,  96u },
        /* CS35L43 NS IRQs (BRL=006, BLH=025, TRL=026, BLL=040): NS (<0x800), func=0 GPIO */
        { "PAD_GPIO_006",   6u, XRING_APIN_GRP_PA_IRQ_NS, 4u, 5u,  48u,  48u, 0u, XRING_IOC_PULL_UP,   1u,   6u },
        { "PAD_GPIO_025",  25u, XRING_APIN_GRP_PA_IRQ_NS, 4u, 5u, 124u, 124u, 0u, XRING_IOC_PULL_UP,   1u,  25u },
        { "PAD_GPIO_026",  26u, XRING_APIN_GRP_PA_IRQ_NS, 4u, 5u, 128u, 128u, 0u, XRING_IOC_PULL_UP,   1u,  26u },
        { "PAD_GPIO_040",  40u, XRING_APIN_GRP_PA_IRQ_NS, 4u, 5u, 184u, 184u, 0u, XRING_IOC_PULL_UP,   1u,  40u },
        /* CS35L43 Secure IRQs (TLH=069, TLL=070): SECURE (>=0x800 -> FF-A xsp1=0x8001!) */
        { "PAD_GPIO_069",  69u, XRING_APIN_GRP_PA_IRQ_SEC, 4u, 5u, 2120u, 2120u, 0u, XRING_IOC_PULL_UP, 1u,  69u },
        { "PAD_GPIO_070",  70u, XRING_APIN_GRP_PA_IRQ_SEC, 4u, 5u, 2124u, 2124u, 0u, XRING_IOC_PULL_UP, 1u,  70u },
        /* CS47L92 Secure IRQ (061): SECURE (>=0x800 -> FF-A xsp1=0x8001!) */
        { "PAD_GPIO_061",  61u, XRING_APIN_GRP_CDC_IRQ_SEC, 4u, 5u, 2108u, 2108u, 0u, XRING_IOC_PULL_UP, 1u, 61u },
        /* Auxiliary I2S0/5 & I2S1/6: NS (<0x800), func=2 */
        { "PAD_GPIO_052",  52u, XRING_APIN_GRP_I2S5_AUX,  4u, 5u, 228u, 228u, 2u, XRING_IOC_PULL_NONE, 4u,  52u },
        { "PAD_GPIO_053",  53u, XRING_APIN_GRP_I2S5_AUX,  4u, 5u, 232u, 232u, 2u, XRING_IOC_PULL_NONE, 4u,  53u },
        { "PAD_GPIO_054",  54u, XRING_APIN_GRP_I2S5_AUX,  4u, 5u, 236u, 236u, 2u, XRING_IOC_PULL_NONE, 4u,  54u },
        { "PAD_GPIO_066",  66u, XRING_APIN_GRP_I2S5_AUX,  4u, 5u, 276u, 276u, 2u, XRING_IOC_PULL_NONE, 4u,  66u },
        { "PAD_GPIO_031",  31u, XRING_APIN_GRP_I2S6_AUX,  4u, 5u, 148u, 148u, 2u, XRING_IOC_PULL_NONE, 4u,  31u },
        { "PAD_GPIO_032",  32u, XRING_APIN_GRP_I2S6_AUX,  4u, 5u, 152u, 152u, 2u, XRING_IOC_PULL_NONE, 4u,  32u }
    };
    return kPins;
}

static inline const xring_audio_pin_entry_t *xring_audio_pin_find(uint16_t pad_id)
{
    const xring_audio_pin_entry_t *tbl = xring_audio_pin_table();
    for (uint32_t i = 0u; i < XRING_AUDIO_PIN_COUNT; ++i) {
        if (tbl[i].pad_id == pad_id) {
            return &tbl[i];
        }
    }
    return NULL;
}

static inline bool xring_apinctrl_reg_is_secure(uint16_t reg_off)
{
    return reg_off >= XRING_PIN_NS_SIZE_LIMIT;
}

static inline void xring_apinctrl_init(xring_audio_pinctrl_t *pc,
                                       xring_apin_mmio_rd32_fn rd32,
                                       xring_apin_mmio_wr32_fn wr32,
                                       void *mmio_ctx,
                                       struct XringFfaClient *ffa,
                                       bool ro_only)
{
    if (pc == NULL) {
        return;
    }
    pc->mmio_rd32 = rd32;
    pc->mmio_wr32 = wr32;
    pc->mmio_ctx = mmio_ctx;
    pc->ffa = ffa;
    pc->ro_only = ro_only;
    pc->ns_reads = 0u;
    pc->ns_writes = 0u;
    pc->ffa_reads = 0u;
    pc->ffa_writes = 0u;
}

/* Unified MUX read: < 0x800 -> NS MMIO; >= 0x800 -> FF-A xsp1=0x8001 (RED-1). */
static inline xring_apin_status_t xring_apinctrl_get_mux(xring_audio_pinctrl_t *pc,
                                                         const xring_audio_pin_entry_t *pin,
                                                         uint32_t *out_raw)
{
    if (pc == NULL || pin == NULL || out_raw == NULL ||
        pin->mux_tile >= XRING_PIN_TILE_COUNT || (pin->mux_reg & 3u) != 0u) {
        return XRING_APIN_ERR_ARG;
    }
    if (xring_apinctrl_reg_is_secure(pin->mux_reg)) {
        if (pc->ffa == NULL || !pc->ffa->initialized) {
            return XRING_APIN_ERR_SECURITY_FENCE;
        }
        uint32_t v = 0u;
        int rc = xring_ffa_ioc_func_get(pc->ffa, (uint32_t)pin->pad_id, &v);
        if (rc != 0) {
            return XRING_APIN_ERR_FFA;
        }
        pc->ffa_reads++;
        *out_raw = v;
        return XRING_APIN_OK;
    }
    if (pc->mmio_rd32 == NULL) {
        return XRING_APIN_ERR_MMIO_MISSING;
    }
    *out_raw = pc->mmio_rd32(pc->mmio_ctx, pin->mux_tile, pin->mux_reg);
    pc->ns_reads++;
    return XRING_APIN_OK;
}

/* Unified MUX write: enforces ro_only and RED-1 (<0x800 NS vs >=0x800 FF-A). */
static inline xring_apin_status_t xring_apinctrl_set_mux(xring_audio_pinctrl_t *pc,
                                                         const xring_audio_pin_entry_t *pin,
                                                         uint8_t func_val)
{
    if (pc == NULL || pin == NULL || func_val > 7u ||
        pin->mux_tile >= XRING_PIN_TILE_COUNT || (pin->mux_reg & 3u) != 0u) {
        return XRING_APIN_ERR_ARG;
    }
    if (pc->ro_only) {
        return XRING_APIN_ERR_RO_BLOCKED;
    }
    uint32_t cur = 0u;
    xring_apin_status_t st = xring_apinctrl_get_mux(pc, pin, &cur);
    if (st != XRING_APIN_OK) {
        return st;
    }
    uint32_t next = (cur & ~XRING_IOC_MUX_SEL_MASK) | ((uint32_t)func_val & XRING_IOC_MUX_SEL_MASK);
    if (xring_apinctrl_reg_is_secure(pin->mux_reg)) {
        if (pc->ffa == NULL || !pc->ffa->initialized) {
            return XRING_APIN_ERR_SECURITY_FENCE;
        }
        if (xring_ffa_ioc_func_set(pc->ffa, (uint32_t)pin->pad_id, next) != 0) {
            return XRING_APIN_ERR_FFA;
        }
        pc->ffa_writes++;
        return XRING_APIN_OK;
    }
    if (pc->mmio_wr32 == NULL) {
        return XRING_APIN_ERR_MMIO_MISSING;
    }
    pc->mmio_wr32(pc->mmio_ctx, pin->mux_tile, pin->mux_reg, next);
    pc->ns_writes++;
    return XRING_APIN_OK;
}

/* Unified CFG read: < 0x800 -> NS MMIO; >= 0x800 -> FF-A xsp1=0x8001 (RED-1). */
static inline xring_apin_status_t xring_apinctrl_get_cfg(xring_audio_pinctrl_t *pc,
                                                         const xring_audio_pin_entry_t *pin,
                                                         uint32_t *out_raw)
{
    if (pc == NULL || pin == NULL || out_raw == NULL ||
        pin->cfg_tile >= XRING_PIN_TILE_COUNT || (pin->cfg_reg & 3u) != 0u) {
        return XRING_APIN_ERR_ARG;
    }
    if (xring_apinctrl_reg_is_secure(pin->cfg_reg)) {
        if (pc->ffa == NULL || !pc->ffa->initialized) {
            return XRING_APIN_ERR_SECURITY_FENCE;
        }
        uint32_t v = 0u;
        int rc = xring_ffa_ioc_cfg_get(pc->ffa, (uint32_t)pin->pad_id, &v);
        if (rc != 0) {
            return XRING_APIN_ERR_FFA;
        }
        pc->ffa_reads++;
        *out_raw = v;
        return XRING_APIN_OK;
    }
    if (pc->mmio_rd32 == NULL) {
        return XRING_APIN_ERR_MMIO_MISSING;
    }
    *out_raw = pc->mmio_rd32(pc->mmio_ctx, pin->cfg_tile, pin->cfg_reg);
    pc->ns_reads++;
    return XRING_APIN_OK;
}

/* Unified CFG write (pull + drive strength): enforces ro_only and RED-1. */
static inline xring_apin_status_t xring_apinctrl_set_cfg(xring_audio_pinctrl_t *pc,
                                                         const xring_audio_pin_entry_t *pin,
                                                         uint8_t pull,
                                                         uint8_t ds)
{
    if (pc == NULL || pin == NULL || pull > 3u || ds > 15u ||
        pin->cfg_tile >= XRING_PIN_TILE_COUNT || (pin->cfg_reg & 3u) != 0u) {
        return XRING_APIN_ERR_ARG;
    }
    if (pc->ro_only) {
        return XRING_APIN_ERR_RO_BLOCKED;
    }
    uint32_t cur = 0u;
    xring_apin_status_t st = xring_apinctrl_get_cfg(pc, pin, &cur);
    if (st != XRING_APIN_OK) {
        return st;
    }
    uint32_t next = (cur & ~(XRING_IOC_CFG_PULL_MASK | XRING_IOC_CFG_DS_MASK))
                  | (((uint32_t)pull & 0x3u) << XRING_IOC_CFG_PULL_SHIFT)
                  | (((uint32_t)ds & 0xFu) << XRING_IOC_CFG_DS_SHIFT);
    if (xring_apinctrl_reg_is_secure(pin->cfg_reg)) {
        if (pc->ffa == NULL || !pc->ffa->initialized) {
            return XRING_APIN_ERR_SECURITY_FENCE;
        }
        if (xring_ffa_ioc_cfg_set(pc->ffa, (uint32_t)pin->pad_id, next) != 0) {
            return XRING_APIN_ERR_FFA;
        }
        pc->ffa_writes++;
        return XRING_APIN_OK;
    }
    if (pc->mmio_wr32 == NULL) {
        return XRING_APIN_ERR_MMIO_MISSING;
    }
    pc->mmio_wr32(pc->mmio_ctx, pin->cfg_tile, pin->cfg_reg, next);
    pc->ns_writes++;
    return XRING_APIN_OK;
}

/* Apply target mux + electrical config for all pins belonging to a functional group. */
static inline xring_apin_status_t xring_apinctrl_apply_group(xring_audio_pinctrl_t *pc,
                                                             xring_audio_pin_group_t grp,
                                                             uint32_t *out_applied)
{
    if (pc == NULL) {
        return XRING_APIN_ERR_ARG;
    }
    if (pc->ro_only) {
        return XRING_APIN_ERR_RO_BLOCKED;
    }
    const xring_audio_pin_entry_t *tbl = xring_audio_pin_table();
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < XRING_AUDIO_PIN_COUNT; ++i) {
        if (tbl[i].group_id != (uint8_t)grp) {
            continue;
        }
        xring_apin_status_t st = xring_apinctrl_set_mux(pc, &tbl[i], tbl[i].target_func);
        if (st != XRING_APIN_OK) {
            return st;
        }
        st = xring_apinctrl_set_cfg(pc, &tbl[i], tbl[i].target_pull, tbl[i].target_ds);
        if (st != XRING_APIN_OK) {
            return st;
        }
        count++;
    }
    if (out_applied != NULL) {
        *out_applied = count;
    }
    return (count > 0u) ? XRING_APIN_OK : XRING_APIN_ERR_NOT_FOUND;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_AUDIO_PINCTRL_CORE_H */
