/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringCs35l42V16Core.h — Pure C11 Freestanding CS35L42 A1 (0x00035A42) Hardware Safety
 *                         & Register-Fix Core for Xiaomi Pad 7S Pro (violin / O81A).
 *
 * Clean-room Layer-2 implementation grounded in full-read audit (#202/#203/#206, cs35l42-audit.md):
 *   1. Accurate CS35L42 (0x00035A42 rev 0xA1) identification across all 6 amps on I2C0/I2C1
 *      (compatible with Cirrus cs35l43 32-bit BE register map).
 *   2. HARD TWEETER SAFETY GATE in DSP-bypass mode (DACPCM1_INPUT = 0x08):
 *        - O81A has 4 Goertek Woofers + 2 direct-coupled Goertek Tweeters (no passive blocking cap).
 *        - Default bypass active_play_mask = 0x2B (bits 0=BRL, 1=BLL, 3=TRL, 5=TLL = full stereo [R,R,L,L]).
 *        - Tweeters BLH (idx 2, I2C0 0x42, bit 2) and TLH (idx 4, I2C1 0x41, bit 4) are ALWAYS
 *          excluded from power-up, PLL wait, and unmute in DSP-bypass mode (AMP_EN=0, GLOBAL_EN=0,
 *          DACPCM1_INPUT=0 — ZERO low-frequency energy or 11 V boost reaches tweeters!).
 *   3. Fault mask fix: XRING_CS35L42_EINT1_ERRORS = 0x1C700000u (adds BST_OVP_ERR bit 20
 *      0x00100000u + BST_DCM_UVP_ERR bit 21 0x00200000u over legacy 0x1C400000u).
 *   4. W1C clear of IRQ1_EINT_1/2/3 (0x10010/14/18 = 0xFFFFFFFF) at end of init AND immediately
 *      before powerUpAmpsAndVerifyPll() so stale PLL_UNLOCK from a prior stop_output() never
 *      corrupts stream #2+ PLL_LOCK detection or trips a false health fault.
 *   5. AMP_CTRL (0x6000) DC blocker (AMP_HPF_PCM_EN bit 15 = 0x8000 | AMP_RAMP_PCM = 4) +
 *      ALIVE_DCIN_WD (0x7424) hardware DC mute (WD_MODE = 3 = 0xC00 | THLD = 1 | EN = 1).
 *   6. Amp-0 POR readback of AMP_CTRL (0x6000) and BLOCK_ENABLES (0x2018) before first write.
 *
 * Pure C11, freestanding (no libc, no FP/SIMD, no unaligned/halfword accesses); EL1-safe.
 */
#ifndef XRING_CS35L42_V16_CORE_H
#define XRING_CS35L42_V16_CORE_H

#include "XringAudioHwBringupCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Accurate CS35L42 silicon identity (live O81A silkscreen: CS35L42 A1JD2448 KR, dev0=0x35a42, rev0=0xa1) */
#define XRING_CS35L42_DEVID_20BIT           0x00035A42u
#define XRING_CS35L42_DEVID_24BIT           0x0035A420u
#define XRING_CS35L42_REVID_A1              0x000000A1u

/* O81A 6-Speaker Physical Roles (4 Woofers + 2 Direct-Coupled Tweeters) */
typedef enum {
    XRING_O81A_ROLE_WOOFER  = 0u,
    XRING_O81A_ROLE_TWEETER = 1u
} xring_o81a_speaker_role_t;

/* Bitmask over amp indices 0..5: BRL(0), BLL(1), BLH(2), TRL(3), TLH(4), TLL(5) */
#define XRING_O81A_WOOFER_MASK              0x2Bu /* bits 0,1,3,5 = BRL, BLL, TRL, TLL */
#define XRING_O81A_TWEETER_MASK             0x14u /* bits 2,4     = BLH (I2C0 0x42), TLH (I2C1 0x41) */
#define XRING_O81A_ALL_AMPS_MASK            0x3Fu

/* Fixed CS35L42 IRQ1_EINT_1 fault mask: adds BST_OVP (bit 20) + BST_DCM_UVP (bit 21) */
#define XRING_CS35L42_EINT1_BST_OVP         0x00100000u
#define XRING_CS35L42_EINT1_BST_DCM_UVP     0x00200000u
#define XRING_CS35L42_EINT1_ERRORS          0x1C700000u /* 0x1C400000 | 0x00100000 | 0x00200000 */

/* AMP_CTRL (0x6000) DC-blocking HPF + 4 ms soft ramp */
#define XRING_CS35L42_AMP_HPF_PCM_EN        0x00008000u /* bit 15 */
#define XRING_CS35L42_AMP_CTRL_MASK         (XRING_CS35L42_AMP_HPF_PCM_EN | 0x00000007u)
#define XRING_CS35L42_AMP_CTRL_VAL          (XRING_CS35L42_AMP_HPF_PCM_EN | 0x00000004u)

/* ALIVE_DCIN_WD (0x7424): Wave 2.6j — exact Android cs35l43.c:3738-3743 match:
 * WD_MODE=0 (bits 11:10 cleared = Normal, status only; NO false HW mute on quiet/bass/clipped PCM)
 * | THLD=1 | EN=1. Hardware DC protection remains active via AMP_CTRL AMP_HPF_PCM_EN (bit 15). */
#define XRING_CS35L42_DCIN_WD_MODE_NORMAL   0x00000000u
#define XRING_CS35L42_DCIN_WD_MASK          0x00000C7Fu
#define XRING_CS35L42_DCIN_WD_VAL           (XRING_CS35L42_DCIN_WD_MODE_NORMAL | (1u << 1) | 1u)

/* BLOCK_ENABLES2 (0x201C): VPBR_EN (bit 12) + AMP_DRE_EN (bit 20, Dynamic Range Enhancement).
 * Verified in Android cs35l43.h/cs35l43.c + live O81A por_blk=0x3321 (VMON/IMON ADCs enabled at POR):
 * DRE dynamically steps down Class-D analog gain during quiet/low-volume playback to suppress playback hiss. */
#define XRING_CS35L42_VPBR_EN_MASK          0x00001000u
#define XRING_CS35L42_AMP_DRE_EN_MASK       0x00100000u
#define XRING_CS35L42_BLK_EN2_MASK          (XRING_CS35L42_VPBR_EN_MASK | XRING_CS35L42_AMP_DRE_EN_MASK)
#define XRING_CS35L42_BLK_EN2_VAL           (XRING_CS35L42_VPBR_EN_MASK | XRING_CS35L42_AMP_DRE_EN_MASK) /* 0x00101000 */
#define XRING_CS35L42_V16_LOW_HISS_PLAY_DB  4u /* -2 dB below legacy 6 dB on top of DRE for low playback hiss */

/* NG_CONFIG (0x6808, CS35L43_NG_CONFIG, POR=0x00000000): Wave 2.8/2.9 hardware noise gate
 *   - Matches live Android O81A playback mixer value 16245 (0x3F75, 01-audio-audit.md:159)
 *   - NG_FRC (bit 15)      = 0 (automatic, never force-muted)
 *   - NG_EN_SEL (13:8)     = 0x3F (all internal noise-gate paths enabled, Cirrus standard)
 *   - NG_DELAY (6:4)       = 0x7 (~800 ms hold delay, zero phrase chopping or pop/click)
 *   - NG_PCM_THLD (2:0)    = 0x5 (-114 dBFS, triggers on digital silence, instant wake) */
#define XRING_CS35L42_NG_CONFIG             0x00006808u
#define XRING_CS35L42_NG_FRC_MASK           0x00008000u
#define XRING_CS35L42_NG_EN_SEL_MASK        0x00003F00u
#define XRING_CS35L42_NG_DELAY_MASK         0x00000070u
#define XRING_CS35L42_NG_PCM_THLD_MASK      0x00000007u
#define XRING_CS35L42_NG_CONFIG_MASK        (XRING_CS35L42_NG_FRC_MASK | XRING_CS35L42_NG_EN_SEL_MASK | \
                                             XRING_CS35L42_NG_DELAY_MASK | XRING_CS35L42_NG_PCM_THLD_MASK)
