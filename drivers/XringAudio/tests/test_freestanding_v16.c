/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * test_freestanding_v16.c — proves XringCs35l42V16Core.h and ViolinAudioHalStatsCore.h
 * are 100% freestanding under -ffreestanding -nostdlib -fno-builtin -mgeneral-regs-only
 * -mstrict-align (nm -u == empty, 0 FP/SIMD, 0 strh/sturh).
 */
#include "XringCs35l42V16Core.h"
#include "ViolinAudioHalStatsCore.h"

size_t audio_v16_fs_exercise(void *page, char *out, size_t cap, uint32_t knob, uint32_t *passed_out);
size_t audio_v16_fs_exercise(void *page, char *out, size_t cap, uint32_t knob, uint32_t *passed_out)
{
    (void)xring_audio_hw_v16_run_selftest(passed_out);

    xring_cs35_init_cfg_t cfg = xring_o81a_amp_default_cfg(0u);
    cfg.word_bits = 32u;
    cfg.slot_bits = 32u;
    cfg.gain_db = 0u;
    xring_cs35_step_t steps[XRING_CS35L42_V16_INIT_MAX_STEPS];
    uint32_t scnt = 0u;
    (void)xring_cs35l42_o81a_full_hw_init_program(steps, XRING_CS35L42_V16_INIT_MAX_STEPS, &cfg, 6144000u, &scnt);
    (void)xring_cs35l42_bypass_power_up_program(0u, steps, XRING_CS35L42_V16_INIT_MAX_STEPS, &scnt);
    (void)xring_cs35l42_bypass_unmute_program(0u, XRING_CS35_O81A_SAFE_PLAY_DB, steps, &scnt);
    uint32_t fbits = 0u;
    (void)xring_cs35l42_check_health_regs(XRING_CS35L42_EINT1_BST_OVP, 0u, XRING_CS35_EINT2_PLL_LOCK, 0u, &fbits);

    ViolinAudioHalStats *s = vah_stats_from_page(page);
    uint32_t changed = 0u;
    vah_attach(s, VAH_HAL_VERSION);
    (void)vah_kernel_set_transport(s, knob);
    (void)vah_transport_poll(s, &changed);
    vah_record_zts(s, 0, 1u, 2u, 3u);
    vah_record_start(s, 1u, 0, 1u);
    vah_record_stop(s, 1u, 0u);
    vah_record_client(s, 1, 2u, 3, "com.apple.mobilesafari");
    vah_record_cfg(s, 0);
    vah_record_will(s, VAH_IOOP_WRITE_MIX, 1);
    vah_record_begin(s, VAH_IOOP_CYCLE, 480u, 99u);
    vah_record_do(s, VAH_IOOP_WRITE_MIX, 3u, 480u, 3u, 4u, 0, 1, 1, 2, 3);
    vah_record_end(s, VAH_IOOP_CYCLE);
    size_t n = vah_format_hal(s, knob, out, cap);
    n += vah_format_halio(s, out, cap);
    return n + (size_t)scnt + (size_t)fbits;
}
