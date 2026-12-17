/*
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * test_xnu_perf_core.c -- Exhaustive Host TDD suite for ViolinXnuPerfCore.h.
 * Compiled and executed under:
 *   1. gcc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined
 *   2. clang -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=undefined -fsanitize-trap=undefined
 */
#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ViolinXnuPerfCore.h"

static unsigned g_checks = 0;

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
		return 1; \
	} \
	g_checks++; \
} while (0)

static int
test_bootarg_sanitization(void)
{
	CHECK(violin_perf_bootarg_enabled(false, 0u, true) == 1u);
	CHECK(violin_perf_bootarg_enabled(false, 1u, false) == 0u);
	CHECK(violin_perf_bootarg_enabled(false, 99u, false) == 0u);
	CHECK(violin_perf_bootarg_enabled(true, 0u, true) == 0u);
	CHECK(violin_perf_bootarg_enabled(true, 1u, false) == 1u);
	CHECK(violin_perf_bootarg_enabled(true, 2u, false) == 1u);
	CHECK(violin_perf_bootarg_enabled(true, UINT32_MAX, false) == 1u);
	return 0;
}

static int
test_ssbs_el0_policy(void)
{
	/* Exhaustive sweep of PFR1.SSBS field values 0..15 */
	for (uint64_t lvl = 0; lvl <= 15ULL; lvl++) {
		uint64_t pfr1 = (lvl << 4) | 0xA5A5000000000001ULL;
		CHECK(violin_perf_pfr1_ssbs_level(pfr1) == (uint32_t)lvl);
		uint32_t expect_on = (lvl >= 1ULL) ? VIOLIN_PERF_PSR64_SSBS_64 : 0u;
		CHECK(violin_perf_calc_user_ssbs64(pfr1, 1u) == expect_on);
		CHECK(violin_perf_calc_user_ssbs64(pfr1, 0u) == 0u);
	}

	/* CPSR construction must never leak non-SSBS bits (e.g. EL1 mode or DAIF) */
	CHECK(violin_perf_user64_cpsr(0u, VIOLIN_PERF_PSR64_SSBS_64) == 0x1000u);
	CHECK(violin_perf_user64_cpsr(0u, 0xFFFFFFFFu) == 0x1000u);
	CHECK(violin_perf_user64_cpsr(0u, 0u) == 0u);
	CHECK(violin_perf_user64_cpsr(0x60000000u, VIOLIN_PERF_PSR64_SSBS_64) == 0x60001000u);
	return 0;
}

static int
test_isar0_crypto_decode(void)
{
	/* Full ARMv8/v9 crypto (XRING O1: AES=2(PMULL), SHA1=1, SHA2=2(SHA512)) */
	uint64_t o1_isar0 = (2ULL << 4) | (1ULL << 8) | (2ULL << 12) | (1ULL << 16);
	violin_perf_isar0_crypto_t c = violin_perf_decode_isar0_crypto(o1_isar0, 1u);
	CHECK(c.has_aes == 1u);
	CHECK(c.has_pmull == 1u);
	CHECK(c.has_sha1 == 1u);
	CHECK(c.has_sha256 == 1u);
	CHECK(c.has_armv8_crypto == 1u);

	/* Boot-arg disabled -> all 0 regardless of hardware */
	violin_perf_isar0_crypto_t off = violin_perf_decode_isar0_crypto(o1_isar0, 0u);
	CHECK(off.has_aes == 0u && off.has_pmull == 0u && off.has_sha1 == 0u &&
	      off.has_sha256 == 0u && off.has_armv8_crypto == 0u);

	/* Exhaustive 3x2x3 matrix of (AES in 0..2, SHA1 in 0..1, SHA2 in 0..2) */
	for (uint64_t aes = 0; aes <= 2ULL; aes++) {
		for (uint64_t sha1 = 0; sha1 <= 1ULL; sha1++) {
			for (uint64_t sha2 = 0; sha2 <= 2ULL; sha2++) {
				uint64_t reg = (aes << 4) | (sha1 << 8) | (sha2 << 12);
				violin_perf_isar0_crypto_t r = violin_perf_decode_isar0_crypto(reg, 1u);
				CHECK(r.has_aes == (aes >= 1ULL ? 1u : 0u));
				CHECK(r.has_pmull == (aes >= 2ULL ? 1u : 0u));
				CHECK(r.has_sha1 == (sha1 >= 1ULL ? 1u : 0u));
				CHECK(r.has_sha256 == (sha2 >= 1ULL ? 1u : 0u));
				uint8_t expect_cap = (aes >= 2ULL && sha1 >= 1ULL && sha2 >= 1ULL) ? 1u : 0u;
				CHECK(r.has_armv8_crypto == expect_cap);
			}
		}
	}
	return 0;
}

