/*
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * ViolinCryptexSrLogic.h — Freestanding pure-C logic for Wave3.0c Track 2
 * (Cryptex bindfs shared-region trust validation for `bsd/vm/vm_unix.c`).
 *
 * Zero libc dependencies: shared verbatim between host C11 TDD and isolated
 * kernel object replacement (`vm_unix_cryptex.o` -> `bsd/RELEASE/vm_unix.o`).
 */
#ifndef VIOLIN_CRYPTEX_SR_LOGIC_H
#define VIOLIN_CRYPTEX_SR_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct violin_cryptex_sr_check {
	bool disabled;
	bool rdir_is_rootvnode;
	bool vp_is_vreg;
	bool vp_is_bindfs_tag;
	bool mp_valid;
	bool mp_rdonly;
	bool mp_local;
	bool mp_is_union;
	const char *mp_fstypename;
	bool preboot_valid;
	bool preboot_rdonly;
	bool cryptex_sys_valid;
	bool cryptex_sys_is_dir;
	bool cryptex_sys_is_vroot;
	bool vp_mount_eq_cryptex_sys;
	bool cryptex_sys_covered_on_preboot;
	bool parent_matches_trusted_scdir;
} violin_cryptex_sr_check_t;

static inline bool
violin_cryptex_sr_streq(const char *a, const char *b)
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
 * Fail-closed trust gate for isolated-shared-region / DriverKit processes
 * opening dyld shared caches via violin's read-only non-union `bindfs` view at
 * `/private/preboot/Cryptexes/OS/System` (`native_cryptex_os_view()`).
 *
 * Requires ALL invariants simultaneously:
 *  - `cryptex-vfs-disable=1` boot-arg NOT set
 *  - Process root dir is system `rootvnode` (never chroot)
 *  - Regular file (`VREG`) with `VT_BINDFS` tag on a local, read-only,
 *    non-union `bindfs` mount
 *  - Mount equals the exact `VROOT` mount of `/private/preboot/Cryptexes/OS/System`
 *  - That mount covers a vnode on the read-only `/private/preboot/Cryptexes` mount
 *  - File's parent directory is strictly one of the two Apple dyld cache dirs
 *    (`.../System/Library/Caches/com.apple.dyld` or
 *     `.../System/DriverKit/System/Library/dyld`).
 */
static inline bool
violin_cryptex_sr_is_trusted_bindfs(const violin_cryptex_sr_check_t *c)
{
	if (c == NULL || c->disabled) {
		return false;
	}
	return c->rdir_is_rootvnode &&
	    c->vp_is_vreg &&
	    c->vp_is_bindfs_tag &&
	    c->mp_valid &&
	    c->mp_rdonly &&
	    c->mp_local &&
	    !c->mp_is_union &&
	    violin_cryptex_sr_streq(c->mp_fstypename, "bindfs") &&
	    c->preboot_valid &&
	    c->preboot_rdonly &&
	    c->cryptex_sys_valid &&
	    c->cryptex_sys_is_dir &&
	    c->cryptex_sys_is_vroot &&
	    c->vp_mount_eq_cryptex_sys &&
	    c->cryptex_sys_covered_on_preboot &&
	    c->parent_matches_trusted_scdir;
}

/*
 * `bind_getnewvnode()` initializes `vnfs_filesize = 0` (`ui_size = 0`).
 * Sync UBC size to the real APFS lower-vnode size before mapping into a shared
 * region so `memory_object_cluster_size()` sees the real file extent immediately.
 */
static inline bool
violin_cryptex_sr_needs_ubc_size_sync(bool cryptex_bindfs, int64_t file_size, int64_t ubc_size)
{
	return cryptex_bindfs && file_size > 0 && ubc_size < file_size;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_CRYPTEX_SR_LOGIC_H */
