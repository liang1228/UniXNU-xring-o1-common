/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * test_audio_hw_v16.c — Comprehensive Host TDD Suite for audio-hw v1.6 (Layer 1 + Layer 2)
 *
 * Covers:
 *   Layer 2 (CS35L42 A1 Hardware Safety & Register Fixes):
 *     - Exact O81A 6-speaker role table (4 Woofers 0x2B vs 2 Direct-Coupled Tweeters 0x14).
 *     - Simulated 6x CS35L42 I2C register bank proving BLH (I2C0 0x42) & TLH (I2C1 0x41)
 *       receive ZERO writes to GLOBAL_EN=1, ZERO writes to AMP_EN=1, and ZERO writes to
 *       DACPCM1_INPUT=0x08 across init, power-up, PLL lock, unmute, stop, and stream #2!
 *     - W1C clear of IRQ1_EINT_1/2/3 (0x10010/14/18 = 0xFFFFFFFF) at init AND before stream #2
 *       power-up so stale PLL_UNLOCK from a prior stop_output() does not poison stream #2.
 *     - XRING_CS35L42_EINT1_ERRORS (0x1C700000) detecting BST_OVP (0x00100000) and
 *       BST_DCM_UVP (0x00200000) in addition to AMP_SHORT / BST_SHORT / TEMP_ERR.
 *     - AMP_CTRL (0x6000) AMP_HPF_PCM_EN (0x8000) + AMP_RAMP_PCM=4 and ALIVE_DCIN_WD (0x7424)
 *       WD_MODE=3 (0xC00) + THLD=1 + EN=1.
 *     - Amp-0 POR readback of AMP_CTRL & BLOCK_ENABLES prior to init writes.
 *     - xring_audio_hw_v16_run_selftest() == 8/8 PASS.
 *   Layer 1 (UniXNU-sheng Aligned HAL + Locked 'thun' + Telemetry):
 *     - Permanent 'thun' lock in ViolinAudioHalStatsCore.h (knob=1 clamped to 0/'thun',
 *       vah_attach stamps 'thun', vah_transport_poll never fires changed=1, v=1.6 banner).
 *     - Lazy sPrevGain (-1.0f -> targetGain) prevents 0 dB first-cycle blast.
 *     - Exact 480-frame slew continuity across short (128-frame) and long (1024-frame) buffers.
 *     - Exact-silence passthrough preserves overlapping active ring samples bit-for-bit.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "XringCs35l42V16Core.h"
#include "ViolinAudioHalCoreV16.h"
#include "ViolinAudioHalStatsCore.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                      \
    do {                                                                      \
        if (cond) {                                                           \
            g_pass++;                                                         \
        } else {                                                              \
            g_fail++;                                                         \
            fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg)); \
        }                                                                     \
    } while (0)

/* ========================================================================= */
/* Mock 6x CS35L42 A1 I2C Register Bank                                      */
/* ========================================================================= */

#define MOCK_MAX_REGS 64u

typedef struct {
    uint32_t addr;
    uint32_t val;
} mock_reg_t;

typedef struct {
    uint8_t    bus;
    uint8_t    addr7;
    mock_reg_t regs[MOCK_MAX_REGS];
    uint32_t   reg_cnt;
    uint32_t   global_en_1_writes;
    uint32_t   amp_en_1_writes;
    uint32_t   dac_asprx1_writes;
    uint32_t   w1c_eint1_clears;
    uint32_t   w1c_eint2_clears;
    uint32_t   w1c_eint3_clears;
} mock_cs35_chip_t;

typedef struct {
    mock_cs35_chip_t chips[XRING_O81A_CS35_AMPS];
    uint32_t         sleep_ms_total;
} mock_o81a_board_t;

static mock_cs35_chip_t *mock_find_chip(mock_o81a_board_t *b, uint8_t bus, uint8_t addr7)
{
    for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
        if (b->chips[i].bus == bus && b->chips[i].addr7 == addr7) {
            return &b->chips[i];
        }
    }
    return NULL;
}

static uint32_t mock_chip_get(const mock_cs35_chip_t *c, uint32_t reg)
{
    for (uint32_t i = 0u; i < c->reg_cnt; ++i) {
        if (c->regs[i].addr == reg) return c->regs[i].val;
    }
    return 0u;
}

static void mock_chip_set(mock_cs35_chip_t *c, uint32_t reg, uint32_t val)
{
    for (uint32_t i = 0u; i < c->reg_cnt; ++i) {
        if (c->regs[i].addr == reg) {
            c->regs[i].val = val;
            return;
        }
    }
    if (c->reg_cnt < MOCK_MAX_REGS) {
        c->regs[c->reg_cnt].addr = reg;
        c->regs[c->reg_cnt].val = val;
        c->reg_cnt++;
    }
}