static int
test_ccidx_cache_geometry(void)
{
	uint64_t mmfr2_ccidx1 = 1ULL << 20;
	uint64_t mmfr2_ccidx0 = 0ULL;
	uint64_t mmfr2_ccidx_other = 2ULL << 20;

	CHECK(violin_perf_mmfr2_has_ccidx(mmfr2_ccidx1) == true);
	CHECK(violin_perf_mmfr2_has_ccidx(mmfr2_ccidx0) == false);
	CHECK(violin_perf_mmfr2_has_ccidx(mmfr2_ccidx_other) == false);

	/* All 8 LineSize exponents (0..7 => 16 B .. 2048 B) */
	for (uint32_t exp = 0u; exp < 8u; exp++) {
		violin_perf_ccsidr_t g = violin_perf_decode_ccsidr(mmfr2_ccidx1, (uint64_t)exp, 1u);
		CHECK(g.line_size == (16u << exp));
		CHECK(g.used_ccidx == 1u);
	}

	/* XRING O1 / Cortex-X925 L1D (64 KiB, 4-way, 64B line, 256 sets) with FEAT_CCIDX=1 */
	uint64_t ccsidr_l1d_64k = 2ULL | (3ULL << 3) | (255ULL << 32);
	violin_perf_ccsidr_t g1 = violin_perf_decode_ccsidr(mmfr2_ccidx1, ccsidr_l1d_64k, 1u);
	CHECK(g1.used_ccidx == 1u);
	CHECK(g1.line_size == 64u);
	CHECK(g1.assoc == 4u);
	CHECK(g1.num_sets == 256u);
	CHECK(g1.c_type == VIOLIN_PERF_CCSIDR_CTYPE_WB);
	CHECK(violin_perf_cache_bytes_u32(g1.num_sets, g1.line_size, g1.assoc) == 65536u);

	/* Cortex-X925 L2 (2 MiB, 16-way, 64B line, 2048 sets) with FEAT_CCIDX=1 */
	uint64_t ccsidr_l2_2m = 2ULL | (15ULL << 3) | (2047ULL << 32);
	violin_perf_ccsidr_t g2 = violin_perf_decode_ccsidr(mmfr2_ccidx1, ccsidr_l2_2m, 1u);
	CHECK(g2.used_ccidx == 1u);
	CHECK(g2.line_size == 64u);
	CHECK(g2.assoc == 16u);
	CHECK(g2.num_sets == 2048u);
	CHECK(violin_perf_cache_bytes_u32(g2.num_sets, g2.line_size, g2.assoc) == 2u * 1024u * 1024u);
	CHECK(violin_perf_cache_colors(g2.num_sets, g2.line_size, 4096u) == 32u);
	CHECK(violin_perf_cache_colors(g2.num_sets, g2.line_size, 16384u) == 8u);

	/* 16 MiB L3 (16-way, 64B line, 16384 sets) with FEAT_CCIDX=1 */
	uint64_t ccsidr_l3_16m = 2ULL | (15ULL << 3) | (16383ULL << 32);
	violin_perf_ccsidr_t g3 = violin_perf_decode_ccsidr(mmfr2_ccidx1, ccsidr_l3_16m, 1u);
	CHECK(violin_perf_cache_bytes_u32(g3.num_sets, g3.line_size, g3.assoc) == 16u * 1024u * 1024u);
	CHECK(violin_perf_cache_colors(g3.num_sets, g3.line_size, 4096u) == 256u);

	/* Legacy 32-bit CCSIDR_EL1 (CCIDX=0): 32 KiB, 4-way, 64B line, 128 sets, WB (0x4) */
	uint64_t ccsidr_legacy = 2ULL | (3ULL << 3) | (127ULL << 13) | (0x4ULL << 28);
	violin_perf_ccsidr_t gl = violin_perf_decode_ccsidr(mmfr2_ccidx0, ccsidr_legacy, 1u);
	CHECK(gl.used_ccidx == 0u);
	CHECK(gl.line_size == 64u);
	CHECK(gl.assoc == 4u);
	CHECK(gl.num_sets == 128u);
	CHECK(gl.c_type == 0x4u);
	CHECK(violin_perf_cache_bytes_u32(gl.num_sets, gl.line_size, gl.assoc) == 32768u);

	/* Boot-arg violin_ccidx=0 forces legacy 32-bit decode even if HW has CCIDX=1 */
	violin_perf_ccsidr_t g_off = violin_perf_decode_ccsidr(mmfr2_ccidx1, ccsidr_l1d_64k, 0u);
	CHECK(g_off.used_ccidx == 0u);
	CHECK(g_off.num_sets == 1u);
	CHECK(g_off.c_type == 0u);

	/* Overflow / zero-division guards */
	uint64_t max_ccsidr = 0xFFFFFFFFFFFFFFFFULL;
	violin_perf_ccsidr_t gm = violin_perf_decode_ccsidr(mmfr2_ccidx1, max_ccsidr, 1u);
	CHECK(gm.line_size == 2048u);
	CHECK(gm.assoc == 0x200000u);
	CHECK(gm.num_sets == 0x1000000u);
	CHECK(violin_perf_cache_bytes_u32(gm.num_sets, gm.line_size, gm.assoc) == UINT32_MAX);
	CHECK(violin_perf_cache_colors(gm.num_sets, gm.line_size, 0u) == 0u);
	CHECK(violin_perf_cache_colors(gm.num_sets, gm.line_size, 1u) == UINT32_MAX);
	return 0;
}

