/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringCs35l43RegCore.h — Pure C11 Freestanding 32-bit Big-Endian I2C Register Codec,
 *                         O81A 6-Amp CS35L43 Table & Program Runner, CS47L92 Probe Codec,
 *                         and Audio Pinmux / PERI_CRG / Regulator Security Fence Verifier.
 *
 * Verified verbatim against:
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/01-audio-audit.md (§2.1, §2.2, §2.5, §4.2, §5.2)
 *   - scratch/audit-sources/audio/sheng-main/package/ShengCs35l43.{h,c}
 *   - scratch/audit-sources/audio/android/xring-modules/drivers/audio/asoc/codec/xring_pa/cs35l43/cs35l43.{h,c}
 *   - references/violin-v-oss/xring-modules/drivers/audio/asoc/codec/xring_codec/madera/mfd/{madera-core.c,cs47l92-tables.c}
 *   - references/violin-v-oss/platform/O1/pmic/pmic_regulator_op.h (MLDO8 = XR_REGL_UNSEC, id=28)
 *   - source/UniXNU-xring-o1-common/drivers/XringI2c/XringI2c.cpp (PERI_CRG + DW_apb_i2c IC_DATA_CMD)
 *   - outputs/device-baseline-20261124/running-fdt.dts (O81A 6x cs35l43 + cs47l92@1a)
 *
 * Hard Hardware & Security Fences:
 *   - RED-1: IOC/IOM offsets >= 0x800 (I2C2 PAD_GPIO_227/228 @ HSS2 0x810/0x814,
 *            CS47L92 IRQ PAD_GPIO_061 @ LPIS 0x83C, TLH/TLL IRQ PAD_GPIO_069/070 @ LPIS 0x848/0x84C)
 *            MUST route through ARM FF-A xsp1 (0x8001), NEVER NS direct MMIO!
 *   - RED-3: I2C0/I2C1/I2C2 require PERI_CRG CLKGT1/2_RO & RST1/2_RO bits 0/1/2 all set.
 *   - RED-5: O81A CS35L43 MUST use gpio2-src-sel = 2 (Open-Drain Active-Low, NOT sheng's 4!),
 *            asp-sdout-hiz = 3 (tristate unused SDOUT slots), bst-ipk-ma = 4000 (0x40),
 *            and gain capped <= 18 dB with soft-mute helper.
 */
#ifndef XRING_CS35L43_REG_CORE_H
#define XRING_CS35L43_REG_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- CS35L43 Register Map (cs35l43.h & ShengCs35l43.h) ---- */
#define XRING_CS35_DEVID                 0x00000000u
#define XRING_CS35_REVID                 0x00000004u
#define XRING_CS35_SFT_RESET             0x00000020u
#define XRING_CS35_TEST_KEY              0x00000040u
#define XRING_CS35_GLOBAL_ENABLES        0x00002014u
#define XRING_CS35_BLOCK_ENABLES         0x00002018u
#define XRING_CS35_BLOCK_ENABLES2        0x0000201Cu
#define XRING_CS35_TST_OSC               0x00002084u
#define XRING_CS35_GPIO_PAD_CONTROL      0x0000242Cu
#define XRING_CS35_REFCLK_INPUT          0x00002C04u
#define XRING_CS35_GLOBAL_SAMPLE_RATE    0x00002C0Cu
#define XRING_CS35_FS_MON_0              0x00002D10u
#define XRING_CS35_BST_IPK_CTL           0x00003808u
#define XRING_CS35_BST_RSVD_1            0x00003850u
#define XRING_CS35_ASP_ENABLES1          0x00004800u
#define XRING_CS35_ASP_CONTROL2          0x00004808u
#define XRING_CS35_ASP_CONTROL3          0x0000480Cu
#define XRING_CS35_ASP_FRAME_CONTROL5    0x00004820u
#define XRING_CS35_ASP_DATA_CONTROL5     0x00004840u
#define XRING_CS35_DACPCM1_INPUT         0x00004C00u
#define XRING_CS35_AMP_CTRL              0x00006000u
#define XRING_CS35_VPBR_CONFIG           0x00006404u
#define XRING_CS35_AMP_GAIN              0x00006C04u
#define XRING_CS35_TST_DAC_MSM_CONFIG    0x00007404u
#define XRING_CS35_ALIVE_DCIN_WD         0x00007424u
#define XRING_CS35_IRQ1_EINT_1           0x00010010u
#define XRING_CS35_IRQ1_EINT_2           0x00010014u
#define XRING_CS35_IRQ1_MASK_1           0x00010110u
#define XRING_CS35_IRQ1_MASK_2           0x00010114u
#define XRING_CS35_IRQ1_MASK_3           0x00010118u

/* CS35L43 Field Constants (cs35l43.h) */
#define XRING_CS35_GP2_CTRL_MASK         0x07000000u
#define XRING_CS35_GP2_CTRL_SHIFT        24u
#define XRING_CS35_GP2_OPEN_DRAIN_LO     2u /* O81A REQUIRED (running-fdt.dts: gpio2-src-sel = 2) */
#define XRING_CS35_GP2_PUSH_PULL_LO      4u /* sheng value — FORBIDDEN on O81A! */

#define XRING_CS35_ASP_SDOUT_HIZ_MASK    0x00000003u
#define XRING_CS35_O81A_ASP_SDOUT_HIZ    3u /* Required for shared multi-amp SDOUT */
#define XRING_CS35_O81A_BST_IPK_MA       4000u
#define XRING_CS35_O81A_BST_IPK_REG      (((XRING_CS35_O81A_BST_IPK_MA - 1600u) / 50u) + 0x10u) /* 0x40 */
#define XRING_CS35_O81A_MAX_GAIN_DB      18u
#define XRING_CS35_INPUT_SRC_ZERO        0x00u
#define XRING_CS35_INPUT_SRC_ASPRX1      0x08u

#define XRING_CS35_EINT2_PLL_LOCK        0x00000001u
#define XRING_CS35_EINT2_PLL_UNLOCK      0x00000008u
#define XRING_CS35_EINT1_ERRORS          0x1C400000u

/*
 * CS35L43 DEVID encodings: Cirrus 32-bit Halo amplifiers report 20-bit/24-bit part code
 * (cs35l43.c:3687 logs raw DEVID; Phase-0B live RO probe pins exact O81A nibble alignment).
 */
#define XRING_CS35_DEVID_MASK            0x00FFFFFFu
#define XRING_CS35_DEVID_20BIT           0x00035A43u
#define XRING_CS35_DEVID_24BIT           0x0035A430u

/* CS47L92 Madera Codec constants (madera-core.c:39, cs47l92-tables.c) */
#define XRING_CS47L92_I2C_ADDR           0x1Au
#define XRING_CS47L92_REG_SW_RESET       0x00000000u
#define XRING_CS47L92_SILICON_ID         0x6371u

/* DW APB I2C Command Bits (XringI2c.cpp:48-51, O1 IC_EMPTYFIFO_HOLD_MASTER_EN) */
#define XRING_DW_I2C_CMD_READ            0x100u
#define XRING_DW_I2C_CMD_STOP            0x200u
#define XRING_DW_I2C_CMD_RESTART         0x400u

/* I2C Bus & PERI_CRG Physical Addresses */
#define XRING_I2C0_BASE                  0xEC100000ULL
#define XRING_I2C1_BASE                  0xEC101000ULL
#define XRING_I2C2_BASE                  0xEC102000ULL
#define XRING_PERI_CRG_BASE              0xEC001000ULL
#define XRING_PERI_CRG_CLKGT1_RO         0x0018u
#define XRING_PERI_CRG_CLKGT2_RO         0x0028u
#define XRING_PERI_CRG_RST1_RO           0x0118u
#define XRING_PERI_CRG_RST2_RO           0x0128u

/* Pinmux Security Fence Constants (01-audio-audit.md §2.2(B), XringFfaCore.h) */
#define XRING_IOC_NS_LIMIT               0x0800u
#define XRING_FFA_XSP1_PART_ID           0x8001u
#define XRING_FFA_FID_IOC_CFG_GET        0xC3001D00ULL
#define XRING_FFA_FID_IOC_CFG_SET        0xC3001D01ULL
#define XRING_FFA_FID_IOC_FUNC_GET       0xC3001D02ULL
#define XRING_FFA_FID_IOC_FUNC_SET       0xC3001D03ULL

/* PMIC Regulator Security Constants (pmic_regulator_op.h:106) */
#define XRING_PMIC_MLDO8_ID              28u /* 0x1C */
#define XRING_PMIC_REGL_UNSEC            0u
#define XRING_PMIC_REGL_SEC              1u
#define XRING_PMIC_MLDO8_MIN_MV          1650u
#define XRING_PMIC_MLDO8_MAX_MV          1960u
#define XRING_PMIC_MLDO8_NOM_MV          1800u
#define XRING_SPMI_NS_LIMIT              0x2000u

#define XRING_O81A_CS35_AMPS             6u
#define XRING_CS35_MAX_STEPS             44u

typedef enum {
    XRING_CS35_OK = 0,
    XRING_CS35_ERR_ARG = -1,
    XRING_CS35_ERR_BOARD_POLICY = -2,
    XRING_CS35_ERR_DEVID = -3,
    XRING_CS35_ERR_RO_WRITE_BLOCKED = -4,
    XRING_CS35_ERR_IO = -5,
    XRING_CS35_ERR_SECURITY_FENCE = -6,
    XRING_CS35_ERR_CRG_GATED = -7
} xring_cs35_status_t;

typedef enum {
    XRING_CS35_OP_WRITE = 1,
    XRING_CS35_OP_UPDATE = 2,
    XRING_CS35_OP_READ = 3,
    XRING_CS35_OP_DELAY_MS = 4
} xring_cs35_op_t;

typedef struct {
    uint8_t  op;
    uint32_t reg;
    uint32_t mask;
    uint32_t value;
} xring_cs35_step_t;

typedef struct {
    const char *name;
    uint8_t  i2c_bus;       /* 0 = I2C0@0xEC100000, 1 = I2C1@0xEC101000 */
    uint8_t  i2c_addr;      /* 7-bit address: 0x40..0x42 */
    uint8_t  chan_id;       /* DTS sound-channel: 0 or 1 */
    uint8_t  asprx1_slot;   /* XR_TDM7_RX slot 0..3 */
    uint8_t  asprx2_slot;   /* XR_TDM7_RX slot 4..7 */
    uint8_t  asptx1_slot;   /* TX telemetry slot 0..3 */
    bool     asptx1_dsp;    /* true = DSP, false = Zero */
    uint16_t irq_gpio;      /* PAD_GPIO index */
    uint16_t irq_ioc_off;   /* IOC/IOM offset in LPIS_IOC/IOM */
    bool     irq_requires_ffa;
} xring_o81a_amp_desc_t;

typedef struct {
    uint8_t  asprx1_slot;
    uint8_t  asprx2_slot;
    uint8_t  gpio2_src_sel; /* MUST be 2 (Open-Drain Active-Low) on O81A */
    uint8_t  asp_sdout_hiz; /* MUST be 3 on O81A */
    uint16_t bst_ipk_ma;    /* MUST be 4000 mA on O81A */
    uint8_t  gain_db;       /* <= 18 dB */
    uint8_t  word_bits;     /* 24 for O81A TDM7, 16 supported */
    uint8_t  slot_bits;     /* 32 for O81A TDM7, 16 supported */
} xring_cs35_init_cfg_t;

typedef enum {
    XRING_PIN_ROUTE_NS_MMIO = 0,
    XRING_PIN_ROUTE_SECURE_FFA_XSP1 = 1
} xring_pin_route_t;

typedef struct {
    const char *name;
    uint16_t gpio_idx;
    uint8_t  ioc_tile;
    uint8_t  iom_tile;
    uint16_t cfg_reg_off;
    uint16_t mux_reg_off;
} xring_audio_pin_desc_t;

typedef struct {
    uint8_t  reg_id;
    uint8_t  sec_attr;      /* XRING_PMIC_REGL_UNSEC (0) or XRING_PMIC_REGL_SEC (1) */
    uint16_t min_mv;
    uint16_t max_mv;
    uint16_t spmi_addr;
} xring_pmic_regl_desc_t;

/* Abstracted I2C wire transfer callback: writes tx[0..tx_len), optionally reads rx[0..rx_len) */
typedef int (*xring_cs35_i2c_xfer_fn)(void *ctx,
                                      uint8_t bus,
                                      uint8_t addr7,
                                      const uint8_t *tx,
                                      size_t tx_len,
                                      uint8_t *rx,
                                      size_t rx_len);
typedef void (*xring_cs35_delay_ms_fn)(void *ctx, uint32_t ms);

/* ---- 32-bit Big-Endian Wire Framing Codec (CS35L43 & CS47L92) ---- */

static inline void xring_be32_pack(uint8_t out[4], uint32_t v)
{
    out[0] = (uint8_t)((v >> 24) & 0xFFu);
    out[1] = (uint8_t)((v >> 16) & 0xFFu);
    out[2] = (uint8_t)((v >> 8) & 0xFFu);
    out[3] = (uint8_t)(v & 0xFFu);
}

static inline uint32_t xring_be32_unpack(const uint8_t in[4])
{
    return ((uint32_t)in[0] << 24)
         | ((uint32_t)in[1] << 16)
         | ((uint32_t)in[2] << 8)
         | (uint32_t)in[3];
}

static inline void xring_be16_pack(uint8_t out[2], uint16_t v)
{
    out[0] = (uint8_t)((v >> 8) & 0xFFu);
    out[1] = (uint8_t)(v & 0xFFu);
}

static inline uint16_t xring_be16_unpack(const uint8_t in[2])
{
    return (uint16_t)(((uint16_t)in[0] << 8) | (uint16_t)in[1]);
}

/* CS35L43 & CS47L92 32-bit register framing: 4-byte BE reg addr + 4-byte BE value */
static inline void xring_cs35_encode_write32(uint32_t reg, uint32_t val, uint8_t out8[8])
{
    xring_be32_pack(out8, reg);
    xring_be32_pack(out8 + 4u, val);
}

static inline void xring_cs35_encode_read_addr(uint32_t reg, uint8_t out4[4])
{
    xring_be32_pack(out4, reg);
}

/* CS47L92 16-bit register framing: 4-byte BE reg addr + 2-byte BE value */
static inline void xring_cs47_encode_write16(uint32_t reg, uint16_t val16, uint8_t out6[6])
{
    xring_be32_pack(out6, reg);
    xring_be16_pack(out6 + 4u, val16);
}

/*
 * DW APB I2C IC_DATA_CMD sequence builders for XRING O1 (IC_EMPTYFIFO_HOLD_MASTER_EN):
 *   Write32: 8 TX bytes, last byte carries STOP (0x200).
 *   Read32:  4 TX addr bytes, then 4 RX cmd words (first RX carries RESTART 0x400, last carries STOP 0x200).
 *   Read16:  4 TX addr bytes, then 2 RX cmd words (first RX carries RESTART 0x400, last carries STOP 0x200).
 */
static inline void xring_dw_i2c_build_be32_write_cmds(uint32_t reg, uint32_t val, uint32_t out_cmds[8])
{
    uint8_t raw[8];
    xring_cs35_encode_write32(reg, val, raw);
    for (uint32_t i = 0u; i < 8u; ++i) {
        out_cmds[i] = (uint32_t)raw[i] | ((i == 7u) ? XRING_DW_I2C_CMD_STOP : 0u);
    }
}

static inline void xring_dw_i2c_build_be32_read_cmds(uint32_t reg, uint32_t out_cmds[8])
{
    uint8_t addr[4];
    xring_cs35_encode_read_addr(reg, addr);
    for (uint32_t i = 0u; i < 4u; ++i) {
        out_cmds[i] = (uint32_t)addr[i];
    }
    out_cmds[4] = XRING_DW_I2C_CMD_READ | XRING_DW_I2C_CMD_RESTART;
    out_cmds[5] = XRING_DW_I2C_CMD_READ;
    out_cmds[6] = XRING_DW_I2C_CMD_READ;
    out_cmds[7] = XRING_DW_I2C_CMD_READ | XRING_DW_I2C_CMD_STOP;
}

static inline void xring_dw_i2c_build_be32_read16_cmds(uint32_t reg, uint32_t out_cmds[6])
{
    uint8_t addr[4];
    xring_cs35_encode_read_addr(reg, addr);
    for (uint32_t i = 0u; i < 4u; ++i) {
        out_cmds[i] = (uint32_t)addr[i];
    }
    out_cmds[4] = XRING_DW_I2C_CMD_READ | XRING_DW_I2C_CMD_RESTART;
    out_cmds[5] = XRING_DW_I2C_CMD_READ | XRING_DW_I2C_CMD_STOP;
}

/* ---- Exact O81A 6-Amp Board Table (01-audio-audit.md §2.5(A)) ---- */

static inline const xring_o81a_amp_desc_t *xring_o81a_amp_table(void)
{
    static const xring_o81a_amp_desc_t kAmps[XRING_O81A_CS35_AMPS] = {
        { "BRL", 0u, 0x40u, 0u, 1u, 5u, 2u, true,   6u,   48u, false },
        { "BLL", 0u, 0x41u, 1u, 3u, 7u, 0u, false, 40u,  184u, false },
        { "BLH", 0u, 0x42u, 0u, 3u, 7u, 3u, true,  25u,  124u, false },
        { "TRL", 1u, 0x40u, 1u, 0u, 4u, 0u, false, 26u,  128u, false },
        { "TLH", 1u, 0x41u, 0u, 2u, 6u, 1u, true,  69u, 2120u, true  }, /* LPIS 0x848 >= 0x800 */
        { "TLL", 1u, 0x42u, 1u, 2u, 6u, 0u, true,  70u, 2124u, true  }  /* LPIS 0x84C >= 0x800 */
    };
    return kAmps;
}

static inline xring_cs35_init_cfg_t xring_o81a_amp_default_cfg(uint32_t amp_idx)
{
    const xring_o81a_amp_desc_t *t = xring_o81a_amp_table();
    uint32_t idx = (amp_idx < XRING_O81A_CS35_AMPS) ? amp_idx : 0u;
    xring_cs35_init_cfg_t cfg;
    cfg.asprx1_slot   = t[idx].asprx1_slot;
    cfg.asprx2_slot   = t[idx].asprx2_slot;
    cfg.gpio2_src_sel = XRING_CS35_GP2_OPEN_DRAIN_LO;
    cfg.asp_sdout_hiz = XRING_CS35_O81A_ASP_SDOUT_HIZ;
    cfg.bst_ipk_ma    = XRING_CS35_O81A_BST_IPK_MA;
    cfg.gain_db       = XRING_CS35_O81A_MAX_GAIN_DB;
    cfg.word_bits     = 24u;
    cfg.slot_bits     = 32u;
    return cfg;
}

/* Hard O81A board hardware safety policy validator (RED-5) */
static inline xring_cs35_status_t xring_cs35_validate_o81a_cfg(const xring_cs35_init_cfg_t *cfg)
{
    if (cfg == NULL) {
        return XRING_CS35_ERR_ARG;
    }
    if (cfg->gpio2_src_sel != XRING_CS35_GP2_OPEN_DRAIN_LO) {
        return XRING_CS35_ERR_BOARD_POLICY; /* Rejects sheng's push-pull (4)! */
    }
    if (cfg->asp_sdout_hiz != XRING_CS35_O81A_ASP_SDOUT_HIZ) {
        return XRING_CS35_ERR_BOARD_POLICY; /* Shared SDOUT requires Hi-Z = 3 */
    }
    if (cfg->bst_ipk_ma != XRING_CS35_O81A_BST_IPK_MA) {
        return XRING_CS35_ERR_BOARD_POLICY;
    }
    if (cfg->gain_db > XRING_CS35_O81A_MAX_GAIN_DB) {
        return XRING_CS35_ERR_BOARD_POLICY;
    }
    if (cfg->asprx1_slot >= 8u || cfg->asprx2_slot >= 8u) {
        return XRING_CS35_ERR_ARG;
    }
    if ((cfg->word_bits != 16u && cfg->word_bits != 24u && cfg->word_bits != 32u) ||
        (cfg->slot_bits != 16u && cfg->slot_bits != 24u && cfg->slot_bits != 32u) ||
        (cfg->word_bits > cfg->slot_bits)) {
        return XRING_CS35_ERR_ARG;
    }
    return XRING_CS35_OK;
}

/* ---- DEVID Verifiers ---- */

static inline bool xring_cs35_devid_is_valid(uint32_t raw_devid)
{
    if (raw_devid == 0x00000000u || raw_devid == 0xFFFFFFFFu) {
        return false;
    }
    uint32_t masked = raw_devid & XRING_CS35_DEVID_MASK;
    return (masked == XRING_CS35_DEVID_20BIT) || (masked == XRING_CS35_DEVID_24BIT);
}

static inline bool xring_cs47l92_devid_is_valid(uint16_t raw_id)
{
    return raw_id == XRING_CS47L92_SILICON_ID;
}

/* ---- Program Builders ---- */

static inline void xring_cs35_push(xring_cs35_step_t *out, uint32_t *n, uint8_t op, uint32_t reg, uint32_t mask, uint32_t val)
{
    if (*n < XRING_CS35_MAX_STEPS) {
        out[*n].op = op;
        out[*n].reg = reg;
        out[*n].mask = mask;
        out[*n].value = (op == XRING_CS35_OP_UPDATE) ? (val & mask) : val;
        (*n)++;
    }
}

/* Strictly read-only ID probe program: ZERO writes */
static inline uint32_t xring_cs35_ro_probe_program(xring_cs35_step_t *out)
{
    uint32_t n = 0u;
    if (out == NULL) {
        return 0u;
    }
    xring_cs35_push(out, &n, XRING_CS35_OP_READ, XRING_CS35_DEVID, 0u, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_READ, XRING_CS35_REVID, 0u, 0u);
    return n;
}

/* Full O81A CS35L43 init program enforcing RED-5 hardware values */
static inline xring_cs35_status_t xring_cs35_o81a_init_program(xring_cs35_step_t *out,
                                                               const xring_cs35_init_cfg_t *cfg,
                                                               uint32_t *out_count)
{
    if (out == NULL || out_count == NULL) {
        return XRING_CS35_ERR_ARG;
    }
    xring_cs35_status_t st = xring_cs35_validate_o81a_cfg(cfg);
    if (st != XRING_CS35_OK) {
        return st;
    }

    uint32_t n = 0u;
    /* 1. Read DEVID and REVID */
    xring_cs35_push(out, &n, XRING_CS35_OP_READ, XRING_CS35_DEVID, 0u, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_READ, XRING_CS35_REVID, 0u, 0u);
    /* 2. Vendor errata patch (cs35l43.c:3485-3488) */
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_TST_DAC_MSM_CONFIG, 0u, 0x11330000u);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_BST_RSVD_1, 0u, 0x50000802u);
    /* 3. Mask all IRQs in polling bring-up mode */
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_MASK_1, 0u, 0xFFFFFFFFu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_MASK_2, 0u, 0xFFFFFFFFu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_MASK_3, 0u, 0xFFFFFFFFu);
    /* 4. DC input watchdog ON, threshold 1 */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ALIVE_DCIN_WD, 0x7Fu, (1u << 1) | 1u);
    /* 5. O81A board parameters: BST_IPK=4000 mA (0x40), SDOUT_HIZ=3, GPIO2=2 (Open-Drain!), VPBR */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_BST_IPK_CTL, 0x7Fu, XRING_CS35_O81A_BST_IPK_REG);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_CONTROL3, XRING_CS35_ASP_SDOUT_HIZ_MASK, cfg->asp_sdout_hiz);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_GPIO_PAD_CONTROL, XRING_CS35_GP2_CTRL_MASK,
                    ((uint32_t)cfg->gpio2_src_sel) << XRING_CS35_GP2_CTRL_SHIFT);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_VPBR_CONFIG, 0x00FFFF1Fu,
                    (5u << 12) | (3u << 8) | 8u);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_BLOCK_ENABLES2, 0x1000u, 0x1000u);
    /* 6. Serial port: TDM/DSP_A slave, slot_bits width, word_bits sample width, 48 kHz */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_CONTROL2,
                    0xFF000000u | 0x700u | 0x40u | 0x10u | 0x4u | 0x1u,
                    ((uint32_t)cfg->slot_bits << 24) | (0u << 8)); /* fmt=0 DSP_A TDM, slave clocks */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_DATA_CONTROL5, 0x3Fu, cfg->word_bits);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_GLOBAL_SAMPLE_RATE, 0x1Fu, 0x03u); /* 48 kHz */
    /* 7. Routing & O81A ASPRX1/ASPRX2 slots, safe gain, 4 ms soft ramp */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_DACPCM1_INPUT, 0x3Fu, XRING_CS35_INPUT_SRC_ASPRX1);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_FRAME_CONTROL5, 0x3F3Fu,
                    ((uint32_t)cfg->asprx1_slot) | ((uint32_t)cfg->asprx2_slot << 8));
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_AMP_GAIN, 0x3E0u, ((uint32_t)cfg->gain_db) << 5);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_AMP_CTRL, 0x7u, 4u);

    *out_count = n;
    return XRING_CS35_OK;
}