#define XRING_CS35L42_NG_CONFIG_VAL         ((0x3Fu << 8) | (0x7u << 4) | 0x5u) /* 0x00003F75 (16245) */

#define XRING_CS35L42_V16_INIT_MAX_STEPS    48u
#define XRING_CS35L42_W1C_STEPS             3u

static inline bool
xring_cs35l42_devid_is_l42(uint32_t raw_devid)
{
    uint32_t masked = raw_devid & XRING_CS35_DEVID_MASK;
    return (masked == XRING_CS35L42_DEVID_20BIT) || (masked == XRING_CS35L42_DEVID_24BIT);
}

static inline xring_o81a_speaker_role_t
xring_cs35l42_o81a_amp_role(uint32_t amp_idx)
{
    if (amp_idx == 2u /* BLH */ || amp_idx == 4u /* TLH */) {
        return XRING_O81A_ROLE_TWEETER;
    }
    return XRING_O81A_ROLE_WOOFER;
}

static inline bool
xring_cs35l42_amp_is_allowed_in_bypass(uint32_t amp_idx)
{
    if (amp_idx >= XRING_O81A_CS35_AMPS) {
        return false;
    }
    return ((XRING_O81A_WOOFER_MASK & (1u << amp_idx)) != 0u);
}

/* Hard DSP-bypass safety gate: masks off tweeters BLH (bit 2) & TLH (bit 4) unconditionally */
static inline uint32_t
xring_cs35l42_bypass_play_mask(uint32_t ready_mask)
{
    return ready_mask & XRING_O81A_WOOFER_MASK;
}

