/*
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Host TDD suite for Wave3.0c Track 2 (`ViolinCryptexSrLogic.h` + simulated
 * `shared_region_map_and_slide_setup` vnode lookup/refcount/security model).
 *
 * Verifies:
 *  - Trusted OS Cryptex DSC (/private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e) ALLOWED
 *  - Trusted DriverKit Cryptex DSC (/private/preboot/Cryptexes/OS/System/DriverKit/System/Library/dyld/dyld_shared_cache_arm64e) ALLOWED
 *  - Writable mount, non-local mount, union mount, non-bindfs mount, chroot rdir, wrong vnode type,
 *    wrong tag, unmounted subdir (!VROOT), mount outside /private/preboot/Cryptexes, arbitrary file
 *    outside trusted dyld cache dirs, and cryptex-vfs-disable=1 ALL REJECTED (EPERM)!
 *  - UBC ui_size sync when bindfs ui_size == 0 < file_size (and skipped for non-bindfs / already synced).
 *  - Strict 0 vnode iocount leaks across EVERY success and failure path (including lookup errors!).
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ViolinCryptexSrLogic.h"

#define SIM_MNT_RDONLY  0x01U
#define SIM_MNT_LOCAL   0x02U
#define SIM_MNT_UNION   0x04U
#define SIM_MNT_ROOTFS  0x08U

#define SIM_VROOT       0x01U

#define SIM_VDIR        1
#define SIM_VREG        2
#define SIM_VLNK        3

#define SIM_VT_APFS     1
#define SIM_VT_BINDFS   2

typedef struct sim_mount sim_mount_t;
typedef struct sim_vnode sim_vnode_t;

struct sim_mount {
	const char *fstype;
	uint32_t flags;
	sim_vnode_t *covered;
};

struct sim_vnode {
	const char *path;
	int vtype;
	int vtag;
	uint32_t vflag;
	sim_mount_t *mp;
	sim_vnode_t *parent;
	int64_t file_size;
	int64_t ubc_size;
	int iocount;
};

typedef struct sim_env {
	sim_mount_t mp_root;
	sim_mount_t mp_preboot;
	sim_mount_t mp_cryptex_sys;
	sim_mount_t mp_evil_rw;
	sim_mount_t mp_evil_union;
	sim_mount_t mp_evil_other;

	sim_vnode_t vnodes[24];
	size_t nvnodes;

	sim_vnode_t *rootvnode;
	bool disabled;
	bool fail_lookup_preboot;
	bool fail_lookup_cryptex_sys;
	bool fail_lookup_os_scdir;
	bool fail_lookup_dk_scdir;
	uint64_t allowed_count;
} sim_env_t;

static sim_vnode_t *
sim_add(sim_env_t *e, const char *path, int vtype, int vtag, uint32_t vflag,
    sim_mount_t *mp, sim_vnode_t *parent, int64_t fsz, int64_t usz)
{
	assert(e->nvnodes < 24);
	sim_vnode_t *v = &e->vnodes[e->nvnodes++];
	memset(v, 0, sizeof(*v));
	v->path = path;
	v->vtype = vtype;
	v->vtag = vtag;
	v->vflag = vflag;
	v->mp = mp;
	v->parent = parent;
	v->file_size = fsz;
	v->ubc_size = usz;
	return v;
}

static void
sim_get(sim_vnode_t *v)
{
	assert(v != NULL);
	v->iocount++;
}

static void
sim_put(sim_vnode_t *v)
{
	assert(v != NULL && v->iocount > 0);
	v->iocount--;
}

static void
sim_assert_zero_leaks(const sim_env_t *e, const char *ctx)
{
	for (size_t i = 0; i < e->nvnodes; i++) {
		if (e->vnodes[i].iocount != 0) {
			fprintf(stderr, "LEAK [%s]: %s iocount=%d\n", ctx, e->vnodes[i].path, e->vnodes[i].iocount);
			exit(1);
		}
	}
}

static int
sim_vnode_lookup(sim_env_t *e, const char *path, sim_vnode_t **out)
{
	*out = NULL;
	if (strcmp(path, "/private/preboot/Cryptexes") == 0 && e->fail_lookup_preboot) return ENOENT;
	if (strcmp(path, "/private/preboot/Cryptexes/OS/System") == 0 && e->fail_lookup_cryptex_sys) return ENOENT;
	if (strcmp(path, "/private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld") == 0 && e->fail_lookup_os_scdir) return ENOENT;
	if (strcmp(path, "/private/preboot/Cryptexes/OS/System/DriverKit/System/Library/dyld") == 0 && e->fail_lookup_dk_scdir) return ENOENT;
	for (size_t i = 0; i < e->nvnodes; i++) {
		if (strcmp(e->vnodes[i].path, path) == 0) {
			sim_get(&e->vnodes[i]);
			*out = &e->vnodes[i];
			return 0;
		}
	}
	return ENOENT;
}

/* Exact mirror of kernel violin_cryptex_sr_bindfs_trusted() */
static bool
sim_check_cryptex_bindfs_sr(sim_env_t *e, sim_vnode_t *rdir_vp, sim_vnode_t *vp)
{
	sim_vnode_t *preboot_vp = NULL;
	sim_vnode_t *cryptex_sys_vp = NULL;
	sim_vnode_t *scdir_os_vp = NULL;
	sim_vnode_t *scdir_dk_vp = NULL;
	bool trusted = false;

	if (e->disabled || rdir_vp != e->rootvnode || vp == NULL ||
	    vp->vtype != SIM_VREG || vp->vtag != SIM_VT_BINDFS || vp->mp == NULL) {
		return false;
	}

	(void)sim_vnode_lookup(e, "/private/preboot/Cryptexes", &preboot_vp);
	(void)sim_vnode_lookup(e, "/private/preboot/Cryptexes/OS/System", &cryptex_sys_vp);
	(void)sim_vnode_lookup(e, "/private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld", &scdir_os_vp);
	(void)sim_vnode_lookup(e, "/private/preboot/Cryptexes/OS/System/DriverKit/System/Library/dyld", &scdir_dk_vp);

	bool parent_ok = false;
	if (cryptex_sys_vp != NULL && vp->parent != NULL) {
		if (scdir_os_vp != NULL && scdir_os_vp->vtype == SIM_VDIR &&
		    scdir_os_vp->mp == cryptex_sys_vp->mp && vp->parent == scdir_os_vp) {
			parent_ok = true;
		} else if (scdir_dk_vp != NULL && scdir_dk_vp->vtype == SIM_VDIR &&
		    scdir_dk_vp->mp == cryptex_sys_vp->mp && vp->parent == scdir_dk_vp) {
			parent_ok = true;
		}
	}

	sim_mount_t *mp = vp->mp;
	sim_mount_t *cs_mp = (cryptex_sys_vp != NULL) ? cryptex_sys_vp->mp : NULL;
	sim_vnode_t *cs_cov = (cs_mp != NULL) ? cs_mp->covered : NULL;

	violin_cryptex_sr_check_t chk = {
		.disabled = e->disabled,
		.rdir_is_rootvnode = (rdir_vp == e->rootvnode),
		.vp_is_vreg = (vp->vtype == SIM_VREG),
		.vp_is_bindfs_tag = (vp->vtag == SIM_VT_BINDFS),
		.mp_valid = (mp != NULL),
		.mp_rdonly = (mp != NULL) && ((mp->flags & SIM_MNT_RDONLY) != 0),
		.mp_local = (mp != NULL) && ((mp->flags & SIM_MNT_LOCAL) != 0),
		.mp_is_union = (mp != NULL) && ((mp->flags & SIM_MNT_UNION) != 0),
		.mp_fstypename = (mp != NULL) ? mp->fstype : NULL,
		.preboot_valid = (preboot_vp != NULL && preboot_vp->mp != NULL),
		.preboot_rdonly = (preboot_vp != NULL && preboot_vp->mp != NULL && (preboot_vp->mp->flags & SIM_MNT_RDONLY) != 0),
		.cryptex_sys_valid = (cryptex_sys_vp != NULL && cs_mp != NULL),
		.cryptex_sys_is_dir = (cryptex_sys_vp != NULL && cryptex_sys_vp->vtype == SIM_VDIR),
		.cryptex_sys_is_vroot = (cryptex_sys_vp != NULL && (cryptex_sys_vp->vflag & SIM_VROOT) != 0),
		.vp_mount_eq_cryptex_sys = (cs_mp != NULL && mp == cs_mp),
		.cryptex_sys_covered_on_preboot = (preboot_vp != NULL && cs_cov != NULL && cs_cov->mp == preboot_vp->mp),
		.parent_matches_trusted_scdir = parent_ok,
	};

	trusted = violin_cryptex_sr_is_trusted_bindfs(&chk);
	if (trusted) {
		e->allowed_count++;
		if (violin_cryptex_sr_needs_ubc_size_sync(true, vp->file_size, vp->ubc_size)) {
			vp->ubc_size = vp->file_size;
		}
	}

	if (scdir_dk_vp != NULL) sim_put(scdir_dk_vp);
	if (scdir_os_vp != NULL) sim_put(scdir_os_vp);
	if (cryptex_sys_vp != NULL) sim_put(cryptex_sys_vp);
	if (preboot_vp != NULL) sim_put(preboot_vp);
	return trusted;
}