static inline uint32_t xring_cs35_power_up_program(xring_cs35_step_t *out)
{
    uint32_t n = 0u;
    if (out == NULL) {
        return 0u;
    }
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_ENABLES1, 1u << 16, 1u << 16);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,  XRING_CS35_TEST_KEY, 0u, 0x55u);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,  XRING_CS35_TEST_KEY, 0u, 0xAAu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,  XRING_CS35_TST_OSC,  0u, 0x000F1AA0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,  XRING_CS35_TEST_KEY, 0u, 0xCCu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,  XRING_CS35_TEST_KEY, 0u, 0x33u);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,  XRING_CS35_GLOBAL_ENABLES, 0u, 1u);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_BLOCK_ENABLES, 1u, 1u);
    return n;
}

/* Soft-mute & safe power-down: route Zero input -> disable AMP -> TST_OSC -> wait 2 ms -> global off */
static inline uint32_t xring_cs35_soft_mute_power_down_program(xring_cs35_step_t *out)
{
    uint32_t n = 0u;
    if (out == NULL) {
        return 0u;
    }
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE,   XRING_CS35_DACPCM1_INPUT, 0x3Fu, XRING_CS35_INPUT_SRC_ZERO);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE,   XRING_CS35_BLOCK_ENABLES, 1u, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,    XRING_CS35_TEST_KEY, 0u, 0x55u);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,    XRING_CS35_TEST_KEY, 0u, 0xAAu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,    XRING_CS35_TST_OSC,  0u, 0x000F1AA3u);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,    XRING_CS35_TEST_KEY, 0u, 0xCCu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,    XRING_CS35_TEST_KEY, 0u, 0x33u);
    xring_cs35_push(out, &n, XRING_CS35_OP_DELAY_MS, 0u, 0u, 2u);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,    XRING_CS35_GLOBAL_ENABLES, 0u, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE,   XRING_CS35_ASP_ENABLES1, 1u << 16, 0u);
    return n;
}