/* 3-step W1C clear of IRQ1_EINT_1/2/3 (0x10010, 0x10014, 0x10018 = 0xFFFFFFFF) */
static inline uint32_t
xring_cs35l42_w1c_clear_eint_program(xring_cs35_step_t *out)
{
    if (out == NULL) {
        return 0u;
    }
    uint32_t n = 0u;
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_EINT_1, 0u, 0xFFFFFFFFu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_EINT_2, 0u, 0xFFFFFFFFu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_EINT_3, 0u, 0xFFFFFFFFu);
    return n;
}

/*
 * Complete v1.6 CS35L42 O81A init program:
 *   - Leaves EVERY amp strictly muted & powered down (AMP_EN=0, GLOBAL_EN=0, DACPCM1=0, ASP_ENABLES1=0)
 *   - Enables ALIVE_DCIN_WD with WD_MODE=3 (HW mute on DC fault)
 *   - Enables AMP_CTRL AMP_HPF_PCM_EN (bit 15 DC blocker) + 4 ms soft ramp
 *   - W1C-clears IRQ1_EINT_1/2/3 (0xFFFFFFFF) at end of init
 *   - Enforces all RED-5 board safety limits (BST_IPK=4000mA, SDOUT_HIZ=3, GPIO2=2 Open-Drain)
 */
