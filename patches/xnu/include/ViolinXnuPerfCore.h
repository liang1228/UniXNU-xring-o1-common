/*
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * ViolinXnuPerfCore.h -- Freestanding C11 pure policy & bit-decoding helpers
 * for isolated XNU RELEASE_ARM64_BCM2837 performance overrides on Xiaomi Pad
 * 7S Pro (violin / O81A / XRING O1 10-core arm64e, iPadOS 27.0.1 24A446).
 *
 * Shared verbatim between dual-compiler Host TDD (GCC ASan+UBSan, Clang
 * UBSan-trap, freestanding aarch64 -mgeneral-regs-only -fstack-usage) and
 * the 8 isolated Plan E XNU osfmk/RELEASE object overrides:
 *   commpage.o, status.o, cpuid.o, arm_init.o, rtclock.o, caches.o,
 *   thread_group.o, work_interval.o.
 *
 * Zero libc dependencies; zero floating-point/SIMD operations.
 */
#ifndef VIOLIN_XNU_PERF_CORE_H
#define VIOLIN_XNU_PERF_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Architectural register bitfields (ARMv8 / ARMv9.2)
 * ========================================================================= */
#define VIOLIN_PERF_PFR1_SSBS_SHIFT        4u
#define VIOLIN_PERF_PFR1_SSBS_FIELD_MASK   0xFULL
#define VIOLIN_PERF_PSR64_SSBS_64          (1u << 12u)

#define VIOLIN_PERF_ISAR0_AES_SHIFT        4u
#define VIOLIN_PERF_ISAR0_SHA1_SHIFT       8u
#define VIOLIN_PERF_ISAR0_SHA2_SHIFT       12u
#define VIOLIN_PERF_ISAR0_FIELD_MASK       0xFULL

#define VIOLIN_PERF_MMFR2_CCIDX_SHIFT      20u
#define VIOLIN_PERF_MMFR2_CCIDX_FIELD_MASK 0xFULL
#define VIOLIN_PERF_CCSIDR_CTYPE_WB        0x4u

#define VIOLIN_PERF_TG_NAME_MAX            32u

/* =========================================================================
 * Boot-arg boolean sanitization
 * ========================================================================= */
static inline uint32_t
violin_perf_bootarg_enabled(bool arg_present, uint32_t raw_value, bool default_enabled)
{
	if (!arg_present) {
		return default_enabled ? 1u : 0u;
	}
	return (raw_value != 0u) ? 1u : 0u;
}

/* =========================================================================
 * 1. User EL0 PSTATE.SSBS=1 default (0032-x1e-user-ssbs-default)
 * ========================================================================= */
static inline uint32_t
violin_perf_pfr1_ssbs_level(uint64_t id_aa64pfr1_el1)
{
	return (uint32_t)((id_aa64pfr1_el1 >> VIOLIN_PERF_PFR1_SSBS_SHIFT) &
	                  VIOLIN_PERF_PFR1_SSBS_FIELD_MASK);
}

static inline uint32_t
violin_perf_calc_user_ssbs64(uint64_t id_aa64pfr1_el1, uint32_t enabled)
{
	if (enabled == 0u) {
		return 0u;
	}
	if (violin_perf_pfr1_ssbs_level(id_aa64pfr1_el1) >= 1u) {
		return VIOLIN_PERF_PSR64_SSBS_64;
	}
	return 0u;
}

static inline uint32_t
violin_perf_user64_cpsr(uint32_t base_user64_cpsr, uint32_t ssbs_mask)
{
	return base_user64_cpsr | (ssbs_mask & VIOLIN_PERF_PSR64_SSBS_64);
}

/* =========================================================================
 * 2. ID_AA64ISAR0_EL1 user crypto feature reporting (0033)
 * ========================================================================= */
typedef struct {
	uint8_t has_aes;
	uint8_t has_pmull;
	uint8_t has_sha1;
	uint8_t has_sha256;
	uint8_t has_armv8_crypto;
} violin_perf_isar0_crypto_t;