/* Execute a CS35L43 step program over abstracted I2C callback; ro_only hard-blocks all writes! */
static inline xring_cs35_status_t xring_cs35_exec_program(xring_cs35_i2c_xfer_fn xfer,
                                                          xring_cs35_delay_ms_fn delay_ms,
                                                          void *ctx,
                                                          uint8_t bus,
                                                          uint8_t addr7,
                                                          const xring_cs35_step_t *steps,
                                                          uint32_t count,
                                                          bool ro_only,
                                                          uint32_t *out_reads,
                                                          uint32_t max_reads,
                                                          uint32_t *out_read_cnt)
{
    if (xfer == NULL || steps == NULL) {
        return XRING_CS35_ERR_ARG;
    }
    uint32_t rcnt = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        const xring_cs35_step_t *s = &steps[i];
        if (s->op == XRING_CS35_OP_DELAY_MS) {
            if (delay_ms != NULL) {
                delay_ms(ctx, s->value);
            }
            continue;
        }
        if (s->op == XRING_CS35_OP_READ) {
            uint8_t tx[4], rx[4] = {0};
            xring_cs35_encode_read_addr(s->reg, tx);
            if (xfer(ctx, bus, addr7, tx, 4u, rx, 4u) != 0) {
                return XRING_CS35_ERR_IO;
            }
            uint32_t val = xring_be32_unpack(rx);
            if (out_reads != NULL && rcnt < max_reads) {
                out_reads[rcnt] = val;
            }
            rcnt++;
            continue;
        }
        if (ro_only) {
            return XRING_CS35_ERR_RO_WRITE_BLOCKED;
        }
        if (s->op == XRING_CS35_OP_WRITE) {
            uint8_t tx[8];
            xring_cs35_encode_write32(s->reg, s->value, tx);
            if (xfer(ctx, bus, addr7, tx, 8u, NULL, 0u) != 0) {
                return XRING_CS35_ERR_IO;
            }
        } else if (s->op == XRING_CS35_OP_UPDATE) {
            uint8_t tx_r[4], rx[4] = {0};
            xring_cs35_encode_read_addr(s->reg, tx_r);
            if (xfer(ctx, bus, addr7, tx_r, 4u, rx, 4u) != 0) {
                return XRING_CS35_ERR_IO;
            }
            uint32_t cur = xring_be32_unpack(rx);
            uint32_t next = (cur & ~s->mask) | (s->value & s->mask);
            if (next != cur) {
                uint8_t tx_w[8];
                xring_cs35_encode_write32(s->reg, next, tx_w);
                if (xfer(ctx, bus, addr7, tx_w, 8u, NULL, 0u) != 0) {
                    return XRING_CS35_ERR_IO;
                }
            }
        } else {
            return XRING_CS35_ERR_ARG;
        }
    }
    if (out_read_cnt != NULL) {
        *out_read_cnt = rcnt;
    }
    return XRING_CS35_OK;
}

