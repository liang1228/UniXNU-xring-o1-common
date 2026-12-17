/*
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * ViolinCryptexVfsLogic.h — Freestanding pure-C logic for Wave3.0b Track 3
 * (System-level Kernel VFS/Overlay Cryptex Path Alignment for Xiaomi Pad 7S Pro
 * `violin`, iPadOS 27.0.1 `24A446`, XNU 12377.121.6 `arm64e`).
 *
 * Zero libc dependencies: shared verbatim between host C11 TDD and isolated
 * kernel replacements (`kern_sysctl_cryptex.o` + `vfs_lookup_cryptex.o`).
 */
#ifndef VIOLIN_CRYPTEX_VFS_LOGIC_H
#define VIOLIN_CRYPTEX_VFS_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bit 3 (0x8) in dyld_flags instructs 24A446 dyld CacheFinder to skip _ignite(). */
#define VIOLIN_DYLD_FLAGS_SKIP_IGNITION_BIT (UINT64_C(1) << 3)

typedef struct violin_cryptex_dir_chain {
	bool is_dir;
	bool is_vroot;
	bool is_root_systemos_mount;
	const char *n0; /* vp name */
	const char *n1; /* parent name */
	bool p1_is_vroot;
	bool p1_same_mount;
	const char *n2; /* grandparent name */
	bool p2_is_vroot;
	bool p2_same_mount;
	bool p3_is_vroot;
	bool p3_same_mount;
} violin_cryptex_dir_chain_t;

static inline bool
violin_cryptex_streq(const char *a, const char *b)
{
	if (a == NULL || b == NULL) {
		return false;
	}
	while (*a != '\0' && *b != '\0') {
		if (*a != *b) {
			return false;
		}
		a++;
		b++;
	}
	return (*a == '\0' && *b == '\0');
}

/*
 * Filter PID 1's `kern.dyld_flags` write (from 24A446 dyld setupDyldCommPage):
 * clears bit 3 (0x8) so PID 2+ run read-only `"post-initproc"` ignition,
 * discover `/private/preboot/Cryptexes/OS`, and populate `_cryptexRootPath`.
 * Preserves all other bits (bit 0 forceCustomerCache, bit 35/37, etc.).
 */
static inline uint64_t
violin_cryptex_filter_dyld_flags(
	int pid,
	bool has_newptr,
	uint64_t flags,
	bool disabled,
	bool *did_clear_out)
{
	if (did_clear_out != NULL) {
		*did_clear_out = false;
	}
	if (!disabled && has_newptr && pid == 1 &&
	    (flags & VIOLIN_DYLD_FLAGS_SKIP_IGNITION_BIT) != 0) {
		if (did_clear_out != NULL) {
			*did_clear_out = true;
		}
		return flags & ~VIOLIN_DYLD_FLAGS_SKIP_IGNITION_BIT;
	}
	return flags;
}

/*
 * Matches ONLY the root Cryptex1,SystemOS union mount (`MNT_UNION` directly
 * covering `VROOT` of `MNT_ROOTFS`). Excludes `OS` (`MNT_ROOTFS`), `as_lib`
 * (`/usr/lib` bindfs), `/private/preboot` bindfs, and non-union bindfs views
 * (`/private/preboot/Cryptexes/OS/{usr,System}`).
 */
static inline bool
violin_cryptex_is_root_systemos_mount_flags(
	bool has_mp,
	bool is_union,
	bool has_covered,
	bool covered_is_vroot,
	bool has_lower_mp,
	bool lower_is_rootfs)
{
	return has_mp && is_union && has_covered && covered_is_vroot &&
	    has_lower_mp && lower_is_rootfs;
}

/* Fast O(1) leaf name filter before walking parent/grandparent vnodes. */
static inline bool
violin_cryptex_is_candidate_hidden_leaf(const char *n0)
{
	return violin_cryptex_streq(n0, "lib") || violin_cryptex_streq(n0, "objc");
}

/*
 * Matches ONLY `SystemOS:/usr/lib` and `SystemOS:/usr/lib/objc` on the root
 * `SystemOS` `MNT_UNION` mount (exact 25 OS-Cryptex-only `/usr/lib*` entries).
 * NEVER matches `/usr`, `/System/...`, decoy nested paths like `/System/usr/lib`,
 * `as_lib`, `OS`, or `/private/preboot/Cryptexes/OS/usr/...` bindfs views.
 */
static inline bool
violin_cryptex_is_hidden_systemos_dir(const violin_cryptex_dir_chain_t *c)
{
	if (c == NULL || !c->is_dir || c->is_vroot || !c->is_root_systemos_mount) {
		return false;
	}
	/* Case 1: SystemOS:/usr/lib */
	if (violin_cryptex_streq(c->n0, "lib")) {
		return c->p1_same_mount && !c->p1_is_vroot &&
		    violin_cryptex_streq(c->n1, "usr") &&
		    c->p2_same_mount && c->p2_is_vroot;
	}
	/* Case 2: SystemOS:/usr/lib/objc */
	if (violin_cryptex_streq(c->n0, "objc")) {
		return c->p1_same_mount && !c->p1_is_vroot &&
		    violin_cryptex_streq(c->n1, "lib") &&
		    c->p2_same_mount && !c->p2_is_vroot &&
		    violin_cryptex_streq(c->n2, "usr") &&
		    c->p3_same_mount && c->p3_is_vroot;
	}
	return false;
}

static inline bool
violin_cryptex_is_dot_component(const char *name, size_t namelen)
{
	return (name != NULL && namelen == 1U && name[0] == '.');
}

/*
 * Site 2 (`unionlookup:`) decision predicate: hide direct children of a hidden
 * root SystemOS directory so lookup falls through to the underlying OS rootfs.
 * Never skips when disabled, NAMEI_NOUNION, "..", or ".".
 */
static inline bool
violin_cryptex_should_skip_lookup(
	bool disabled,
	bool nounion,
	bool is_dotdot,
	const char *comp_name,
	size_t comp_len,
	bool dir_is_hidden)
{
	if (disabled || nounion || is_dotdot ||
	    violin_cryptex_is_dot_component(comp_name, comp_len)) {
		return false;
	}
	return dir_is_hidden;
}

/*
 * Site 1 (`lookup_traverse_union`) decision predicate: if union traversal
 * landed on a hidden root SystemOS directory (e.g. as_lib -> SystemOS:/usr/lib),
 * transparently skip one more union layer to OS:/usr/lib.
 */
static inline bool
violin_cryptex_should_skip_union_target(bool disabled, bool target_is_hidden)
{
	return !disabled && target_is_hidden;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_CRYPTEX_VFS_LOGIC_H */