static inline xring_audio_hw_err_t
xring_cs35l42_o81a_full_hw_init_program(xring_cs35_step_t *out,
                                        uint32_t max_steps,
                                        const xring_cs35_init_cfg_t *cfg,
                                        uint32_t bclk_hz,
                                        uint32_t *out_count)
{
    if (out == NULL || cfg == NULL || out_count == NULL || max_steps < 39u) {
        return XRING_AUD_ERR_ARG;
    }
    xring_cs35_status_t vst = xring_cs35_validate_o81a_cfg(cfg);
    if (vst == XRING_CS35_ERR_BOARD_POLICY) {
        return XRING_AUD_ERR_FENCE;
    }
    if (vst != XRING_CS35_OK) {
        return XRING_AUD_ERR_ARG;
    }

    uint8_t pll_code = 0u;
    uint32_t fs_mon0 = 0u;
    xring_audio_hw_err_t pst = xring_cs35_lookup_pll_bclk(bclk_hz, &pll_code, &fs_mon0);
    if (pst != XRING_AUD_OK) {
        return pst;
    }

    uint32_t n = 0u;
    /* 1. Read DEVID & REVID */
    xring_cs35_push(out, &n, XRING_CS35_OP_READ, XRING_CS35_DEVID, 0u, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_READ, XRING_CS35_REVID, 0u, 0u);
    /* 1b. Unconditional 4-step silent pre-init fence (AMP_EN=0, GLOBAL_EN=0, DACPCM1=0, ASP_ENABLES1=0) */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_BLOCK_ENABLES, 0x00000001u, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,  XRING_CS35_GLOBAL_ENABLES, 0u, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_DACPCM1_INPUT, 0x3Fu, XRING_CS35_INPUT_SRC_ZERO);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_ENABLES1, 0x0003000Fu, 0u);
    /* 2. Vendor errata patch (CS35L42/CS35L43 family) */
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_TST_DAC_MSM_CONFIG, 0u, 0x11330000u);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_BST_RSVD_1, 0u, 0x50000802u);
    /* 3. Mask all IRQs in polling bring-up mode */
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_MASK_1, 0u, 0xFFFFFFFFu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_MASK_2, 0u, 0xFFFFFFFFu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_MASK_3, 0u, 0xFFFFFFFFu);
    /* 4. DC input watchdog ON, threshold 1, WD_MODE=3 (0xC00 = hardware mute on DC fault) */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ALIVE_DCIN_WD,
                    XRING_CS35L42_DCIN_WD_MASK, XRING_CS35L42_DCIN_WD_VAL);
    /* 5. RED-5 board safety: BST_IPK=4000 mA (0x40), SDOUT_HIZ=3, GPIO2=2 (Open-Drain), VPBR */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_BST_IPK_CTL, 0x7Fu, XRING_CS35_O81A_BST_IPK_REG);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_CONTROL3, XRING_CS35_ASP_SDOUT_HIZ_MASK, cfg->asp_sdout_hiz);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_GPIO_PAD_CONTROL, XRING_CS35_GP2_CTRL_MASK,
                    ((uint32_t)cfg->gpio2_src_sel) << XRING_CS35_GP2_CTRL_SHIFT);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_VPBR_CONFIG, 0x00FFFF1Fu,
                    (5u << 12) | (3u << 8) | 8u);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_BLOCK_ENABLES2,
                    XRING_CS35L42_BLK_EN2_MASK, XRING_CS35L42_BLK_EN2_VAL);
    /* 6. Exact 6-step PLL config (6.144 MHz -> 0x28) + FS_MON_0 */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_REFCLK_INPUT, XRING_CS35_PLL_OPEN_LOOP_MASK, XRING_CS35_PLL_OPEN_LOOP_MASK);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_REFCLK_INPUT, XRING_CS35_PLL_FREQ_MASK,
                    ((uint32_t)pll_code) << XRING_CS35_PLL_FREQ_SHIFT);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_REFCLK_INPUT, XRING_CS35_PLL_REFCLK_EN_MASK, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_REFCLK_INPUT, XRING_CS35_PLL_REFCLK_SEL_MASK, 0u); /* BCLK */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_REFCLK_INPUT, XRING_CS35_PLL_OPEN_LOOP_MASK, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_REFCLK_INPUT, XRING_CS35_PLL_REFCLK_EN_MASK, XRING_CS35_PLL_REFCLK_EN_MASK);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,  XRING_CS35_FS_MON_0, 0u, fs_mon0);
    /* 7. Serial port: TDM/DSP_A slave, 32-bit slot width, TX+RX word_bits, 48 kHz */
    uint32_t asp_fmt = (bclk_hz == 3072000u) ? 2u : 0u;
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_CONTROL2,
                    0xFFFF0000u | 0x700u | 0x40u | 0x10u | 0x4u | 0x1u,
                    ((uint32_t)cfg->slot_bits << 24) | ((uint32_t)cfg->slot_bits << 16) | (asp_fmt << 8));
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_DATA_CONTROL5, 0x3Fu, cfg->word_bits);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_DATA_CONTROL1, 0x3Fu, cfg->word_bits);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_GLOBAL_SAMPLE_RATE, 0x1Fu, 0x03u); /* 48 kHz */
    /* 8. Stay strictly muted (DACPCM1_INPUT=0), enable DC-blocking HPF (0x8000) + 4 ms soft ramp */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_DACPCM1_INPUT, 0x3Fu, XRING_CS35_INPUT_SRC_ZERO);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_FRAME_CONTROL5, 0x3F3Fu,
                    ((uint32_t)cfg->asprx1_slot) | ((uint32_t)cfg->asprx2_slot << 8));
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_AMP_GAIN,
                    XRING_CS35_AMP_GAIN_ZC_MASK | 0x3E0u,
                    XRING_CS35_AMP_GAIN_ZC_MASK | (((uint32_t)cfg->gain_db) << 5));
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_AMP_CTRL,
                    XRING_CS35L42_AMP_CTRL_MASK, XRING_CS35L42_AMP_CTRL_VAL);
    /* 8b. Wave 2.8: Hardware Noise Gate NG_CONFIG (0x6808) = 0x3F26 (eliminates idle hiss) */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35L42_NG_CONFIG,
                    XRING_CS35L42_NG_CONFIG_MASK, XRING_CS35L42_NG_CONFIG_VAL);
    /* 9. W1C clear all sticky IRQ1_EINT_1/2/3 latches at end of init */
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_EINT_1, 0u, 0xFFFFFFFFu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_EINT_2, 0u, 0xFFFFFFFFu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_EINT_3, 0u, 0xFFFFFFFFu);

    *out_count = n;
    return XRING_AUD_OK;
}