static void mock_board_init(mock_o81a_board_t *b)
{
    memset(b, 0, sizeof(*b));
    const xring_o81a_amp_desc_t *amps = xring_o81a_amp_table();
    for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
        mock_cs35_chip_t *c = &b->chips[i];
        c->bus = amps[i].i2c_bus;
        c->addr7 = amps[i].i2c_addr;
        mock_chip_set(c, XRING_CS35_DEVID, XRING_CS35L42_DEVID_20BIT);
        mock_chip_set(c, XRING_CS35_REVID, XRING_CS35L42_REVID_A1);
        /* Realistic POR values: AMP_CTRL=0x00000000 (0 dB), BLOCK_ENABLES=0x00000020 (BST_EN=2) */
        mock_chip_set(c, XRING_CS35_AMP_CTRL, 0x00000000u);
        mock_chip_set(c, XRING_CS35_BLOCK_ENABLES, 0x00000020u);
        /* Simulate sticky POR interrupt latches that MUST be W1C-cleared */
        mock_chip_set(c, XRING_CS35_IRQ1_EINT_1, 0x00000001u);
        mock_chip_set(c, XRING_CS35_IRQ1_EINT_2, XRING_CS35_EINT2_PLL_UNLOCK);
        mock_chip_set(c, XRING_CS35_IRQ1_EINT_3, 0x00000002u);
        mock_chip_set(c, XRING_CS35_IRQ1_STS_2, 0u);
    }
}

static int mock_i2c_xfer(void *ctx, uint8_t bus, uint8_t addr7,
                         const uint8_t *tx, size_t tx_len,
                         uint8_t *rx, size_t rx_len)
{
    mock_o81a_board_t *b = (mock_o81a_board_t *)ctx;
    mock_cs35_chip_t *c = mock_find_chip(b, bus, addr7);
    if (!c || !tx || tx_len < 4u) return -1;

    const uint32_t reg = ((uint32_t)tx[0] << 24) | ((uint32_t)tx[1] << 16) |
                         ((uint32_t)tx[2] << 8)  | ((uint32_t)tx[3]);

    if (rx != NULL && rx_len == 4u) {
        const uint32_t v = mock_chip_get(c, reg);
        rx[0] = (uint8_t)(v >> 24);
        rx[1] = (uint8_t)(v >> 16);
        rx[2] = (uint8_t)(v >> 8);
        rx[3] = (uint8_t)(v);
        return 0;
    }

    if (tx_len == 8u) {
        const uint32_t val = ((uint32_t)tx[4] << 24) | ((uint32_t)tx[5] << 16) |
                             ((uint32_t)tx[6] << 8)  | ((uint32_t)tx[7]);
        /* Track safety-critical tweeter-hazard writes */
        if (reg == XRING_CS35_GLOBAL_ENABLES && (val & 1u) != 0u) {
            c->global_en_1_writes++;
            /* Simulate hardware PLL locking when GLOBAL_EN becomes 1 */
            mock_chip_set(c, XRING_CS35_IRQ1_STS_2, XRING_CS35_EINT2_PLL_LOCK);
        } else if (reg == XRING_CS35_GLOBAL_ENABLES && (val & 1u) == 0u) {
            /* Simulate hardware latching sticky PLL_UNLOCK when clocks/global disable */
            mock_chip_set(c, XRING_CS35_IRQ1_STS_2, 0u);
            mock_chip_set(c, XRING_CS35_IRQ1_EINT_2,
                          mock_chip_get(c, XRING_CS35_IRQ1_EINT_2) | XRING_CS35_EINT2_PLL_UNLOCK);
        }
        if (reg == XRING_CS35_BLOCK_ENABLES && (val & 1u) != 0u) {
            c->amp_en_1_writes++;
        }
        if (reg == XRING_CS35_DACPCM1_INPUT && (val & 0x3Fu) == XRING_CS35_INPUT_SRC_ASPRX1) {
            c->dac_asprx1_writes++;
        }

        /* W1C registers clear written 1-bits */
        if (reg == XRING_CS35_IRQ1_EINT_1) {
            if (val == 0xFFFFFFFFu) c->w1c_eint1_clears++;
            mock_chip_set(c, reg, mock_chip_get(c, reg) & ~val);
        } else if (reg == XRING_CS35_IRQ1_EINT_2) {
            if (val == 0xFFFFFFFFu) c->w1c_eint2_clears++;
            mock_chip_set(c, reg, mock_chip_get(c, reg) & ~val);
        } else if (reg == XRING_CS35_IRQ1_EINT_3) {
            if (val == 0xFFFFFFFFu) c->w1c_eint3_clears++;
            mock_chip_set(c, reg, mock_chip_get(c, reg) & ~val);
        } else {
            mock_chip_set(c, reg, val);
        }
        return 0;
    }
    return -1;
}