static int
test_idle_and_io_helpers(void)
{
	/* Idle local TLB toggle */
	CHECK(violin_perf_use_local_idle_tlb(1u) == true);
	CHECK(violin_perf_use_local_idle_tlb(0u) == false);

	/* SetIdlePop / ClearIdlePop zero-latency fast-path */
	CHECK(violin_perf_should_skip_set_idle_pop(1u, 0ULL) == true);
	CHECK(violin_perf_should_skip_set_idle_pop(1u, 100ULL) == false);
	CHECK(violin_perf_should_skip_set_idle_pop(0u, 0ULL) == false);

	CHECK(violin_perf_should_skip_clear_idle_pop(1u, true, 0ULL) == true);
	CHECK(violin_perf_should_skip_clear_idle_pop(1u, false, 0ULL) == false);
	CHECK(violin_perf_should_skip_clear_idle_pop(1u, true, 1234ULL) == false);
	CHECK(violin_perf_should_skip_clear_idle_pop(0u, true, 0ULL) == false);

	/* Non-cacheable WIMG classification */
	const unsigned W_IO = 0x1u, W_WCOMB = 0x4u, W_RT = 0x7u, W_WB = 0x0u;
	CHECK(violin_perf_wimg_is_noncacheable(W_IO, W_IO, W_WCOMB, W_RT) == true);
	CHECK(violin_perf_wimg_is_noncacheable(W_WCOMB, W_IO, W_WCOMB, W_RT) == true);
	CHECK(violin_perf_wimg_is_noncacheable(W_RT, W_IO, W_WCOMB, W_RT) == true);
	CHECK(violin_perf_wimg_is_noncacheable(W_WB, W_IO, W_WCOMB, W_RT) == false);

	/* First page chunk helper (4 KiB and 16 KiB + edge cases) */
	CHECK(violin_perf_first_page_chunk(0x1000ULL, 0u, 4096u) == 0u);
	CHECK(violin_perf_first_page_chunk(0x1000ULL, 100u, 0u) == 0u);
	CHECK(violin_perf_first_page_chunk(0x1000ULL, 100u, 3000u) == 0u);
	CHECK(violin_perf_first_page_chunk(0x1000ULL, 100u, 4096u) == 100u);
	CHECK(violin_perf_first_page_chunk(0x1F00ULL, 512u, 4096u) == 256u);
	CHECK(violin_perf_first_page_chunk(0x1000ULL, 8192u, 4096u) == 4096u);
	CHECK(violin_perf_first_page_chunk(0x4000ULL, 32768u, 16384u) == 16384u);
	CHECK(violin_perf_first_page_chunk(0x7FF0ULL, 64u, 16384u) == 16u);
	return 0;
}