/* ---- Security Fence Verifiers: Pinmux IOC/IOM (<0x800 vs >=0x800), PERI_CRG, mldo8 ---- */

static inline xring_pin_route_t xring_audio_pin_route(uint16_t cfg_reg_off, uint16_t mux_reg_off)
{
    return (cfg_reg_off >= XRING_IOC_NS_LIMIT || mux_reg_off >= XRING_IOC_NS_LIMIT)
         ? XRING_PIN_ROUTE_SECURE_FFA_XSP1
         : XRING_PIN_ROUTE_NS_MMIO;
}

/* Reject direct NS MMIO access whenever offset >= 0x800 (RED-1). */
static inline xring_cs35_status_t xring_audio_pin_validate_direct_mmio(uint16_t reg_off)
{
    return (reg_off < XRING_IOC_NS_LIMIT) ? XRING_CS35_OK : XRING_CS35_ERR_SECURITY_FENCE;
}

static inline xring_cs35_status_t xring_audio_i2c_bus_pin_route(uint8_t i2c_bus, xring_pin_route_t *out_route)
{
    if (out_route == NULL) {
        return XRING_CS35_ERR_ARG;
    }
    if (i2c_bus == 0u) {
        /* I2C0: PAD_GPIO_116/117 -> PERIR_IOC(1) 0x6C/0x70, PERI_IOM(3) 0xD8/0xDC */
        *out_route = xring_audio_pin_route(0x70u, 0xDCu);
        return XRING_CS35_OK;
    }
    if (i2c_bus == 1u) {
        /* I2C1: PAD_GPIO_120/121 -> PERIR_IOC(1) 0x7C/0x80, PERI_IOM(3) 0xE8/0xEC */
        *out_route = xring_audio_pin_route(0x80u, 0xECu);
        return XRING_CS35_OK;
    }
    if (i2c_bus == 2u) {
        /* I2C2: PAD_GPIO_227/228 -> HSS2_IOC(6) 0x810/0x814, HSS2_IOM(7) 0x810/0x814 -> SECURE FF-A! */
        *out_route = xring_audio_pin_route(0x810u, 0x814u);
        return XRING_CS35_OK;
    }
    return XRING_CS35_ERR_ARG;
}