static inline violin_perf_isar0_crypto_t
violin_perf_decode_isar0_crypto(uint64_t id_aa64isar0_el1, uint32_t enabled)
{
	violin_perf_isar0_crypto_t out = { 0u, 0u, 0u, 0u, 0u };
	if (enabled == 0u) {
		return out;
	}

	uint64_t aes_field  = (id_aa64isar0_el1 >> VIOLIN_PERF_ISAR0_AES_SHIFT) &
	                      VIOLIN_PERF_ISAR0_FIELD_MASK;
	uint64_t sha1_field = (id_aa64isar0_el1 >> VIOLIN_PERF_ISAR0_SHA1_SHIFT) &
	                      VIOLIN_PERF_ISAR0_FIELD_MASK;
	uint64_t sha2_field = (id_aa64isar0_el1 >> VIOLIN_PERF_ISAR0_SHA2_SHIFT) &
	                      VIOLIN_PERF_ISAR0_FIELD_MASK;

	out.has_aes    = (aes_field >= 1ULL) ? 1u : 0u;
	out.has_pmull  = (aes_field >= 2ULL) ? 1u : 0u;
	out.has_sha1   = (sha1_field >= 1ULL) ? 1u : 0u;
	out.has_sha256 = (sha2_field >= 1ULL) ? 1u : 0u;
	out.has_armv8_crypto = (out.has_aes && out.has_pmull &&
	                        out.has_sha1 && out.has_sha256) ? 1u : 0u;
	return out;
}

/* =========================================================================
 * 3. FEAT_CCIDX 64-bit CCSIDR_EL1 cache geometry decoding (0031)
 * ========================================================================= */
typedef struct {
	uint32_t line_size;
	uint32_t assoc;
	uint32_t num_sets;
	uint32_t c_type;
	uint8_t  used_ccidx;
} violin_perf_ccsidr_t;

static inline bool
violin_perf_mmfr2_has_ccidx(uint64_t id_aa64mmfr2_el1)
{
	uint64_t ccidx = (id_aa64mmfr2_el1 >> VIOLIN_PERF_MMFR2_CCIDX_SHIFT) &
	                 VIOLIN_PERF_MMFR2_CCIDX_FIELD_MASK;
	return (ccidx == 1ULL);
}

static inline violin_perf_ccsidr_t
violin_perf_decode_ccsidr(uint64_t id_aa64mmfr2_el1, uint64_t ccsidr_el1, uint32_t ccidx_enabled)
{
	violin_perf_ccsidr_t geo;
	uint32_t ls_bits = (uint32_t)(ccsidr_el1 & 0x7ULL);
	geo.line_size = 4u * (1u << (ls_bits + 2u));

	if (ccidx_enabled != 0u && violin_perf_mmfr2_has_ccidx(id_aa64mmfr2_el1)) {
		geo.assoc      = (uint32_t)((ccsidr_el1 >> 3u) & 0x1FFFFFULL) + 1u;
		geo.num_sets   = (uint32_t)((ccsidr_el1 >> 32u) & 0xFFFFFFULL) + 1u;
		geo.c_type     = VIOLIN_PERF_CCSIDR_CTYPE_WB;
		geo.used_ccidx = 1u;
	} else {
		geo.assoc      = (uint32_t)((ccsidr_el1 >> 3u) & 0x3FFULL) + 1u;
		geo.num_sets   = (uint32_t)((ccsidr_el1 >> 13u) & 0x7FFFULL) + 1u;
		geo.c_type     = (uint32_t)((ccsidr_el1 >> 28u) & 0xFULL);
		geo.used_ccidx = 0u;
	}
	return geo;
}

static inline uint32_t
violin_perf_cache_bytes_u32(uint32_t num_sets, uint32_t line_size, uint32_t assoc)
{
	uint64_t set_bytes = (uint64_t)num_sets * (uint64_t)line_size;
	if (assoc != 0u && set_bytes > (UINT64_MAX / (uint64_t)assoc)) {
		return UINT32_MAX;
	}
	uint64_t total = set_bytes * (uint64_t)assoc;
	return (total > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)total;
}

static inline uint32_t
violin_perf_cache_colors(uint32_t num_sets, uint32_t line_size, uint32_t pg_bytes)
{
	if (pg_bytes == 0u) {
		return 0u;
	}
	uint64_t way_bytes = (uint64_t)num_sets * (uint64_t)line_size;
	uint64_t colors = way_bytes / (uint64_t)pg_bytes;
	return (colors > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)colors;
}