static int
test_ui_critical_tg_and_work_interval(void)
{
	/* Exact TG name matching */
	CHECK(violin_perf_is_ui_critical_tg_name("backboardd") == true);
	CHECK(violin_perf_is_ui_critical_tg_name("com.apple.backboardd") == true);
	CHECK(violin_perf_is_ui_critical_tg_name("SpringBoard") == true);
	CHECK(violin_perf_is_ui_critical_tg_name("com.apple.SpringBoard") == true);
	CHECK(violin_perf_is_ui_critical_tg_name("WindowServer") == true);
	CHECK(violin_perf_is_ui_critical_tg_name("com.apple.WindowServer") == true);

	/* Negative / boundary / 32+ char strings */
	CHECK(violin_perf_is_ui_critical_tg_name(NULL) == false);
	CHECK(violin_perf_is_ui_critical_tg_name("") == false);
	CHECK(violin_perf_is_ui_critical_tg_name("system") == false);
	CHECK(violin_perf_is_ui_critical_tg_name("background") == false);
	CHECK(violin_perf_is_ui_critical_tg_name("backboardd2") == false);
	CHECK(violin_perf_is_ui_critical_tg_name("SpringBoardHelper") == false);
	CHECK(violin_perf_is_ui_critical_tg_name("com.apple.springboard") == false);
	CHECK(violin_perf_is_ui_critical_tg_name("0123456789012345678901234567890123456789") == false);
	CHECK(violin_perf_streq_bounded(NULL, "a", 4u) == false);
	CHECK(violin_perf_streq_bounded("a", NULL, 4u) == false);

	/* Flag calculation preserves existing non-default exclusive flags! */
	const uint32_t EXCL = 0xffu, F_DEF = 0x0u, F_APP = 0x2u, F_CRIT = 0x4u, F_STRICT = 0x400u;
	CHECK(violin_perf_tg_ui_critical_add_flags(F_DEF, EXCL, F_DEF, F_CRIT, F_STRICT) == (F_CRIT | F_STRICT));
	CHECK(violin_perf_tg_ui_critical_add_flags(F_APP, EXCL, F_DEF, F_CRIT, F_STRICT) == F_STRICT);
	CHECK(violin_perf_tg_ui_critical_add_flags(F_CRIT, EXCL, F_DEF, F_CRIT, F_STRICT) == F_STRICT);

	/* Work interval TG flag selection */
	CHECK(violin_perf_wi_tg_flags(2u, 2u, 3u, false, 0u, F_DEF, F_CRIT, F_STRICT) == (F_CRIT | F_STRICT));
	CHECK(violin_perf_wi_tg_flags(3u, 2u, 3u, false, 0u, F_DEF, F_CRIT, F_STRICT) == (F_CRIT | F_STRICT));
	CHECK(violin_perf_wi_tg_flags(1u, 2u, 3u, true, F_CRIT | F_STRICT | 0x100u, F_DEF, F_CRIT, F_STRICT) == (F_CRIT | F_STRICT));
	CHECK(violin_perf_wi_tg_flags(1u, 2u, 3u, true, F_APP, F_DEF, F_CRIT, F_STRICT) == F_DEF);
	CHECK(violin_perf_wi_tg_flags(1u, 2u, 3u, false, F_CRIT, F_DEF, F_CRIT, F_STRICT) == F_DEF);
	return 0;
}

int
main(void)
{
	if (test_bootarg_sanitization() != 0) return 1;
	if (test_ssbs_el0_policy() != 0) return 1;
	if (test_isar0_crypto_decode() != 0) return 1;
	if (test_ccidx_cache_geometry() != 0) return 1;
	if (test_idle_and_io_helpers() != 0) return 1;
	if (test_ui_critical_tg_and_work_interval() != 0) return 1;
	printf("VIOLIN_XNU_PERF_CORE_TDD_PASS checks=%u\n", g_checks);
	return 0;
}