/* RED-3: Verify PERI_CRG CLKGT1/2_RO & RST1/2_RO bits 0/1/2 before touching I2C0/1/2 MMIO */
static inline xring_cs35_status_t xring_audio_i2c_check_crg_ungated(uint8_t i2c_bus,
                                                                    uint32_t clkgt1_ro,
                                                                    uint32_t clkgt2_ro,
                                                                    uint32_t rst1_ro,
                                                                    uint32_t rst2_ro)
{
    if (i2c_bus > 2u) {
        return XRING_CS35_ERR_ARG;
    }
    uint32_t bit = 1u << i2c_bus;
    if ((clkgt1_ro & bit) == 0u || (clkgt2_ro & bit) == 0u ||
        (rst1_ro & bit) == 0u || (rst2_ro & bit) == 0u) {
        return XRING_CS35_ERR_CRG_GATED;
    }
    return XRING_CS35_OK;
}

/* Verify PMIC regulator is XR_REGL_UNSEC and within NS SPMI < 0x2000 window (RED-2) */
static inline xring_cs35_status_t xring_audio_regulator_ns_fence(const xring_pmic_regl_desc_t *regl,
                                                                 uint16_t target_mv)
{
    if (regl == NULL) {
        return XRING_CS35_ERR_ARG;
    }
    if (regl->sec_attr != XRING_PMIC_REGL_UNSEC) {
        return XRING_CS35_ERR_SECURITY_FENCE;
    }
    if (regl->spmi_addr >= XRING_SPMI_NS_LIMIT) {
        return XRING_CS35_ERR_SECURITY_FENCE;
    }
    if (target_mv < regl->min_mv || target_mv > regl->max_mv) {
        return XRING_CS35_ERR_ARG;
    }
    return XRING_CS35_OK;
}

static inline xring_pmic_regl_desc_t xring_audio_mldo8_desc(uint16_t spmi_addr)
{
    xring_pmic_regl_desc_t d;
    d.reg_id = XRING_PMIC_MLDO8_ID;
    d.sec_attr = XRING_PMIC_REGL_UNSEC;
    d.min_mv = XRING_PMIC_MLDO8_MIN_MV;
    d.max_mv = XRING_PMIC_MLDO8_MAX_MV;
    d.spmi_addr = spmi_addr;
    return d;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_CS35L43_REG_CORE_H */
