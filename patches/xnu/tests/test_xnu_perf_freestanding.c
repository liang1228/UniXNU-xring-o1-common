/*
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * test_xnu_perf_freestanding.c -- Freestanding aarch64 compile & stack-usage
 * verification target for ViolinXnuPerfCore.h:
 *   aarch64-linux-gnu-gcc -std=c11 -O2 -Wall -Wextra -Werror \
 *     -ffreestanding -nostdlib -mgeneral-regs-only -fstack-usage -c ...
 * Every exported wrapper must stay well under 2048 B stack usage and emit 0 FP/SIMD.
 */
#include "ViolinXnuPerfCore.h"

uint32_t
fs_bootarg(bool present, uint32_t raw, bool def)
{
	return violin_perf_bootarg_enabled(present, raw, def);
}

uint32_t
fs_ssbs(uint64_t pfr1, uint32_t enabled, uint32_t base_cpsr)
{
	return violin_perf_user64_cpsr(base_cpsr, violin_perf_calc_user_ssbs64(pfr1, enabled));
}

violin_perf_isar0_crypto_t
fs_crypto(uint64_t isar0, uint32_t enabled)
{
	return violin_perf_decode_isar0_crypto(isar0, enabled);
}

uint32_t
fs_ccidx(uint64_t mmfr2, uint64_t ccsidr, uint32_t enabled, uint32_t page_size, uint32_t *out_colors)
{
	violin_perf_ccsidr_t g = violin_perf_decode_ccsidr(mmfr2, ccsidr, enabled);
	if (out_colors != NULL) {
		*out_colors = violin_perf_cache_colors(g.num_sets, g.line_size, page_size);
	}
	return violin_perf_cache_bytes_u32(g.num_sets, g.line_size, g.assoc);
}

bool
fs_idle_and_io(uint32_t enabled, uint64_t lat, uint64_t pop, unsigned int wimg, uint64_t pa, uint32_t sz)
{
	return violin_perf_use_local_idle_tlb(enabled) &&
	       violin_perf_should_skip_set_idle_pop(enabled, lat) &&
	       violin_perf_should_skip_clear_idle_pop(enabled, true, pop) &&
	       violin_perf_wimg_is_noncacheable(wimg, 1u, 4u, 7u) &&
	       (violin_perf_first_page_chunk(pa, sz, 4096u) > 0u);
}

uint32_t
fs_ui_tg_and_wi(const char *name, uint32_t cur_flags, uint32_t wi_type)
{
	uint32_t f = cur_flags;
	if (violin_perf_is_ui_critical_tg_name(name)) {
		f |= violin_perf_tg_ui_critical_add_flags(f, 0xffu, 0u, 0x4u, 0x400u);
	}
	return violin_perf_wi_tg_flags(wi_type, 2u, 3u, true, f, 0u, 0x4u, 0x400u);
}