static void
test_unit_predicates(void)
{
	violin_cryptex_sr_check_t good = {
		.disabled = false,
		.rdir_is_rootvnode = true,
		.vp_is_vreg = true,
		.vp_is_bindfs_tag = true,
		.mp_valid = true,
		.mp_rdonly = true,
		.mp_local = true,
		.mp_is_union = false,
		.mp_fstypename = "bindfs",
		.preboot_valid = true,
		.preboot_rdonly = true,
		.cryptex_sys_valid = true,
		.cryptex_sys_is_dir = true,
		.cryptex_sys_is_vroot = true,
		.vp_mount_eq_cryptex_sys = true,
		.cryptex_sys_covered_on_preboot = true,
		.parent_matches_trusted_scdir = true,
	};
	assert(violin_cryptex_sr_is_trusted_bindfs(&good) == true);
	assert(violin_cryptex_sr_is_trusted_bindfs(NULL) == false);

	/* Flip EVERY single boolean / security gate to prove fail-closed behavior! */
	violin_cryptex_sr_check_t bad;
	bad = good; bad.disabled = true; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.rdir_is_rootvnode = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.vp_is_vreg = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.vp_is_bindfs_tag = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.mp_valid = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.mp_rdonly = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.mp_local = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.mp_is_union = true; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.mp_fstypename = "apfs"; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.mp_fstypename = NULL; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.preboot_valid = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.preboot_rdonly = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.cryptex_sys_valid = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.cryptex_sys_is_dir = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.cryptex_sys_is_vroot = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.vp_mount_eq_cryptex_sys = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.cryptex_sys_covered_on_preboot = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));
	bad = good; bad.parent_matches_trusted_scdir = false; assert(!violin_cryptex_sr_is_trusted_bindfs(&bad));

	/* UBC size sync predicate */
	assert(violin_cryptex_sr_needs_ubc_size_sync(true, 160000000, 0) == true);
	assert(violin_cryptex_sr_needs_ubc_size_sync(true, 160000000, 160000000) == false);
	assert(violin_cryptex_sr_needs_ubc_size_sync(true, 0, 0) == false);
	assert(violin_cryptex_sr_needs_ubc_size_sync(true, -1, 0) == false);
	assert(violin_cryptex_sr_needs_ubc_size_sync(false, 160000000, 0) == false);
}