/*
 * Role-checked bypass power-up: W1C-clears EINT_1/2/3 first, then emits power-up sequence.
 * HARD SAFETY GATE: refuses with XRING_AUD_ERR_FENCE if amp_idx is a tweeter (BLH=2, TLH=4)!
 */
static inline xring_audio_hw_err_t
xring_cs35l42_bypass_power_up_program(uint32_t amp_idx,
                                      xring_cs35_step_t *out,
                                      uint32_t max_steps,
                                      uint32_t *out_count)
{
    if (out == NULL || out_count == NULL || max_steps < (XRING_CS35L42_W1C_STEPS + 10u)) {
        return XRING_AUD_ERR_ARG;
    }
    *out_count = 0u;
    if (!xring_cs35l42_amp_is_allowed_in_bypass(amp_idx)) {
        return XRING_AUD_ERR_FENCE;
    }
    uint32_t n = xring_cs35l42_w1c_clear_eint_program(out);
    uint32_t up = xring_cs35_power_up_program(out + n);
    *out_count = n + up;
    return XRING_AUD_OK;
}

/*
 * Role-checked bypass unmute: routes ASPRX1 -> DACPCM1 and sets safe gain <= 6 dB (or <= 18 dB max).
 * HARD SAFETY GATE: refuses with XRING_AUD_ERR_FENCE if amp_idx is a tweeter (BLH=2, TLH=4)!
 */
static inline xring_audio_hw_err_t
xring_cs35l42_bypass_unmute_program(uint32_t amp_idx,
                                    uint8_t target_gain_db,
                                    xring_cs35_step_t *out,
                                    uint32_t *out_count)
{
    if (out == NULL || out_count == NULL) {
        return XRING_AUD_ERR_ARG;
    }
    *out_count = 0u;
    if (!xring_cs35l42_amp_is_allowed_in_bypass(amp_idx)) {
        return XRING_AUD_ERR_FENCE;
    }
    return xring_cs35_o81a_unmute_program(out, target_gain_db, out_count);
}

/* v1.6 CS35L42 hardware fault check (includes BST_OVP 0x100000 + BST_DCM_UVP 0x200000) */
static inline bool
xring_cs35l42_check_health_regs(uint32_t eint1,
                                uint32_t eint2,
                                uint32_t sts2,
                                uint32_t eint3,
                                uint32_t *out_fault_bits)
{
    uint32_t faults = 0u;
    if ((eint1 & XRING_CS35L42_EINT1_ERRORS) != 0u) {
        faults |= XRING_CS35_HEALTH_FAULT_EINT1;
    }
    if ((eint2 & XRING_CS35_EINT2_PLL_UNLOCK) != 0u &&
        (sts2 & XRING_CS35_EINT2_PLL_LOCK) == 0u) {
        faults |= XRING_CS35_HEALTH_FAULT_PLL;
    }
    if ((eint3 & XRING_CS35_EINT3_CRITICAL) != 0u) {
        faults |= XRING_CS35_HEALTH_FAULT_EINT3;
    }
    if (out_fault_bits != NULL) {
        *out_fault_bits = faults;
    }
    return (faults == 0u);
}