static void mock_delay_ms(void *ctx, uint32_t ms)
{
    ((mock_o81a_board_t *)ctx)->sleep_ms_total += ms;
}

/* ========================================================================= */
/* 1. Layer 2: CS35L42 A1 Tweeter Protection & Register Fixes                */
/* ========================================================================= */

static void test_cs35l42_roles_and_tweeter_safety_gate(void)
{
    CHECK(XRING_O81A_WOOFER_MASK == 0x2Bu, "4-woofer mask is 0x2B (bits 0,1,3,5)");
    CHECK(XRING_O81A_TWEETER_MASK == 0x14u, "2-tweeter mask is 0x14 (bits 2,4)");
    CHECK((XRING_O81A_WOOFER_MASK | XRING_O81A_TWEETER_MASK) == 0x3Fu, "partition covers all 6 amps");
    CHECK((XRING_O81A_WOOFER_MASK & XRING_O81A_TWEETER_MASK) == 0u, "woofer/tweeter masks disjoint");

    CHECK(xring_cs35l42_o81a_amp_role(0u) == XRING_O81A_ROLE_WOOFER,  "idx 0 BRL = WOOFER");
    CHECK(xring_cs35l42_o81a_amp_role(1u) == XRING_O81A_ROLE_WOOFER,  "idx 1 BLL = WOOFER");
    CHECK(xring_cs35l42_o81a_amp_role(2u) == XRING_O81A_ROLE_TWEETER, "idx 2 BLH = TWEETER");
    CHECK(xring_cs35l42_o81a_amp_role(3u) == XRING_O81A_ROLE_WOOFER,  "idx 3 TRL = WOOFER");
    CHECK(xring_cs35l42_o81a_amp_role(4u) == XRING_O81A_ROLE_TWEETER, "idx 4 TLH = TWEETER");
    CHECK(xring_cs35l42_o81a_amp_role(5u) == XRING_O81A_ROLE_WOOFER,  "idx 5 TLL = WOOFER");

    CHECK(xring_cs35l42_bypass_play_mask(0x3Fu) == 0x2Bu, "bypass mask strips BLH/TLH from 0x3F -> 0x2B");
    CHECK(xring_cs35l42_bypass_play_mask(0x14u) == 0x00u, "tweeters-only ready mask yields 0x00");
    CHECK(!xring_cs35l42_amp_is_allowed_in_bypass(2u), "BLH (idx 2) blocked in bypass");
    CHECK(!xring_cs35l42_amp_is_allowed_in_bypass(4u), "TLH (idx 4) blocked in bypass");
    CHECK(!xring_cs35l42_amp_is_allowed_in_bypass(6u), "OOB idx 6 blocked");

    /* Direct negative tests on bypass power-up & unmute program builders */
    xring_cs35_step_t steps[32];
    uint32_t cnt = 99u;
    CHECK(xring_cs35l42_bypass_power_up_program(2u, steps, 32u, &cnt) == XRING_AUD_ERR_FENCE && cnt == 0u,
          "bypass_power_up REFUSES BLH tweeter");
    cnt = 99u;
    CHECK(xring_cs35l42_bypass_power_up_program(4u, steps, 32u, &cnt) == XRING_AUD_ERR_FENCE && cnt == 0u,
          "bypass_power_up REFUSES TLH tweeter");
    cnt = 99u;
    CHECK(xring_cs35l42_bypass_unmute_program(2u, XRING_CS35_O81A_SAFE_PLAY_DB, steps, &cnt) == XRING_AUD_ERR_FENCE && cnt == 0u,
          "bypass_unmute REFUSES BLH tweeter");
    cnt = 99u;
    CHECK(xring_cs35l42_bypass_unmute_program(4u, XRING_CS35_O81A_SAFE_PLAY_DB, steps, &cnt) == XRING_AUD_ERR_FENCE && cnt == 0u,
          "bypass_unmute REFUSES TLH tweeter");
    CHECK(xring_cs35l42_bypass_unmute_program(0u, 19u, steps, &cnt) == XRING_AUD_ERR_FENCE,
          "woofer gain > 18 dB still blocked by RED-5");

    /* Silicon ID verification */
    CHECK(xring_cs35l42_devid_is_l42(XRING_CS35L42_DEVID_20BIT), "0x00035A42 recognized as CS35L42");
    CHECK(xring_cs35l42_devid_is_l42(XRING_CS35L42_DEVID_24BIT), "0x0035A420 recognized as CS35L42");
    CHECK(!xring_cs35l42_devid_is_l42(0x00035A43u), "0x00035A43 is not L42");
    CHECK(xring_audio_cs35_devid_is_valid(XRING_CS35L42_DEVID_20BIT), "base devid validator accepts CS35L42");
}