/* =========================================================================
 * 4. Idle TLB, IdlePop zero-latency fast-path, and non-cacheable WIMG skip (0025)
 * ========================================================================= */
static inline bool
violin_perf_use_local_idle_tlb(uint32_t enabled)
{
	return (enabled != 0u);
}

static inline bool
violin_perf_should_skip_set_idle_pop(uint32_t enabled, uint64_t cpu_idle_latency)
{
	return (enabled != 0u && cpu_idle_latency == 0ULL);
}

static inline bool
violin_perf_should_skip_clear_idle_pop(uint32_t enabled, bool wfi, uint64_t cpu_idle_pop)
{
	return (enabled != 0u && wfi && cpu_idle_pop == 0ULL);
}

static inline bool
violin_perf_wimg_is_noncacheable(
	unsigned int wimg,
	unsigned int wimg_io,
	unsigned int wimg_wcomb,
	unsigned int wimg_rt)
{
	return (wimg == wimg_io || wimg == wimg_wcomb || wimg == wimg_rt);
}

static inline uint32_t
violin_perf_first_page_chunk(uint64_t paddr, uint32_t size, uint32_t pg_bytes)
{
	if (size == 0u || pg_bytes == 0u || (pg_bytes & (pg_bytes - 1u)) != 0u) {
		return 0u;
	}
	uint32_t offset = (uint32_t)(paddr & (uint64_t)(pg_bytes - 1u));
	uint32_t avail  = pg_bytes - offset;
	return (size < avail) ? size : avail;
}

/* =========================================================================
 * 5. UI-critical thread_group and work_interval policy helpers (0024)
 * ========================================================================= */
static inline bool
violin_perf_streq_bounded(const char *a, const char *b, size_t max_len)
{
	if (a == NULL || b == NULL) {
		return false;
	}
	for (size_t i = 0u; i < max_len; i++) {
		unsigned char ca = (unsigned char)a[i];
		unsigned char cb = (unsigned char)b[i];
		if (ca != cb) {
			return false;
		}
		if (ca == 0u) {
			return true;
		}
	}
	/* Neither string terminated within max_len bytes -> not equal to any bounded target. */
	return false;
}

static inline bool
violin_perf_is_ui_critical_tg_name(const char *name)
{
	if (name == NULL || name[0] == '\0') {
		return false;
	}
	return violin_perf_streq_bounded(name, "backboardd", VIOLIN_PERF_TG_NAME_MAX) ||
	       violin_perf_streq_bounded(name, "com.apple.backboardd", VIOLIN_PERF_TG_NAME_MAX) ||
	       violin_perf_streq_bounded(name, "SpringBoard", VIOLIN_PERF_TG_NAME_MAX) ||
	       violin_perf_streq_bounded(name, "com.apple.SpringBoard", VIOLIN_PERF_TG_NAME_MAX) ||
	       violin_perf_streq_bounded(name, "WindowServer", VIOLIN_PERF_TG_NAME_MAX) ||
	       violin_perf_streq_bounded(name, "com.apple.WindowServer", VIOLIN_PERF_TG_NAME_MAX);
}

static inline uint32_t
violin_perf_tg_ui_critical_add_flags(
	uint32_t cur_flags,
	uint32_t excl_mask,
	uint32_t flag_default,
	uint32_t flag_critical,
	uint32_t flag_strict_timers)
{
	uint32_t add = flag_strict_timers;
	if ((cur_flags & excl_mask) == flag_default) {
		add |= flag_critical;
	}
	return add;
}

static inline uint32_t
violin_perf_wi_tg_flags(
	uint32_t wi_type,
	uint32_t ca_render_type,
	uint32_t frame_comp_type,
	bool has_home,
	uint32_t home_flags,
	uint32_t flag_default,
	uint32_t flag_critical,
	uint32_t flag_strict_timers)
{
	uint32_t mask = flag_critical | flag_strict_timers;
	if (wi_type == ca_render_type || wi_type == frame_comp_type) {
		return mask;
	}
	if (has_home) {
		return home_flags & mask;
	}
	return flag_default;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_XNU_PERF_CORE_H */