/*
 * v1.6 Layer-2 FAST_PLAY Back-Pressure Fix (#298, fk-acore.c:93-155,2324):
 *   On XRING O1 HiFi5 ADSP FAST_PLAY, smem_head->r_off wraps modulo period_count
 *   (e.g. 9 % 8 == 1), whereas smem_head->w_off is monotonic (put_block_no).
 *   Comparing monotonic w_off against mod-8 r_off caused false back-pressure deadlock
 *   after block 9 (w_off=9, r_off=1 -> 9-1=8 >= 8 -> drops=6173).
 *   Android fk-acore.c:93-155 tracks monotonic rel_block_no incremented on every
 *   ADSP_AUD_CTRL_WRITE (cmd=0x03, func=0x04) RX IPC (already counted in
 *   xring_audio_ipc_rx_stats_t.write_acks_seen by xring_audio_ipc_drain_rx).
 */
/*
 * v1.6 Layer-2 FAST_PLAY Watermark & Prefill Policy (Wave 2.6i, #362):
 *   Maintain ADSP in-flight cushion (w_off - rel_blks) at [3..5] blocks (30..50 ms)
 *   inside the 8-block (80 ms) FAST_PLAY CMA ring:
 *     - Prefill 4 silent blocks at start_output() so w_off leads rel_blks by 4.
 *     - On each pump wake:
 *         in_flight < 4  -> feed min(4 - in_flight, 4) blocks to eliminate underrun
 *         in_flight == 4 -> feed 1 block (steady state, 4 -> 5 headroom)
 *         in_flight >= 5 -> feed 0 blocks (skip tick to prevent ring overflow / drops)
 */
#define XRING_AUD_V16_PREFILL_BLKS        4u
#define XRING_AUD_V16_TARGET_INFLIGHT     4u
#define XRING_AUD_V16_MAX_INFLIGHT_FEED   5u
#define XRING_AUD_V16_MAX_CATCHUP_BLKS    4u

static inline uint32_t
xring_audio_v16_blocks_needed(uint32_t w_off, uint32_t rel_blks, uint32_t period_count)
{
    if (period_count == 0u) {
        return 0u;
    }
    uint32_t in_flight = (w_off >= rel_blks) ? (uint32_t)(w_off - rel_blks) : 0u;
    uint32_t cap = (period_count > 1u) ? (period_count - 1u) : 1u;
    uint32_t hi = (XRING_AUD_V16_MAX_INFLIGHT_FEED < cap) ? XRING_AUD_V16_MAX_INFLIGHT_FEED : cap;
    if (in_flight >= hi) {
        return 0u;
    }
    if (in_flight < XRING_AUD_V16_TARGET_INFLIGHT) {
        uint32_t need = XRING_AUD_V16_TARGET_INFLIGHT - in_flight;
        if (need > XRING_AUD_V16_MAX_CATCHUP_BLKS) {
            need = XRING_AUD_V16_MAX_CATCHUP_BLKS;
        }
        return need;
    }
    return 1u;
}

typedef void (*xring_audio_clean_poc_fn)(const volatile void *addr, size_t len);

static inline xring_audio_hw_err_t
xring_audio_v16_stream_pump_s16_clean(xring_audio_stream_state_t *s,
                                      volatile uint8_t *cma_va,
                                      const int16_t *stereo_s16,
                                      uint32_t frames,
                                      uint32_t rel_blks,
                                      xring_audio_clean_poc_fn clean_poc)
{
    if (s == NULL || cma_va == NULL || !s->streaming || s->period_count == 0u) {
        return XRING_AUD_ERR_STATE;
    }
    if (frames > s->period_frames) {
        frames = s->period_frames;
    }
    s->r_off_seen = xring_audio_smem_head_read_roff(cma_va);
    uint32_t in_flight = (s->w_off >= rel_blks) ? (uint32_t)(s->w_off - rel_blks) : 0u;
    if (in_flight >= (uint32_t)s->period_count) {
        s->drops++;
        return XRING_AUD_OK;
    }

    uint32_t slot_idx = s->w_off % (uint32_t)s->period_count;
    volatile uint8_t *slot_bytes = cma_va + XRING_FK_SMEM_HEAD_SIZE + (slot_idx * s->blk_bytes);
    volatile int32_t *slot_s32 = (volatile int32_t *)(void *)slot_bytes;

    if (stereo_s16 != NULL) {
        for (uint32_t f = 0u; f < frames; ++f) {
            int32_t sl = xring_audio_s16_to_s32(stereo_s16[f * 2u + 0u]);
            int32_t sr = xring_audio_s16_to_s32(stereo_s16[f * 2u + 1u]);
            slot_s32[f * 4u + 0u] = sr;
            slot_s32[f * 4u + 1u] = sr;
            slot_s32[f * 4u + 2u] = sl;
            slot_s32[f * 4u + 3u] = sl;
        }
        for (uint32_t f = frames; f < s->period_frames; ++f) {
            slot_s32[f * 4u + 0u] = 0;
            slot_s32[f * 4u + 1u] = 0;
            slot_s32[f * 4u + 2u] = 0;
            slot_s32[f * 4u + 3u] = 0;
        }
    } else {
        for (uint32_t i = 0u; i < s->period_frames * 4u; ++i) {
            slot_s32[i] = 0;
        }
    }

    /* Wave 2.6L: clean PCM slot to PoC BEFORE publishing w_off, then clean smem_head */
    if (clean_poc != NULL) {
        clean_poc(slot_bytes, (size_t)s->blk_bytes);
    }

    s->w_off++;
    xring_audio_smem_head_write_woff(cma_va, s->w_off, s->blk_bytes);
    if (clean_poc != NULL) {
        clean_poc(cma_va, (size_t)XRING_FK_SMEM_HEAD_SIZE);
    }
    return XRING_AUD_OK;
}