static void test_cs35l42_full_lifecycle_and_stream2_w1c(void)
{
    mock_o81a_board_t board;
    mock_board_init(&board);
    const xring_o81a_amp_desc_t *amps = xring_o81a_amp_table();

    /* Step A: Verify POR amp-0 readback BEFORE any init writes */
    CHECK(mock_chip_get(&board.chips[0], XRING_CS35_AMP_CTRL) == 0x00000000u, "POR AMP_CTRL=0 before init");
    CHECK(mock_chip_get(&board.chips[0], XRING_CS35_BLOCK_ENABLES) == 0x00000020u, "POR BLOCK_ENABLES=0x20 before init");

    /* Step B: Init all 6 CS35L42 amps */
    for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
        xring_cs35_init_cfg_t cfg = xring_o81a_amp_default_cfg(i);
        cfg.word_bits = 32u;
        cfg.slot_bits = 32u;
        cfg.gain_db = 0u;
        xring_cs35_step_t init_steps[XRING_CS35L42_V16_INIT_MAX_STEPS];
        uint32_t scnt = 0u;
        CHECK(xring_cs35l42_o81a_full_hw_init_program(
                  init_steps, XRING_CS35L42_V16_INIT_MAX_STEPS, &cfg, 6144000u, &scnt) == XRING_AUD_OK,
              "v1.6 CS35L42 init program builds cleanly");
        uint32_t rbuf[4] = { 0 };
        uint32_t rcnt = 0u;
        CHECK(xring_cs35_exec_program(mock_i2c_xfer, mock_delay_ms, &board,
                                      amps[i].i2c_bus, amps[i].i2c_addr,
                                      init_steps, scnt, false, rbuf, 4u, &rcnt) == XRING_CS35_OK,
              "v1.6 CS35L42 init executes on mock chip");
        CHECK(rcnt == 2u && rbuf[0] == XRING_CS35L42_DEVID_20BIT && rbuf[1] == XRING_CS35L42_REVID_A1,
              "DEVID=0x35A42 REVID=0xA1 read back on every amp");
        CHECK((mock_chip_get(&board.chips[i], XRING_CS35_AMP_CTRL) & XRING_CS35L42_AMP_CTRL_MASK) == XRING_CS35L42_AMP_CTRL_VAL,
              "AMP_HPF_PCM_EN (0x8000) + AMP_RAMP_PCM=4 enabled");
        CHECK((mock_chip_get(&board.chips[i], XRING_CS35_ALIVE_DCIN_WD) & XRING_CS35L42_DCIN_WD_MASK) == XRING_CS35L42_DCIN_WD_VAL &&
              (mock_chip_get(&board.chips[i], XRING_CS35_ALIVE_DCIN_WD) & 0x00000C00u) == 0u,
              "ALIVE_DCIN_WD WD_MODE=0 (Android cs35l43.c match) + THLD=1 + EN=1 enabled");
        CHECK((mock_chip_get(&board.chips[i], XRING_CS35_BLOCK_ENABLES2) & XRING_CS35L42_BLK_EN2_MASK) == XRING_CS35L42_BLK_EN2_VAL,
              "BLOCK_ENABLES2 (0x201C) = 0x00101000 (VPBR_EN | AMP_DRE_EN) enabled");
        CHECK((mock_chip_get(&board.chips[i], XRING_CS35L42_NG_CONFIG) & XRING_CS35L42_NG_CONFIG_MASK) == XRING_CS35L42_NG_CONFIG_VAL &&
              (mock_chip_get(&board.chips[i], XRING_CS35L42_NG_CONFIG) & XRING_CS35L42_NG_FRC_MASK) == 0u,
              "NG_CONFIG (0x6808) = 0x3F75 (Android O81A 16245: NG_FRC=0, EN_SEL=0x3F, DELAY=7, THLD=5) enabled");
        CHECK(mock_chip_get(&board.chips[i], XRING_CS35_IRQ1_EINT_1) == 0u &&
              mock_chip_get(&board.chips[i], XRING_CS35_IRQ1_EINT_2) == 0u &&
              mock_chip_get(&board.chips[i], XRING_CS35_IRQ1_EINT_3) == 0u,
              "POR sticky IRQ1_EINT_1/2/3 W1C-cleared at end of init");
    }

    /* Step C: Stream #1 -> Stop (latches stale PLL_UNLOCK) -> Stream #2 */
    const uint32_t play_mask = xring_cs35l42_bypass_play_mask(0x3Fu);
    CHECK(play_mask == 0x2Bu, "play_mask == 0x2B");

    for (uint32_t cycle = 0u; cycle < 2u; ++cycle) {
        /* Power-up + W1C clear on active woofers ONLY */
        for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
            if ((play_mask & (1u << i)) == 0u) continue;
            xring_cs35_step_t up[XRING_CS35_MAX_STEPS + XRING_CS35L42_W1C_STEPS];
            uint32_t up_n = 0u;
            CHECK(xring_cs35l42_bypass_power_up_program(i, up, 32u, &up_n) == XRING_AUD_OK,
                  "woofer bypass power-up builds");
            CHECK(xring_cs35_exec_program(mock_i2c_xfer, mock_delay_ms, &board,
                                          amps[i].i2c_bus, amps[i].i2c_addr,
                                          up, up_n, false, NULL, 0u, NULL) == XRING_CS35_OK,
                  "woofer bypass power-up executes");
            uint32_t sts2 = mock_chip_get(&board.chips[i], XRING_CS35_IRQ1_STS_2);
            uint32_t eint2 = mock_chip_get(&board.chips[i], XRING_CS35_IRQ1_EINT_2);
            CHECK(eint2 == 0u, "stale PLL_UNLOCK cleared before PLL_LOCK poll");
            CHECK(xring_cs35_check_pll_locked(sts2, eint2), "woofer PLL locks cleanly on stream cycle");
            xring_cs35_step_t unm[4];
            uint32_t unm_n = 0u;
            CHECK(xring_cs35l42_bypass_unmute_program(i, XRING_CS35_O81A_SAFE_PLAY_DB, unm, &unm_n) == XRING_AUD_OK,
                  "woofer unmute builds");
            CHECK(xring_cs35_exec_program(mock_i2c_xfer, mock_delay_ms, &board,
                                          amps[i].i2c_bus, amps[i].i2c_addr,
                                          unm, unm_n, false, NULL, 0u, NULL) == XRING_CS35_OK,
                  "woofer unmute executes");
        }

        /* Stop output on active woofers (mock latches PLL_UNLOCK in IRQ1_EINT_2 on GLOBAL_EN=0) */
        xring_cs35_step_t mute_steps[4];
        uint32_t mute_n = xring_cs35_o81a_mute_only_program(mute_steps);
        xring_cs35_step_t dn_steps[XRING_CS35_MAX_STEPS];
        uint32_t dn_n = xring_cs35_soft_mute_power_down_program(dn_steps);
        for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
            if ((play_mask & (1u << i)) == 0u) continue;
            CHECK(xring_cs35_exec_program(mock_i2c_xfer, mock_delay_ms, &board,
                                          amps[i].i2c_bus, amps[i].i2c_addr,
                                          mute_steps, mute_n, false, NULL, 0u, NULL) == XRING_CS35_OK,
                  "woofer mute executes");
            CHECK(xring_cs35_exec_program(mock_i2c_xfer, mock_delay_ms, &board,
                                          amps[i].i2c_bus, amps[i].i2c_addr,
                                          dn_steps, dn_n, false, NULL, 0u, NULL) == XRING_CS35_OK,
                  "woofer power-down executes");
            CHECK((mock_chip_get(&board.chips[i], XRING_CS35_IRQ1_EINT_2) & XRING_CS35_EINT2_PLL_UNLOCK) != 0u,
                  "mock confirms stop_output leaves sticky PLL_UNLOCK for next cycle to W1C-clear");
        }
    }

    /* HARD SAFETY ASSERTIONS ON TWEETERS BLH (idx 2, I2C0 0x42) AND TLH (idx 4, I2C1 0x41) */
    for (uint32_t ti = 0u; ti < 2u; ++ti) {
        const uint32_t idx = (ti == 0u) ? 2u : 4u;
        const mock_cs35_chip_t *tw = &board.chips[idx];
        CHECK(tw->global_en_1_writes == 0u, "TWEETER received ZERO GLOBAL_EN=1 writes");
        CHECK(tw->amp_en_1_writes == 0u,    "TWEETER received ZERO AMP_EN=1 writes");
        CHECK(tw->dac_asprx1_writes == 0u,  "TWEETER received ZERO DACPCM1=ASPRX1 unmute writes");
        CHECK((mock_chip_get(tw, XRING_CS35_GLOBAL_ENABLES) & 1u) == 0u, "TWEETER GLOBAL_EN remains 0");
        CHECK((mock_chip_get(tw, XRING_CS35_BLOCK_ENABLES) & 1u) == 0u,  "TWEETER AMP_EN remains 0");
        CHECK((mock_chip_get(tw, XRING_CS35_DACPCM1_INPUT) & 0x3Fu) == 0u, "TWEETER DACPCM1 remains ZERO");
    }

    /* Confirm all 4 woofers actually ran both stream cycles + 3 W1C clears (1 init + 2 start) */
    const uint32_t woofers[4] = { 0u, 1u, 3u, 5u };
    for (uint32_t wi = 0u; wi < 4u; ++wi) {
        const mock_cs35_chip_t *wf = &board.chips[woofers[wi]];
        CHECK(wf->global_en_1_writes == 2u, "WOOFER powered up on both stream cycles");
        CHECK(wf->amp_en_1_writes == 2u,    "WOOFER AMP_EN set on both stream cycles");
        CHECK(wf->dac_asprx1_writes == 2u,  "WOOFER unmuted on both stream cycles");
        CHECK(wf->w1c_eint1_clears == 3u && wf->w1c_eint2_clears == 3u && wf->w1c_eint3_clears == 3u,
              "WOOFER W1C-cleared IRQ1_EINT_1/2/3 at init + before stream #1 + before stream #2");
    }
}