static void
test_simulated_violin_shared_region(void)
{
	sim_env_t e;
	memset(&e, 0, sizeof(e));

	e.mp_root = (sim_mount_t){ .fstype = "apfs", .flags = SIM_MNT_RDONLY | SIM_MNT_LOCAL | SIM_MNT_ROOTFS };
	e.mp_preboot = (sim_mount_t){ .fstype = "bindfs", .flags = SIM_MNT_RDONLY | SIM_MNT_LOCAL | SIM_MNT_UNION };
	e.mp_evil_rw = (sim_mount_t){ .fstype = "bindfs", .flags = SIM_MNT_LOCAL }; /* writable! */
	e.mp_evil_union = (sim_mount_t){ .fstype = "bindfs", .flags = SIM_MNT_RDONLY | SIM_MNT_LOCAL | SIM_MNT_UNION };
	e.mp_evil_other = (sim_mount_t){ .fstype = "bindfs", .flags = SIM_MNT_RDONLY | SIM_MNT_LOCAL };

	sim_vnode_t *v_root = sim_add(&e, "/", SIM_VDIR, SIM_VT_APFS, SIM_VROOT, &e.mp_root, NULL, 0, 0);
	sim_vnode_t *v_chroot = sim_add(&e, "/chroot", SIM_VDIR, SIM_VT_APFS, 0, &e.mp_root, v_root, 0, 0);
	e.rootvnode = v_root;

	sim_vnode_t *v_preboot_cryptex = sim_add(&e, "/private/preboot/Cryptexes", SIM_VDIR, SIM_VT_BINDFS, 0, &e.mp_preboot, v_root, 0, 0);
	sim_vnode_t *v_cov_sys = sim_add(&e, "/private/preboot/Cryptexes/OS/System_covered", SIM_VDIR, SIM_VT_BINDFS, 0, &e.mp_preboot, v_preboot_cryptex, 0, 0);

	e.mp_cryptex_sys = (sim_mount_t){ .fstype = "bindfs", .flags = SIM_MNT_RDONLY | SIM_MNT_LOCAL, .covered = v_cov_sys };
	sim_vnode_t *v_cs_root = sim_add(&e, "/private/preboot/Cryptexes/OS/System", SIM_VDIR, SIM_VT_BINDFS, SIM_VROOT, &e.mp_cryptex_sys, v_cov_sys, 0, 0);

	sim_vnode_t *v_os_scdir = sim_add(&e, "/private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld", SIM_VDIR, SIM_VT_BINDFS, 0, &e.mp_cryptex_sys, v_cs_root, 0, 0);
	sim_vnode_t *v_dk_scdir = sim_add(&e, "/private/preboot/Cryptexes/OS/System/DriverKit/System/Library/dyld", SIM_VDIR, SIM_VT_BINDFS, 0, &e.mp_cryptex_sys, v_cs_root, 0, 0);
	sim_vnode_t *v_other_dir = sim_add(&e, "/private/preboot/Cryptexes/OS/System/Library/Frameworks", SIM_VDIR, SIM_VT_BINDFS, 0, &e.mp_cryptex_sys, v_cs_root, 0, 0);

	sim_vnode_t *v_os_dsc = sim_add(&e, "/private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e",
	    SIM_VREG, SIM_VT_BINDFS, 0, &e.mp_cryptex_sys, v_os_scdir, 167772160, 0);
	sim_vnode_t *v_dk_dsc = sim_add(&e, "/private/preboot/Cryptexes/OS/System/DriverKit/System/Library/dyld/dyld_shared_cache_arm64e",
	    SIM_VREG, SIM_VT_BINDFS, 0, &e.mp_cryptex_sys, v_dk_scdir, 33554432, 0);
	sim_vnode_t *v_random_sys_file = sim_add(&e, "/private/preboot/Cryptexes/OS/System/Library/Frameworks/foo",
	    SIM_VREG, SIM_VT_BINDFS, 0, &e.mp_cryptex_sys, v_other_dir, 4096, 0);
	sim_vnode_t *v_evil_rw_file = sim_add(&e, "/tmp/fake_dsc",
	    SIM_VREG, SIM_VT_BINDFS, 0, &e.mp_evil_rw, v_os_scdir, 4096, 0);
	sim_vnode_t *v_evil_union_file = sim_add(&e, "/tmp/union_dsc",
	    SIM_VREG, SIM_VT_BINDFS, 0, &e.mp_evil_union, v_os_scdir, 4096, 0);
	sim_vnode_t *v_evil_other_file = sim_add(&e, "/tmp/other_bindfs_dsc",
	    SIM_VREG, SIM_VT_BINDFS, 0, &e.mp_evil_other, v_os_scdir, 4096, 0);

	/* 1. MessagesBlastDoorService OS DSC via Cryptex bindfs -> ALLOWED + ui_size synced! */
	assert(v_os_dsc->ubc_size == 0);
	assert(sim_check_cryptex_bindfs_sr(&e, v_root, v_os_dsc) == true);
	assert(v_os_dsc->ubc_size == 167772160);
	assert(e.allowed_count == 1);
	sim_assert_zero_leaks(&e, "OS DSC allowed");

	/* 2. com.apple.AppleUserHIDDrivers DriverKit DSC via Cryptex bindfs -> ALLOWED + ui_size synced! */
	assert(v_dk_dsc->ubc_size == 0);
	assert(sim_check_cryptex_bindfs_sr(&e, v_root, v_dk_dsc) == true);
	assert(v_dk_dsc->ubc_size == 33554432);
	assert(e.allowed_count == 2);
	sim_assert_zero_leaks(&e, "DriverKit DSC allowed");

	/* 3. Negative security tests: arbitrary file, writable mount, union mount, other bindfs mount, chroot */
	assert(sim_check_cryptex_bindfs_sr(&e, v_root, v_random_sys_file) == false);
	assert(sim_check_cryptex_bindfs_sr(&e, v_root, v_evil_rw_file) == false);
	assert(sim_check_cryptex_bindfs_sr(&e, v_root, v_evil_union_file) == false);
	assert(sim_check_cryptex_bindfs_sr(&e, v_root, v_evil_other_file) == false);
	assert(sim_check_cryptex_bindfs_sr(&e, v_chroot, v_os_dsc) == false);
	sim_assert_zero_leaks(&e, "security rejections");

	/* 4. Lookup failure injection -> fail-closed + 0 leaks */
	e.fail_lookup_preboot = true;
	assert(sim_check_cryptex_bindfs_sr(&e, v_root, v_os_dsc) == false);
	e.fail_lookup_preboot = false;
	e.fail_lookup_cryptex_sys = true;
	assert(sim_check_cryptex_bindfs_sr(&e, v_root, v_os_dsc) == false);
	e.fail_lookup_cryptex_sys = false;
	/* Partial dir lookup failure: if DK dir missing, OS DSC still works & DK fails closed! */
	e.fail_lookup_dk_scdir = true;
	assert(sim_check_cryptex_bindfs_sr(&e, v_root, v_os_dsc) == true);
	assert(sim_check_cryptex_bindfs_sr(&e, v_root, v_dk_dsc) == false);
	e.fail_lookup_dk_scdir = false;
	sim_assert_zero_leaks(&e, "lookup failure injection");

	/* 5. Escape hatch cryptex-vfs-disable=1 -> fail-closed + 0 leaks */
	e.disabled = true;
	assert(sim_check_cryptex_bindfs_sr(&e, v_root, v_os_dsc) == false);
	assert(sim_check_cryptex_bindfs_sr(&e, v_root, v_dk_dsc) == false);
	sim_assert_zero_leaks(&e, "escape hatch");
}

int
main(void)
{
	test_unit_predicates();
	test_simulated_violin_shared_region();
	printf("PASS: wave30c-cryptex-shared-region host TDD (all security/UBC/refcount assertions + 0 leaks)\n");
	return 0;
}