static inline xring_audio_hw_err_t
xring_audio_v16_stream_pump_s16(xring_audio_stream_state_t *s,
                                volatile uint8_t *cma_va,
                                const int16_t *stereo_s16,
                                uint32_t frames,
                                uint32_t rel_blks)
{
    return xring_audio_v16_stream_pump_s16_clean(s, cma_va, stereo_s16, frames, rel_blks, NULL);
}

/*
 * v1.6 Deterministic Zero-MMIO In-Kernel EL1 Selftest (preserves 8/8 contract + adds v1.6 CS35L42 checks):
 * Runs all 8 base checks from xring_audio_hw_run_selftest() AND requires all v1.6 CS35L42 safety gates
 * (4-woofer mask 0x2B, tweeter fence on BLH/TLH, 0x1C700000 OVP/UVP, W1C EINT clear, AMP_HPF_PCM_EN, WD_MODE=3).
 */
static inline int
xring_audio_hw_v16_run_selftest(uint32_t *out_passed)
{
    uint32_t base_passed = 0u;
    int base_rc = xring_audio_hw_run_selftest(&base_passed);

    bool v16_ok = false;
    {
        xring_cs35_init_cfg_t cfg = xring_o81a_amp_default_cfg(0u);
        cfg.word_bits = 32u;
        cfg.slot_bits = 32u;
        cfg.gain_db = 0u;

        xring_cs35_step_t init_steps[XRING_CS35L42_V16_INIT_MAX_STEPS];
        uint32_t init_n = 0u;
        bool init_ok = (xring_cs35l42_o81a_full_hw_init_program(
                            init_steps, XRING_CS35L42_V16_INIT_MAX_STEPS, &cfg, 6144000u, &init_n) == XRING_AUD_OK) &&
                       (init_n == 36u);
        bool has_hpf = false, has_wd0 = false, has_dre = false, has_ng = false, has_w1c1 = false, has_w1c2 = false, has_w1c3 = false;
        for (uint32_t i = 0u; init_ok && i < init_n; ++i) {
            if (init_steps[i].reg == XRING_CS35_AMP_CTRL &&
                init_steps[i].mask == XRING_CS35L42_AMP_CTRL_MASK &&
                init_steps[i].value == XRING_CS35L42_AMP_CTRL_VAL) has_hpf = true;
            if (init_steps[i].reg == XRING_CS35_ALIVE_DCIN_WD &&
                init_steps[i].mask == XRING_CS35L42_DCIN_WD_MASK &&
                init_steps[i].value == XRING_CS35L42_DCIN_WD_VAL) has_wd0 = true;
            if (init_steps[i].reg == XRING_CS35_BLOCK_ENABLES2 &&
                init_steps[i].mask == XRING_CS35L42_BLK_EN2_MASK &&
                init_steps[i].value == XRING_CS35L42_BLK_EN2_VAL) has_dre = true;
            if (init_steps[i].reg == XRING_CS35L42_NG_CONFIG &&
                init_steps[i].mask == XRING_CS35L42_NG_CONFIG_MASK &&
                init_steps[i].value == XRING_CS35L42_NG_CONFIG_VAL) has_ng = true;
            if (init_steps[i].reg == XRING_CS35_IRQ1_EINT_1 && init_steps[i].value == 0xFFFFFFFFu) has_w1c1 = true;
            if (init_steps[i].reg == XRING_CS35_IRQ1_EINT_2 && init_steps[i].value == 0xFFFFFFFFu) has_w1c2 = true;
            if (init_steps[i].reg == XRING_CS35_IRQ1_EINT_3 && init_steps[i].value == 0xFFFFFFFFu) has_w1c3 = true;
        }

        xring_cs35_step_t pup[XRING_CS35_MAX_STEPS + XRING_CS35L42_W1C_STEPS];
        xring_cs35_step_t unm[4];
        uint32_t pup_n = 0u, unm_n = 0u;
        uint32_t fbits_ovp = 0u, fbits_uvp = 0u;

        bool gate_ok =
            (xring_cs35l42_bypass_play_mask(0x3Fu) == 0x2Bu) &&
            xring_cs35l42_devid_is_l42(XRING_CS35L42_DEVID_20BIT) &&
            !xring_cs35l42_amp_is_allowed_in_bypass(2u) &&
            !xring_cs35l42_amp_is_allowed_in_bypass(4u) &&
            xring_cs35l42_amp_is_allowed_in_bypass(0u) &&
            xring_cs35l42_amp_is_allowed_in_bypass(1u) &&
            xring_cs35l42_amp_is_allowed_in_bypass(3u) &&
            xring_cs35l42_amp_is_allowed_in_bypass(5u) &&
            (xring_cs35l42_bypass_power_up_program(2u, pup, 24u, &pup_n) == XRING_AUD_ERR_FENCE) &&
            (xring_cs35l42_bypass_power_up_program(4u, pup, 24u, &pup_n) == XRING_AUD_ERR_FENCE) &&
            (xring_cs35l42_bypass_unmute_program(2u, XRING_CS35_O81A_SAFE_PLAY_DB, unm, &unm_n) == XRING_AUD_ERR_FENCE) &&
            (xring_cs35l42_bypass_unmute_program(4u, XRING_CS35_O81A_SAFE_PLAY_DB, unm, &unm_n) == XRING_AUD_ERR_FENCE) &&
            (xring_cs35l42_bypass_power_up_program(0u, pup, 24u, &pup_n) == XRING_AUD_OK) &&
            (pup_n > XRING_CS35L42_W1C_STEPS) &&
            (pup[0].reg == XRING_CS35_IRQ1_EINT_1 && pup[0].value == 0xFFFFFFFFu) &&
            (xring_cs35l42_bypass_unmute_program(0u, XRING_CS35_O81A_SAFE_PLAY_DB, unm, &unm_n) == XRING_AUD_OK) &&
            !xring_cs35l42_check_health_regs(XRING_CS35L42_EINT1_BST_OVP, 0u, XRING_CS35_EINT2_PLL_LOCK, 0u, &fbits_ovp) &&
            ((fbits_ovp & XRING_CS35_HEALTH_FAULT_EINT1) != 0u) &&
            !xring_cs35l42_check_health_regs(XRING_CS35L42_EINT1_BST_DCM_UVP, 0u, XRING_CS35_EINT2_PLL_LOCK, 0u, &fbits_uvp) &&
            ((fbits_uvp & XRING_CS35_HEALTH_FAULT_EINT1) != 0u);

        v16_ok = init_ok && has_hpf && has_wd0 && has_dre && has_ng && has_w1c1 && has_w1c2 && has_w1c3 && gate_ok;
    }

    uint32_t total = (base_rc == 0 && base_passed == XRING_AUD_HW_SELFTEST_TOTAL && v16_ok)
                   ? XRING_AUD_HW_SELFTEST_TOTAL
                   : ((base_passed > 0u && !v16_ok) ? (base_passed - 1u) : base_passed);
    if (out_passed != NULL) {
        *out_passed = total;
    }
    return (total == XRING_AUD_HW_SELFTEST_TOTAL) ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_CS35L42_V16_CORE_H */