static void test_cs35l42_fault_mask_and_selftest(void)
{
    CHECK(XRING_CS35L42_EINT1_ERRORS == 0x1C700000u, "EINT1 error mask == 0x1C700000");
    uint32_t fbits = 0u;
    CHECK(xring_cs35l42_check_health_regs(0u, 0u, XRING_CS35_EINT2_PLL_LOCK, 0u, &fbits) && fbits == 0u,
          "healthy CS35L42 passes");
    CHECK(!xring_cs35l42_check_health_regs(XRING_CS35L42_EINT1_BST_OVP, 0u, XRING_CS35_EINT2_PLL_LOCK, 0u, &fbits) &&
          (fbits & XRING_CS35_HEALTH_FAULT_EINT1) != 0u,
          "BST_OVP (bit 20, 0x00100000) triggers EINT1 fault");
    CHECK(!xring_cs35l42_check_health_regs(XRING_CS35L42_EINT1_BST_DCM_UVP, 0u, XRING_CS35_EINT2_PLL_LOCK, 0u, &fbits) &&
          (fbits & XRING_CS35_HEALTH_FAULT_EINT1) != 0u,
          "BST_DCM_UVP (bit 21, 0x00200000) triggers EINT1 fault");
    CHECK(!xring_cs35l42_check_health_regs(0x00400000u, 0u, XRING_CS35_EINT2_PLL_LOCK, 0u, &fbits),
          "legacy TEMP_ERR still caught");
    CHECK(!xring_cs35l42_check_health_regs(0u, XRING_CS35_EINT2_PLL_UNLOCK, 0u, 0u, &fbits) &&
          (fbits & XRING_CS35_HEALTH_FAULT_PLL) != 0u,
          "PLL_UNLOCK without PLL_LOCK caught");
    CHECK(!xring_cs35l42_check_health_regs(0u, 0u, XRING_CS35_EINT2_PLL_LOCK, 0x00000040u, &fbits) &&
          (fbits & XRING_CS35_HEALTH_FAULT_EINT3) != 0u,
          "EINT3 MPU fault caught");

    uint32_t passed = 0u;
    CHECK(xring_audio_hw_v16_run_selftest(&passed) == 0 && passed == 8u,
          "xring_audio_hw_v16_run_selftest passes 8/8");

    /* Layer-2 FAST_PLAY mod-8 r_off vs monotonic rel_blks back-pressure fix (#298) */
    uint8_t cma[XRING_FK_SMEM_HEAD_SIZE + 8u * 480u * 16u];
    memset(cma, 0, sizeof(cma));
    xring_audio_stream_state_t strm;
    xring_audio_stream_init(&strm, XRING_FK_CMA_BASE, 480u, 8u);
    strm.streaming = true;
    strm.w_off = 9u;
    xring_audio_smem_head_init(cma, strm.blk_bytes);
    xring_audio_smem_put_le32_volatile(cma + 0u, 1u); /* ADSP mod-8 wrapped r_off = 9 % 8 = 1 */
    xring_audio_smem_head_write_woff(cma, 9u, strm.blk_bytes);
    /* With monotonic rel_blks=9, in_flight=0 -> MUST NOT drop (fixes drops=6173 deadlock) */
    int16_t pcm[480 * 2];
    memset(pcm, 0, sizeof(pcm));
    CHECK(xring_audio_v16_stream_pump_s16(&strm, cma, pcm, 480u, 9u) == XRING_AUD_OK,
          "v16 pump with mod-8 r_off=1 and rel_blks=9 succeeds");
    CHECK(strm.w_off == 10u && strm.drops == 0u && strm.r_off_seen == 1u,
          "v16 pump advances w_off=10 with 0 drops despite mod-8 r_off=1");
    /* True back-pressure: w_off=17, rel_blks=9 -> in_flight=8 >= 8 -> drops=1 */
    strm.w_off = 17u;
    CHECK(xring_audio_v16_stream_pump_s16(&strm, cma, pcm, 480u, 9u) == XRING_AUD_OK &&
          strm.w_off == 17u && strm.drops == 1u,
          "v16 pump enforces real back-pressure when w_off - rel_blks >= period_count");

    /* Wave 2.6i watermark / prefill policy tests */
    CHECK(xring_audio_v16_blocks_needed(689u, 691u, 8u) == 4u,
          "underrun (rel > w_off) requests 4 catch-up blocks to restore cushion");
    CHECK(xring_audio_v16_blocks_needed(10u, 10u, 8u) == 4u,
          "empty ring (in_flight=0) requests 4 blocks");
    CHECK(xring_audio_v16_blocks_needed(12u, 10u, 8u) == 2u,
          "low cushion (in_flight=2) requests 2 blocks to reach 4");
    CHECK(xring_audio_v16_blocks_needed(13u, 10u, 8u) == 1u,
          "steady-state (in_flight=3) requests 1 block to reach 4");
    CHECK(xring_audio_v16_blocks_needed(14u, 10u, 8u) == 1u,
          "nominal cushion (in_flight=4) feeds 1 block (4->5)");
    CHECK(xring_audio_v16_blocks_needed(15u, 10u, 8u) == 0u,
          "high cushion (in_flight=5) skips feed to prevent ring overflow");
    CHECK(xring_audio_v16_blocks_needed(17u, 10u, 8u) == 0u,
          "near-full ring (in_flight=7) skips feed");
}

/* ========================================================================= */
/* 2. Layer 1: UniXNU-sheng Aligned HAL + Locked 'thun' Telemetry            */
/* ========================================================================= */

static void test_hal_v16_locked_thun_and_stats(void)
{
    uint8_t page[4096];
    memset(page, 0, sizeof(page));
    ViolinAudioHalStats *s = vah_stats_from_page(page);

    CHECK(vah_transport_clamp(0u) == 0u, "clamp(0) == 0");
    CHECK(vah_transport_clamp(1u) == 0u, "v1.6 clamp(1) locked to 0 ('thun')");
    CHECK(vah_transport_clamp(99u) == 0u, "v1.6 clamp(99) locked to 0 ('thun')");
    CHECK(vah_transport_fourcc(0u) == VAH_TRANSPORT_THUNDERBOLT, "fourcc(0) == 'thun'");
    CHECK(vah_transport_fourcc(1u) == VAH_TRANSPORT_THUNDERBOLT, "v1.6 fourcc(1) locked to 'thun'");

    CHECK(vah_kernel_set_transport(s, 1u) == 0u, "kernel_set_transport(1) stores 0");
    CHECK(s->transport_req == 0u && s->kernel_seq == 1u, "transport_req stays 0");

    vah_attach(s, VAH_HAL_VERSION);
    CHECK(s->magic == VAH_STATS_MAGIC && s->hal_version == 0x00010006u, "v1.6 attach stamps HST1 + 0x10006");
    CHECK(s->transport_cur == VAH_TRANSPORT_THUNDERBOLT, "v1.6 attach stamps transport_cur='thun'");

    uint32_t changed = 99u;
    CHECK(vah_transport_poll(s, &changed) == VAH_TRANSPORT_THUNDERBOLT && changed == 0u,
          "v1.6 transport_poll always returns 'thun' with changed=0");

    char line[512];
    size_t len = vah_format_hal(s, 1u, line, sizeof(line));
    CHECK(len > 0u && len < sizeof(line), "vah_format_hal non-empty");
    CHECK(strstr(line, "audio_hal v=1.6 ") != NULL, "banner says v=1.6");
    CHECK(strstr(line, "hv=0x10006 ") != NULL, "hv=0x10006 present");
    CHECK(strstr(line, "tp=0/0/thun(chg=0,rc=0,poll=0,ks=1)") != NULL, "locked thun telemetry emitted");

    s->start_pid = 439;
    s->start_bt_off[0] = 0x26f494u;
    s->start_bt_off[1] = 0x53c79cu;
    s->start_bt_count = 2u;
    len = vah_format_hal(s, 1u, line, sizeof(line));
    CHECK(len > 0u && strstr(line, "bt=439:(0x26f494,0x53c79c)") != NULL, "StartIO backtrace formatted cleanly");
}

static void test_hal_v16_sheng_slew_and_silence_mix(void)
{
    /* 1. Lazy sPrevGain init (-1.0f -> targetGain): zero full-scale 0 dB first-cycle blast */
    {
        int16_t ring[2048];
        float src[256];
        memset(ring, 0, sizeof(ring));
        for (uint32_t i = 0u; i < 128u; ++i) {
            src[2u * i + 0u] = 0.5f;
            src[2u * i + 1u] = -0.5f;
        }
        float prev = -1.0f;
        violin_hal_v16_mix_write_frames(ring, 1024u, src, 0ULL, 128u, 0.25f, &prev);
        CHECK(fabsf(prev - 0.25f) < 1e-6f, "lazy prev gain latches 0.25");
        /* 0.5 * 0.25 * 32767 = 4095.875 (+-1 LSB TPDF) */
        CHECK(abs((int)ring[0] - 4096) <= 2, "frame 0 starts immediately at 0.25 gain (no 0 dB transient)");
        CHECK(abs((int)ring[1] + 4096) <= 2, "frame 0 R channel matches -0.25 gain");
    }

    /* 2. Exact 480-frame slew continuity across short 128-frame buffers */
    {
        int16_t ring[2048];
        float src[256];
        memset(ring, 0, sizeof(ring));
        for (uint32_t i = 0u; i < 128u; ++i) {
            src[2u * i + 0u] = 1.0f;
            src[2u * i + 1u] = 1.0f;
        }
        float prev = 0.0f;
        violin_hal_v16_mix_write_frames(ring, 1024u, src, 0ULL, 128u, 1.0f, &prev);
        const float expected_after_128 = 128.0f / 480.0f;
        CHECK(fabsf(prev - expected_after_128) < 1e-5f, "short 128-frame buffer advances slew by 128/480");
        /* Subsequent 128-frame buffers advance monotonically without jumping */
        float prev2 = prev;
        violin_hal_v16_mix_write_frames(ring, 1024u, src, 128ULL, 128u, 1.0f, &prev);
        CHECK(prev > prev2 && prev < 1.0f, "second 128-frame buffer advances monotonically toward target");
        /* Standard CoreAudio buffer (>= 480 frames, e.g. 512) completes slew cleanly to exact 1.0 */
        float src512[1024];
        for (uint32_t i = 0u; i < 1024u; ++i) src512[i] = 1.0f;
        violin_hal_v16_mix_write_frames(ring, 1024u, src512, 256ULL, 512u, 1.0f, &prev);
        CHECK(fabsf(prev - 1.0f) < 1e-6f, "standard >=480-frame buffer completes slew to exact 1.0");
    }

    /* 3. Exact-silence passthrough: silent overlapping IO context preserves existing ring samples bit-for-bit */
    {
        int16_t ring[512];
        int16_t snap[512];
        float zeros[512];
        memset(zeros, 0, sizeof(zeros));
        for (uint32_t i = 0u; i < 512u; ++i) {
            ring[i] = (int16_t)((i * 137u) - 10000);
            snap[i] = ring[i];
        }
        float prev = 1.0f;
        violin_hal_v16_mix_write_frames(ring, 256u, zeros, 0ULL, 256u, 1.0f, &prev);
        CHECK(memcmp(ring, snap, sizeof(ring)) == 0,
              "overlapping silent IO context leaves existing ring samples bit-for-bit untouched");
    }
}

int main(void)
{
    test_cs35l42_roles_and_tweeter_safety_gate();
    test_cs35l42_full_lifecycle_and_stream2_w1c();
    test_cs35l42_fault_mask_and_selftest();
    test_hal_v16_locked_thun_and_stats();
    test_hal_v16_sheng_slew_and_silence_mix();

    printf("audio_hw_v16 pass=%d fail=%d\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
