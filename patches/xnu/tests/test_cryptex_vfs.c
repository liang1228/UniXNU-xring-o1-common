/*
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Host TDD test suite for Wave3.0b Track 3: Kernel VFS/Overlay Cryptex Path
 * Alignment (`ViolinCryptexVfsLogic.h` + simulated XNU mount/namecache/vnode
 * iocount model covering all 25 SystemOS /usr/lib* entries, as_lib, OS, bindfs
 * Cryptex view, readdir/getattrlistbulk, VNOP_COMPOUND_OPEN, warm/cold cache,
 * and kern.dyld_flags PID 1 transition).
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ViolinCryptexVfsLogic.h"

/* -------------------------------------------------------------------------
 * Minimal XNU VFS/Mount/Namecache/Iocount Simulator (strict leak checking)
 * ------------------------------------------------------------------------- */

#define SIM_MNT_RDONLY  0x00000001U
#define SIM_MNT_ROOTFS  0x00004000U
#define SIM_MNT_UNION   0x00000020U

#define SIM_VROOT       0x000001U

#define SIM_VDIR        1
#define SIM_VREG        2
#define SIM_VLNK        3

#define SIM_NAMEI_NOUNION 0x0001U
#define SIM_ISDOTDOT      0x0002U

typedef struct sim_mount sim_mount_t;
typedef struct sim_vnode sim_vnode_t;

struct sim_mount {
	const char *label;
	uint32_t mnt_flag;
	sim_vnode_t *mnt_vnodecovered;
	sim_vnode_t *mnt_rootvp;
};

struct sim_vnode {
	const char *name;
	int v_type;
	uint32_t v_flag;
	sim_mount_t *v_mount;
	sim_mount_t *v_mountedhere;
	sim_vnode_t *v_parent;
	sim_vnode_t *children[48];
	size_t nchildren;
	/* For bindfs vnodes, lower_vp points to underlying target vnode. */
	sim_vnode_t *bind_lower;
	int iocount;
	int max_iocount;
};

typedef struct sim_nc_entry {
	sim_vnode_t *dvp;
	const char *name;
	sim_vnode_t *vp;
} sim_nc_entry_t;

#define MAX_VNODES 160
#define MAX_NC 128

typedef struct sim_vfs {
	sim_mount_t mnt_os;
	sim_mount_t mnt_sys;
	sim_mount_t mnt_as_lib;
	sim_mount_t mnt_preboot;
	sim_mount_t mnt_cryptex_usr;
	sim_mount_t mnt_cryptex_sys;

	sim_vnode_t vnodes[MAX_VNODES];
	size_t nvnodes;

	sim_nc_entry_t nc[MAX_NC];
	size_t nnc;

	sim_vnode_t *rootvnode;
	bool cryptex_vfs_disabled;
	bool inject_union_traverse_enoent;

	uint64_t stat_union_skips;
	uint64_t stat_lookup_skips;
	uint64_t stat_cache_skips;
	uint64_t stat_compound_open_dirs_hit;
} sim_vfs_t;

static sim_vnode_t *
sim_alloc_vnode(sim_vfs_t *vfs, sim_mount_t *mp, sim_vnode_t *parent,
    const char *name, int vtype, uint32_t vflag)
{
	assert(vfs->nvnodes < MAX_VNODES);
	sim_vnode_t *vp = &vfs->vnodes[vfs->nvnodes++];
	memset(vp, 0, sizeof(*vp));
	vp->name = name;
	vp->v_type = vtype;
	vp->v_flag = vflag;
	vp->v_mount = mp;
	vp->v_parent = parent;
	if (parent != NULL) {
		assert(parent->nchildren < 48);
		parent->children[parent->nchildren++] = vp;
	}
	return vp;
}

static void
sim_vnode_get(sim_vnode_t *vp)
{
	assert(vp != NULL);
	vp->iocount++;
	if (vp->iocount > vp->max_iocount) {
		vp->max_iocount = vp->iocount;
	}
}

static void
sim_vnode_put(sim_vnode_t *vp)
{
	assert(vp != NULL);
	assert(vp->iocount > 0);
	vp->iocount--;
}

static void
sim_assert_zero_iocounts(const sim_vfs_t *vfs, const char *ctx)
{
	for (size_t i = 0; i < vfs->nvnodes; i++) {
		if (vfs->vnodes[i].iocount != 0) {
			fprintf(stderr, "IOCOUNT LEAK [%s]: vnode '%s' on '%s' has iocount=%d\n",
			    ctx,
			    vfs->vnodes[i].name ? vfs->vnodes[i].name : "<null>",
			    vfs->vnodes[i].v_mount ? vfs->vnodes[i].v_mount->label : "<null>",
			    vfs->vnodes[i].iocount);
			exit(1);
		}
	}
}

static void
sim_nc_insert(sim_vfs_t *vfs, sim_vnode_t *dvp, const char *name, sim_vnode_t *vp)
{
	for (size_t i = 0; i < vfs->nnc; i++) {
		if (vfs->nc[i].dvp == dvp && strcmp(vfs->nc[i].name, name) == 0) {
			vfs->nc[i].vp = vp;
			return;
		}
	}
	assert(vfs->nnc < MAX_NC);
	vfs->nc[vfs->nnc].dvp = dvp;
	vfs->nc[vfs->nnc].name = name;
	vfs->nc[vfs->nnc].vp = vp;
	vfs->nnc++;
}

static sim_vnode_t *
sim_nc_lookup(const sim_vfs_t *vfs, sim_vnode_t *dvp, const char *name, size_t len)
{
	for (size_t i = 0; i < vfs->nnc; i++) {
		if (vfs->nc[i].dvp == dvp &&
		    strlen(vfs->nc[i].name) == len &&
		    memcmp(vfs->nc[i].name, name, len) == 0) {
			return vfs->nc[i].vp;
		}
	}
	return NULL;
}

static bool
sim_is_root_systemos_mount(const sim_mount_t *mp)
{
	const sim_vnode_t *cov = (mp != NULL) ? mp->mnt_vnodecovered : NULL;
	const sim_mount_t *low = (cov != NULL) ? cov->v_mount : NULL;
	return violin_cryptex_is_root_systemos_mount_flags(
	    mp != NULL,
	    mp != NULL && (mp->mnt_flag & SIM_MNT_UNION) != 0,
	    cov != NULL,
	    cov != NULL && (cov->v_flag & SIM_VROOT) != 0,
	    low != NULL,
	    low != NULL && (low->mnt_flag & SIM_MNT_ROOTFS) != 0);
}

static bool
sim_is_systemos_hidden_dir(sim_vnode_t *vp)
{
	if (vp == NULL || vp->v_type != SIM_VDIR || (vp->v_flag & SIM_VROOT) != 0) {
		return false;
	}
	if (!sim_is_root_systemos_mount(vp->v_mount)) {
		return false;
	}
	if (!violin_cryptex_is_candidate_hidden_leaf(vp->name)) {
		return false;
	}
	/* Mirror kernel vnode_getparent_and_name iocount discipline strictly! */
	sim_vnode_t *p1 = vp->v_parent;
	sim_vnode_t *p2 = NULL;
	sim_vnode_t *p3 = NULL;
	if (p1 != NULL) {
		sim_vnode_get(p1);
		p2 = p1->v_parent;
		if (p2 != NULL) {
			sim_vnode_get(p2);
			p3 = p2->v_parent;
			if (p3 != NULL) {
				sim_vnode_get(p3);
			}
		}
	}
	violin_cryptex_dir_chain_t chain;
	memset(&chain, 0, sizeof(chain));
	chain.is_dir = (vp->v_type == SIM_VDIR);
	chain.is_vroot = (vp->v_flag & SIM_VROOT) != 0;
	chain.is_root_systemos_mount = true;
	chain.n0 = vp->name;
	if (p1 != NULL) {
		chain.n1 = p1->name;
		chain.p1_is_vroot = (p1->v_flag & SIM_VROOT) != 0;
		chain.p1_same_mount = (p1->v_mount == vp->v_mount);
	}
	if (p2 != NULL) {
		chain.n2 = p2->name;
		chain.p2_is_vroot = (p2->v_flag & SIM_VROOT) != 0;
		chain.p2_same_mount = (p2->v_mount == vp->v_mount);
	}
	if (p3 != NULL) {
		chain.p3_is_vroot = (p3->v_flag & SIM_VROOT) != 0;
		chain.p3_same_mount = (p3->v_mount == vp->v_mount);
	}
	bool res = violin_cryptex_is_hidden_systemos_dir(&chain);
	if (p3 != NULL) sim_vnode_put(p3);
	if (p2 != NULL) sim_vnode_put(p2);
	if (p1 != NULL) sim_vnode_put(p1);
	return res;
}

static sim_vnode_t *
sim_vnop_lookup_direct(sim_vfs_t *vfs, sim_vnode_t *dp, const char *name, size_t len, bool populate_nc)
{
	/* Mirror bindfs: bind_lookup resolves on lower_vp and caches underlying APFS vnode too! */
	if (dp->bind_lower != NULL) {
		sim_vnode_t *low_child = sim_vnop_lookup_direct(vfs, dp->bind_lower, name, len, true);
		if (low_child == NULL) {
			return NULL;
		}
		/* Find or synthesize matching bindfs wrapper child on dp */
		for (size_t i = 0; i < dp->nchildren; i++) {
			if (dp->children[i]->bind_lower == low_child) {
				sim_vnode_put(low_child);
				sim_vnode_get(dp->children[i]);
				return dp->children[i];
			}
		}
		sim_vnode_t *wrap = sim_alloc_vnode(vfs, dp->v_mount, dp, low_child->name, low_child->v_type, 0);
		wrap->bind_lower = low_child;
		sim_vnode_put(low_child);
		sim_vnode_get(wrap);
		return wrap;
	}
	for (size_t i = 0; i < dp->nchildren; i++) {
		if (strlen(dp->children[i]->name) == len &&
		    memcmp(dp->children[i]->name, name, len) == 0) {
			if (populate_nc) {
				sim_nc_insert(vfs, dp, dp->children[i]->name, dp->children[i]);
			}
			sim_vnode_get(dp->children[i]);
			return dp->children[i];
		}
	}
	return NULL;
}

static int sim_lookup_path(sim_vfs_t *vfs, sim_vnode_t *start_dp, const char *path,
    uint32_t ni_flag, bool wantparent, bool use_compound, sim_vnode_t **out_vp);

static int
sim_lookup_traverse_union(sim_vfs_t *vfs, sim_vnode_t *dvp, sim_vnode_t **new_dvp)
{
	*new_dvp = NULL;
	if (vfs->inject_union_traverse_enoent) {
		return ENOENT;
	}
	int error = 0;
	if (dvp != NULL && (dvp->v_flag & SIM_VROOT) != 0) {
		*new_dvp = dvp->v_mount->mnt_vnodecovered;
		if (*new_dvp == NULL) {
			return ENOENT;
		}
		sim_vnode_get(*new_dvp);
	} else {
		/* Walk parent chain up to VROOT and resolve relative path under mnt_vnodecovered */
		const char *parts[16];
		size_t nparts = 0;
		sim_vnode_t *vp = dvp;
		while (vp != NULL && (vp->v_flag & SIM_VROOT) == 0) {
			assert(nparts < 16);
			parts[nparts++] = vp->name;
			vp = vp->v_parent;
		}
		char rel[256];
		size_t pos = 0;
		for (size_t i = nparts; i > 0; i--) {
			if (pos > 0) rel[pos++] = '/';
			size_t l = strlen(parts[i - 1]);
			memcpy(rel + pos, parts[i - 1], l);
			pos += l;
		}
		rel[pos] = '\0';
		sim_vnode_t *cov = dvp->v_mount->mnt_vnodecovered;
		sim_vnode_get(cov);
		error = sim_lookup_path(vfs, cov, rel, 0, false, false, new_dvp);
		sim_vnode_put(cov);
		if (error == 0 && (*new_dvp)->v_type != SIM_VDIR) {
			sim_vnode_put(*new_dvp);
			*new_dvp = NULL;
			error = ENOENT;
		}
	}

	/* Site 1: lookup_traverse_union hidden-dir skip */
	if (error == 0 && *new_dvp != NULL &&
	    violin_cryptex_should_skip_union_target(vfs->cryptex_vfs_disabled,
	        sim_is_systemos_hidden_dir(*new_dvp))) {
		sim_vnode_t *hidden_mid = *new_dvp;
		sim_vnode_t *lower_dvp = NULL;
		error = sim_lookup_traverse_union(vfs, hidden_mid, &lower_dvp);
		sim_vnode_put(hidden_mid);
		*new_dvp = (error == 0) ? lower_dvp : NULL;
		if (error == 0) {
			vfs->stat_union_skips++;
		}
	}
	return error;
}

static sim_vnode_t *
sim_traverse_mountpoints(sim_vnode_t *vp)
{
	while (vp->v_type == SIM_VDIR && vp->v_mountedhere != NULL) {
		sim_vnode_t *next = vp->v_mountedhere->mnt_rootvp;
		sim_vnode_get(next);
		sim_vnode_put(vp);
		vp = next;
	}
	return vp;
}

/*
 * Faithfully models XNU lookup() dirloop, cache_lookup_path (including fast-path
 * elision where ni_dvp == NULL on last-component cache hits!), unionlookup,
 * namei_compound_available, lookup_error union fallback, and Site 1/2/3 hooks.
 */
static int
sim_lookup_path(sim_vfs_t *vfs, sim_vnode_t *start_dp, const char *path,
    uint32_t ni_flag, bool wantparent, bool use_compound, sim_vnode_t **out_vp)
{
	*out_vp = NULL;
	const char *p = path;
	while (*p == '/') p++;

	sim_vnode_t *dp = start_dp;
	sim_vnode_get(dp);

	if (*p == '\0') {
		*out_vp = dp;
		return 0;
	}

	for (;;) {
		const char *seg = p;
		while (*p != '\0' && *p != '/') p++;
		size_t seglen = (size_t)(p - seg);
		while (*p == '/') p++;
		bool islast = (*p == '\0');
		uint32_t cflags = 0;
		if (seglen == 2 && seg[0] == '.' && seg[1] == '.') {
			cflags |= SIM_ISDOTDOT;
		}

		/* Handle "." and ".." */
		if (cflags & SIM_ISDOTDOT) {
			while ((dp->v_flag & SIM_VROOT) != 0 && dp->v_mount->mnt_vnodecovered != NULL) {
				sim_vnode_t *cov = dp->v_mount->mnt_vnodecovered;
				sim_vnode_get(cov);
				sim_vnode_put(dp);
				dp = cov;
			}
			sim_vnode_t *par = dp->v_parent ? dp->v_parent : dp;
			sim_vnode_get(par);
			sim_vnode_put(dp);
			dp = par;
			if (islast) {
				*out_vp = dp;
				return 0;
			}
			continue;
		}
		if (seglen == 1 && seg[0] == '.') {
			if (islast) {
				*out_vp = dp;
				return 0;
			}
			continue;
		}

		/* Simulate cache_lookup_path hit on current component */
		sim_vnode_t *ni_vp = sim_nc_lookup(vfs, dp, seg, seglen);
		sim_vnode_t *ni_dvp = dp;
		if (ni_vp != NULL) {
			sim_vnode_get(ni_vp);
			/* Model vfs_cache.c:2275 eliding ni_dvp on ISLASTCN non-VLNK when !wantparent */
			if (islast && !wantparent && ni_vp->v_type != SIM_VLNK) {
				sim_vnode_put(ni_dvp);
				ni_dvp = NULL;
				dp = NULL;
			}

			/* Site 3: warm cache hit post-check */
			if (!(ni_flag & SIM_NAMEI_NOUNION) &&
			    !(cflags & SIM_ISDOTDOT) &&
			    !violin_cryptex_is_dot_component(seg, seglen) &&
			    sim_is_root_systemos_mount(ni_vp->v_mount) &&
			    !vfs->cryptex_vfs_disabled) {
				sim_vnode_t *hidden_parent = NULL;
				bool drop_hidden_parent = false;
				if (dp != NULL) {
					hidden_parent = dp;
				} else if (ni_vp->v_parent != NULL) {
					hidden_parent = ni_vp->v_parent;
					sim_vnode_get(hidden_parent);
					drop_hidden_parent = true;
				}
				if (hidden_parent != NULL && sim_is_systemos_hidden_dir(hidden_parent)) {
					sim_vnode_t *lower_dp = NULL;
					int uerr = sim_lookup_traverse_union(vfs, hidden_parent, &lower_dp);
					sim_vnode_put(ni_vp);
					ni_vp = NULL;
					if (drop_hidden_parent) {
						sim_vnode_put(hidden_parent);
					} else if (dp != NULL) {
						sim_vnode_put(dp);
					}
					dp = NULL;
					ni_dvp = NULL;
					if (uerr != 0) {
						return uerr;
					}
					vfs->stat_cache_skips++;
					dp = lower_dp;
					ni_dvp = lower_dp;
					goto unionlookup;
				}
				if (drop_hidden_parent) {
					sim_vnode_put(hidden_parent);
				}
			}

			/* Cache hit accepted! */
			if (ni_dvp != NULL) {
				sim_vnode_put(ni_dvp);
			}
			ni_vp = sim_traverse_mountpoints(ni_vp);
			dp = ni_vp;
			if (islast) {
				*out_vp = dp;
				return 0;
			}
			continue;
		}

unionlookup:
		ni_vp = NULL;
		int error = 0;

		/* Site 2: unionlookup pre-check BEFORE namei_compound_available & VNOP_LOOKUP */
		if (violin_cryptex_should_skip_lookup(
		        vfs->cryptex_vfs_disabled,
		        (ni_flag & SIM_NAMEI_NOUNION) != 0,
		        (cflags & SIM_ISDOTDOT) != 0,
		        seg, seglen,
		        sim_is_systemos_hidden_dir(dp))) {
			vfs->stat_lookup_skips++;
			error = ENOENT;
			goto lookup_error;
		}

		/* Model APFS VNOP_COMPOUND_OPEN when use_compound && islast */
		if (islast && use_compound) {
			vfs->stat_compound_open_dirs_hit++;
		}

		ni_vp = sim_vnop_lookup_direct(vfs, dp, seg, seglen, true);
		if (ni_vp == NULL) {
			error = ENOENT;
		}

		if (error != 0) {
lookup_error:
			if (error == ENOENT &&
			    dp->v_mount != NULL &&
			    (dp->v_mount->mnt_flag & SIM_MNT_UNION) != 0 &&
			    !(ni_flag & SIM_NAMEI_NOUNION)) {
				sim_vnode_t *tdp = dp;
				error = sim_lookup_traverse_union(vfs, tdp, &dp);
				sim_vnode_put(tdp);
				if (error != 0) {
					return error;
				}
				goto unionlookup;
			}
			sim_vnode_put(dp);
			return error;
		}

		sim_vnode_put(dp);
		ni_vp = sim_traverse_mountpoints(ni_vp);
		dp = ni_vp;
		if (islast) {
			*out_vp = dp;
			return 0;
		}
	}
}

/* Simulate union readdir/getattrlistbulk starting at opened dir vp */
static size_t
sim_readdir_union(sim_vfs_t *vfs, sim_vnode_t *opened_dvp, const char **out_names, size_t max_names)
{
	size_t count = 0;
	sim_vnode_t *dvp = opened_dvp;
	sim_vnode_get(dvp);
	for (;;) {
		for (size_t i = 0; i < dvp->nchildren; i++) {
			const char *nm = dvp->children[i]->name;
			bool dup = false;
			for (size_t j = 0; j < count; j++) {
				if (strcmp(out_names[j], nm) == 0) {
					dup = true;
					break;
				}
			}
			if (!dup && count < max_names) {
				out_names[count++] = nm;
			}
		}
		if (dvp->v_mount != NULL && (dvp->v_mount->mnt_flag & SIM_MNT_UNION) != 0) {
			sim_vnode_t *uvp = NULL;
			int err = sim_lookup_traverse_union(vfs, dvp, &uvp);
			sim_vnode_put(dvp);
			if (err != 0) {
				break;
			}
			dvp = uvp;
			continue;
		}
		sim_vnode_put(dvp);
		break;
	}
	return count;
}

static const char *kSystemOsUsrLibFiles[10] = {
	"libobjc-trampolines.dylib",
	"libffi-trampolines.dylib",
	"libLogRedirect.dylib",
	"libMTLHud.dylib",
	"libMetalMetricsInterpose.dylib",
	"libglInterpose.dylib",
	"libramrod.dylib",
	"libstdc++.6.0.9.dylib",
	"libstdc++.6.dylib",
	"libstdc++.dylib",
};

static const char *kSystemOsUsrLibObjcFiles[15] = {
	"libobjcMsgSend34.dylib", "libobjcMsgSend35.dylib", "libobjcMsgSend36.dylib",
	"libobjcMsgSend37.dylib", "libobjcMsgSend38.dylib", "libobjcMsgSend39.dylib",
	"libobjcMsgSend40.dylib", "libobjcMsgSend41.dylib", "libobjcMsgSend42.dylib",
	"libobjcMsgSend43.dylib", "libobjcMsgSend44.dylib", "libobjcMsgSend45.dylib",
	"libobjcMsgSend46.dylib", "libobjcMsgSend47.dylib", "libobjcMsgSend48.dylib",
};

static void
sim_build_violin_topology(sim_vfs_t *vfs, bool mount_as_lib)
{
	memset(vfs, 0, sizeof(*vfs));

	/* 1. OS RootFS (MNT_ROOTFS | MNT_RDONLY) */
	vfs->mnt_os.label = "OS";
	vfs->mnt_os.mnt_flag = SIM_MNT_ROOTFS | SIM_MNT_RDONLY;
	sim_vnode_t *os_root = sim_alloc_vnode(vfs, &vfs->mnt_os, NULL, "/", SIM_VDIR, SIM_VROOT);
	vfs->mnt_os.mnt_rootvp = os_root;

	sim_vnode_t *os_usr = sim_alloc_vnode(vfs, &vfs->mnt_os, os_root, "usr", SIM_VDIR, 0);
	sim_vnode_t *os_usr_lib = sim_alloc_vnode(vfs, &vfs->mnt_os, os_usr, "lib", SIM_VDIR, 0);
	sim_alloc_vnode(vfs, &vfs->mnt_os, os_usr_lib, "dyld", SIM_VREG, 0);
	sim_alloc_vnode(vfs, &vfs->mnt_os, os_usr_lib, "libViolinSampleAddon.dylib", SIM_VREG, 0);
	sim_alloc_vnode(vfs, &vfs->mnt_os, os_usr_lib, "libSystem.B.dylib", SIM_VREG, 0);
	sim_alloc_vnode(vfs, &vfs->mnt_os, os_usr_lib, "objc", SIM_VDIR, 0); /* empty on OS */
	sim_vnode_t *os_swift = sim_alloc_vnode(vfs, &vfs->mnt_os, os_usr_lib, "swift", SIM_VDIR, 0);
	sim_alloc_vnode(vfs, &vfs->mnt_os, os_swift, "libswiftCore.dylib", SIM_VREG, 0);
	sim_vnode_t *os_priv = sim_alloc_vnode(vfs, &vfs->mnt_os, os_root, "private", SIM_VDIR, 0);
	sim_vnode_t *os_preboot = sim_alloc_vnode(vfs, &vfs->mnt_os, os_priv, "preboot", SIM_VDIR, 0);
	sim_vnode_t *os_sys = sim_alloc_vnode(vfs, &vfs->mnt_os, os_root, "System", SIM_VDIR, 0);
	sim_vnode_t *os_sys_lib = sim_alloc_vnode(vfs, &vfs->mnt_os, os_sys, "Library", SIM_VDIR, 0);
	sim_alloc_vnode(vfs, &vfs->mnt_os, os_sys_lib, "CoreServices", SIM_VDIR, 0);

	/* 2. Cryptex1,SystemOS (MNT_UNION | MNT_RDONLY covering OS:/) */
	vfs->mnt_sys.label = "SystemOS";
	vfs->mnt_sys.mnt_flag = SIM_MNT_UNION | SIM_MNT_RDONLY;
	vfs->mnt_sys.mnt_vnodecovered = os_root;
	sim_vnode_t *sys_root = sim_alloc_vnode(vfs, &vfs->mnt_sys, NULL, "/", SIM_VDIR, SIM_VROOT);
	vfs->mnt_sys.mnt_rootvp = sys_root;
	os_root->v_mountedhere = &vfs->mnt_sys;

	sim_vnode_t *sys_usr = sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_root, "usr", SIM_VDIR, 0);
	sim_vnode_t *sys_usr_lib = sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_usr, "lib", SIM_VDIR, 0);
	for (size_t i = 0; i < 10; i++) {
		int vt = (i >= 8) ? SIM_VLNK : SIM_VREG;
		sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_usr_lib, kSystemOsUsrLibFiles[i], vt, 0);
	}
	sim_vnode_t *sys_usr_lib_objc = sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_usr_lib, "objc", SIM_VDIR, 0);
	for (size_t i = 0; i < 15; i++) {
		sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_usr_lib_objc, kSystemOsUsrLibObjcFiles[i], SIM_VREG, 0);
	}
	/* Empty swift dir on SystemOS (matches real 24A446 DMG) */
	sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_usr_lib, "swift", SIM_VDIR, 0);
	/* Non-hidden SystemOS dirs (must stay visible!) */
	sim_vnode_t *sys_libexec = sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_usr, "libexec", SIM_VDIR, 0);
	sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_libexec, "AppleLatticeSupport.framework", SIM_VDIR, 0);
	sim_vnode_t *sys_sys = sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_root, "System", SIM_VDIR, 0);
	sim_vnode_t *sys_sys_lib = sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_sys, "Library", SIM_VDIR, 0);
	sim_vnode_t *sys_caches = sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_sys_lib, "Caches", SIM_VDIR, 0);
	sim_vnode_t *sys_dyld = sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_caches, "com.apple.dyld", SIM_VDIR, 0);
	sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_dyld, "dyld_shared_cache_arm64e", SIM_VREG, 0);
	/* Decoy nested /System/usr/lib (MUST NOT be treated as hidden!) */
	sim_vnode_t *sys_decoy_usr = sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_sys, "usr", SIM_VDIR, 0);
	sim_vnode_t *sys_decoy_lib = sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_decoy_usr, "lib", SIM_VDIR, 0);
	sim_alloc_vnode(vfs, &vfs->mnt_sys, sys_decoy_lib, "decoy.dylib", SIM_VREG, 0);

	/* 3. Optional as_lib bindfs (MNT_UNION | MNT_RDONLY on SystemOS:/usr/lib) */
	if (mount_as_lib) {
		vfs->mnt_as_lib.label = "as_lib";
		vfs->mnt_as_lib.mnt_flag = SIM_MNT_UNION | SIM_MNT_RDONLY;
		vfs->mnt_as_lib.mnt_vnodecovered = sys_usr_lib;
		sim_vnode_t *as_root = sim_alloc_vnode(vfs, &vfs->mnt_as_lib, NULL, "/", SIM_VDIR, SIM_VROOT);
		vfs->mnt_as_lib.mnt_rootvp = as_root;
		sys_usr_lib->v_mountedhere = &vfs->mnt_as_lib;
		sim_alloc_vnode(vfs, &vfs->mnt_as_lib, as_root, "libcryptex_test.dylib", SIM_VREG, 0);
		sim_alloc_vnode(vfs, &vfs->mnt_as_lib, as_root, "libviolin27_vcodec.dylib", SIM_VREG, 0);
	}

	/* 4. /private/preboot bindfs (MNT_UNION) + Cryptexes/OS/{System,usr} non-union bindfs */
	vfs->mnt_preboot.label = "preboot_bindfs";
	vfs->mnt_preboot.mnt_flag = SIM_MNT_UNION | SIM_MNT_RDONLY;
	vfs->mnt_preboot.mnt_vnodecovered = os_preboot;
	sim_vnode_t *pb_root = sim_alloc_vnode(vfs, &vfs->mnt_preboot, NULL, "/", SIM_VDIR, SIM_VROOT);
	vfs->mnt_preboot.mnt_rootvp = pb_root;
	os_preboot->v_mountedhere = &vfs->mnt_preboot;

	sim_vnode_t *pb_cryptexes = sim_alloc_vnode(vfs, &vfs->mnt_preboot, pb_root, "Cryptexes", SIM_VDIR, 0);
	sim_vnode_t *pb_os = sim_alloc_vnode(vfs, &vfs->mnt_preboot, pb_cryptexes, "OS", SIM_VDIR, 0);
	sim_vnode_t *pb_os_usr = sim_alloc_vnode(vfs, &vfs->mnt_preboot, pb_os, "usr", SIM_VDIR, 0);
	sim_vnode_t *pb_os_sys = sim_alloc_vnode(vfs, &vfs->mnt_preboot, pb_os, "System", SIM_VDIR, 0);

	vfs->mnt_cryptex_usr.label = "cryptex_os_usr_bindfs";
	vfs->mnt_cryptex_usr.mnt_flag = SIM_MNT_RDONLY; /* NON-UNION! */
	vfs->mnt_cryptex_usr.mnt_vnodecovered = pb_os_usr;
	sim_vnode_t *cu_root = sim_alloc_vnode(vfs, &vfs->mnt_cryptex_usr, NULL, "/", SIM_VDIR, SIM_VROOT);
	cu_root->bind_lower = sys_usr;
	vfs->mnt_cryptex_usr.mnt_rootvp = cu_root;
	pb_os_usr->v_mountedhere = &vfs->mnt_cryptex_usr;

	vfs->mnt_cryptex_sys.label = "cryptex_os_sys_bindfs";
	vfs->mnt_cryptex_sys.mnt_flag = SIM_MNT_RDONLY; /* NON-UNION! */
	vfs->mnt_cryptex_sys.mnt_vnodecovered = pb_os_sys;
	sim_vnode_t *cs_root = sim_alloc_vnode(vfs, &vfs->mnt_cryptex_sys, NULL, "/", SIM_VDIR, SIM_VROOT);
	cs_root->bind_lower = sys_sys;
	vfs->mnt_cryptex_sys.mnt_rootvp = cs_root;
	pb_os_sys->v_mountedhere = &vfs->mnt_cryptex_sys;

	vfs->rootvnode = sys_root;
}

static void
test_dyld_flags_filter(void)
{
	bool cleared = false;

	/* PID 1 write from setupDyldCommPage (0x9 -> 0x1, bit 3 cleared, bit 0 preserved) */
	uint64_t r = violin_cryptex_filter_dyld_flags(1, true, 0x9ULL, false, &cleared);
	assert(r == 0x1ULL);
	assert(cleared == true);

	/* PID 1 write preserving high bits (e.g. bootVolumeMutable 0x800000000 | 0x8 | 0x1) */
	r = violin_cryptex_filter_dyld_flags(1, true, 0x800000009ULL, false, &cleared);
	assert(r == 0x800000001ULL);
	assert(cleared == true);

	/* PID 1 write when bit 3 already 0 -> unchanged, did_clear = false */
	r = violin_cryptex_filter_dyld_flags(1, true, 0x1ULL, false, &cleared);
	assert(r == 0x1ULL);
	assert(cleared == false);

	/* PID 1 READ (has_newptr = false) -> untouched */
	r = violin_cryptex_filter_dyld_flags(1, false, 0x8ULL, false, &cleared);
	assert(r == 0x8ULL);
	assert(cleared == false);

	/* Non-PID-1 -> untouched */
	r = violin_cryptex_filter_dyld_flags(42, true, 0x9ULL, false, &cleared);
	assert(r == 0x9ULL);
	assert(cleared == false);

	/* Boot-arg escape hatch cryptex-vfs-disable=1 -> untouched */
	r = violin_cryptex_filter_dyld_flags(1, true, 0x9ULL, true, &cleared);
	assert(r == 0x9ULL);
	assert(cleared == false);

	/* NULL did_clear_out safe */
	r = violin_cryptex_filter_dyld_flags(1, true, 0x8ULL, false, NULL);
	assert(r == 0x0ULL);
}

static void
test_mount_and_dir_predicates(void)
{
	/* Only root MNT_UNION over VROOT of MNT_ROOTFS matches */
	assert(violin_cryptex_is_root_systemos_mount_flags(true, true, true, true, true, true) == true);
	assert(violin_cryptex_is_root_systemos_mount_flags(false, true, true, true, true, true) == false);
	assert(violin_cryptex_is_root_systemos_mount_flags(true, false, true, true, true, true) == false);
	assert(violin_cryptex_is_root_systemos_mount_flags(true, true, false, true, true, true) == false);
	assert(violin_cryptex_is_root_systemos_mount_flags(true, true, true, false, true, true) == false);
	assert(violin_cryptex_is_root_systemos_mount_flags(true, true, true, true, false, true) == false);
	assert(violin_cryptex_is_root_systemos_mount_flags(true, true, true, true, true, false) == false);

	/* Candidate leaf filter */
	assert(violin_cryptex_is_candidate_hidden_leaf("lib") == true);
	assert(violin_cryptex_is_candidate_hidden_leaf("objc") == true);
	assert(violin_cryptex_is_candidate_hidden_leaf("swift") == false);
	assert(violin_cryptex_is_candidate_hidden_leaf("usr") == false);
	assert(violin_cryptex_is_candidate_hidden_leaf(NULL) == false);

	/* Dot component check */
	assert(violin_cryptex_is_dot_component(".", 1) == true);
	assert(violin_cryptex_is_dot_component("..", 2) == false);
	assert(violin_cryptex_is_dot_component(".hidden", 7) == false);
	assert(violin_cryptex_is_dot_component(NULL, 1) == false);
}

static void
test_full_topology_overlay_on_and_off(bool mount_as_lib)
{
	sim_vfs_t vfs;
	sim_build_violin_topology(&vfs, mount_as_lib);
	sim_vnode_t *vp = NULL;
	char path[256];

	/* 1. Warm the global namecache FIRST by accessing every hidden file via
	 * /private/preboot/Cryptexes/OS/usr/lib/... (bindfs caches SystemOS vnodes!). */
	for (size_t i = 0; i < 10; i++) {
		snprintf(path, sizeof(path), "/private/preboot/Cryptexes/OS/usr/lib/%s", kSystemOsUsrLibFiles[i]);
		int err = sim_lookup_path(&vfs, vfs.rootvnode, path, 0, false, false, &vp);
		assert(err == 0 && vp != NULL);
		assert(vp->v_mount == &vfs.mnt_cryptex_usr);
		sim_vnode_put(vp);
	}
	for (size_t i = 0; i < 15; i++) {
		snprintf(path, sizeof(path), "/private/preboot/Cryptexes/OS/usr/lib/objc/%s", kSystemOsUsrLibObjcFiles[i]);
		int err = sim_lookup_path(&vfs, vfs.rootvnode, path, 0, false, false, &vp);
		assert(err == 0 && vp != NULL);
		assert(vp->v_mount == &vfs.mnt_cryptex_usr);
		sim_vnode_put(vp);
	}
	sim_assert_zero_iocounts(&vfs, "after bindfs warmup");

	/* 2. ALL 10 /usr/lib/<SystemOS-only> files MUST return ENOENT even with warm cache,
	 *    both with wantparent=false (ni_dvp elided!), wantparent=true, and compound_open=true! */
	for (size_t i = 0; i < 10; i++) {
		snprintf(path, sizeof(path), "/usr/lib/%s", kSystemOsUsrLibFiles[i]);
		for (int mode = 0; mode < 3; mode++) {
			bool wp = (mode == 1);
			bool cmp = (mode == 2);
			int err = sim_lookup_path(&vfs, vfs.rootvnode, path, 0, wp, cmp, &vp);
			assert(err == ENOENT && vp == NULL);
		}
	}
	sim_assert_zero_iocounts(&vfs, "after 10 hidden /usr/lib files");

	/* 3. ALL 15 /usr/lib/objc/<SystemOS-only> files MUST return ENOENT! */
	for (size_t i = 0; i < 15; i++) {
		snprintf(path, sizeof(path), "/usr/lib/objc/%s", kSystemOsUsrLibObjcFiles[i]);
		int err = sim_lookup_path(&vfs, vfs.rootvnode, path, 0, false, true, &vp);
		assert(err == ENOENT && vp == NULL);
	}
	sim_assert_zero_iocounts(&vfs, "after 15 hidden /usr/lib/objc files");

	/* 4. /usr/lib anchor itself MUST succeed (as_lib:/ when mount_as_lib=1, SystemOS:/usr/lib when mount_as_lib=0) */
	assert(sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib", 0, false, false, &vp) == 0);
	assert(vp->v_mount == (mount_as_lib ? &vfs.mnt_as_lib : &vfs.mnt_sys));
	sim_vnode_put(vp);

	/* 5. /usr/lib/. and /usr/lib/.. MUST work cleanly */
	assert(sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib/.", 0, false, false, &vp) == 0);
	sim_vnode_put(vp);
	assert(sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib/..", 0, false, false, &vp) == 0);
	assert(strcmp(vp->name, "usr") == 0);
	sim_vnode_put(vp);

	/* 6. /usr/lib/objc directory itself resolves cleanly to OS:/usr/lib/objc (empty!) */
	assert(sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib/objc", 0, false, false, &vp) == 0);
	assert(vp->v_mount == &vfs.mnt_os);
	sim_vnode_put(vp);

	/* 7. OS:/usr/lib stock files MUST remain visible */
	assert(sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib/dyld", 0, false, true, &vp) == 0);
	assert(vp->v_mount == &vfs.mnt_os);
	sim_vnode_put(vp);
	assert(sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib/libViolinSampleAddon.dylib", 0, false, false, &vp) == 0);
	assert(vp->v_mount == &vfs.mnt_os);
	sim_vnode_put(vp);
	assert(sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib/swift/libswiftCore.dylib", 0, false, false, &vp) == 0);
	assert(vp->v_mount == &vfs.mnt_os);
	sim_vnode_put(vp);

	/* 8. as_lib injected dylibs MUST remain visible when mount_as_lib=1 */
	if (mount_as_lib) {
		assert(sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib/libcryptex_test.dylib", 0, false, false, &vp) == 0);
		assert(vp->v_mount == &vfs.mnt_as_lib);
		sim_vnode_put(vp);
		assert(sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib/libviolin27_vcodec.dylib", 0, false, false, &vp) == 0);
		assert(vp->v_mount == &vfs.mnt_as_lib);
		sim_vnode_put(vp);

		/* 9. readdir/getattrlistbulk on /usr/lib lists as_lib + OS entries and ZERO SystemOS entries! */
		assert(sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib", 0, false, false, &vp) == 0);
		const char *names[64];
		size_t n = sim_readdir_union(&vfs, vp, names, 64);
		sim_vnode_put(vp);
		bool saw_overlay_lib = false, saw_vcodec = false, saw_dyld = false, saw_tramp = false;
		for (size_t i = 0; i < n; i++) {
			if (strcmp(names[i], "libcryptex_test.dylib") == 0) saw_overlay_lib = true;
			if (strcmp(names[i], "libviolin27_vcodec.dylib") == 0) saw_vcodec = true;
			if (strcmp(names[i], "dyld") == 0) saw_dyld = true;
			if (strcmp(names[i], "libobjc-trampolines.dylib") == 0) saw_tramp = true;
		}
		assert(saw_overlay_lib && saw_vcodec && saw_dyld && !saw_tramp);
		assert(vfs.stat_union_skips > 0);
	} else {
		assert(vfs.stat_cache_skips > 0 || vfs.stat_lookup_skips > 0);
	}

	/* 10. Non-hidden SystemOS subtrees MUST stay visible (/System/Library/Caches/com.apple.dyld,
	 *     /usr/libexec/AppleLatticeSupport.framework, decoy /System/usr/lib/decoy.dylib) */
	assert(sim_lookup_path(&vfs, vfs.rootvnode,
	    "/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e", 0, false, false, &vp) == 0);
	assert(vp->v_mount == &vfs.mnt_sys);
	sim_vnode_put(vp);
	assert(sim_lookup_path(&vfs, vfs.rootvnode,
	    "/usr/libexec/AppleLatticeSupport.framework", 0, false, false, &vp) == 0);
	assert(vp->v_mount == &vfs.mnt_sys);
	sim_vnode_put(vp);
	assert(sim_lookup_path(&vfs, vfs.rootvnode,
	    "/System/usr/lib/decoy.dylib", 0, false, false, &vp) == 0);
	assert(vp->v_mount == &vfs.mnt_sys);
	sim_vnode_put(vp);

	/* 11. /private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld MUST work for post-initproc */
	assert(sim_lookup_path(&vfs, vfs.rootvnode,
	    "/private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e",
	    0, false, false, &vp) == 0);
	assert(vp->v_mount == &vfs.mnt_cryptex_sys);
	sim_vnode_put(vp);

	/* 12. Error-path iocount balance when lookup_traverse_union fails */
	vfs.inject_union_traverse_enoent = true;
	int uerr = sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib/libobjc-trampolines.dylib", 0, false, false, &vp);
	assert(uerr == ENOENT && vp == NULL);
	uerr = sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib/libobjc-trampolines.dylib", 0, true, false, &vp);
	assert(uerr == ENOENT && vp == NULL);
	vfs.inject_union_traverse_enoent = false;
	sim_assert_zero_iocounts(&vfs, "after union_traverse error injection");

	/* 13. NAMEI_NOUNION bypasses hiding cleanly when mount_as_lib=0 */
	if (!mount_as_lib) {
		assert(sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib/libobjc-trampolines.dylib",
		    SIM_NAMEI_NOUNION, false, false, &vp) == 0);
		assert(vp->v_mount == &vfs.mnt_sys);
		sim_vnode_put(vp);
	}

	/* 14. Escape hatch cryptex-vfs-disable=1 restores legacy wave3.0a exposure */
	vfs.cryptex_vfs_disabled = true;
	assert(sim_lookup_path(&vfs, vfs.rootvnode, "/usr/lib/libobjc-trampolines.dylib", 0, false, false, &vp) == 0);
	assert(vp->v_mount == &vfs.mnt_sys);
	sim_vnode_put(vp);
	sim_assert_zero_iocounts(&vfs, "after escape hatch");
}

static void
test_dyld_fallback_end_to_end(void)
{
	/* Simulate 24A446 dyld PathOverrides::forEachPathVariant + post-initproc:
	 * 1) PID 1 setupDyldCommPage writes dyld_flags=0x9 -> kernel clears bit 3 -> 0x1.
	 * 2) PID 2 sees bit 3 == 0 -> post-initproc opens /private/preboot/Cryptexes/OS
	 *    -> sets _cryptexRootPath = "/private/preboot/Cryptexes/OS".
	 * 3) libobjc.A.dylib calls dlopen("/usr/lib/libobjc-trampolines.dylib"):
	 *    - Variant 1: rawPathOnDisk("/usr/lib/libobjc-trampolines.dylib") -> ENOENT
	 *    - Variant 2: cryptexPrefix("/private/preboot/Cryptexes/OS/usr/lib/libobjc-trampolines.dylib") -> FOUND! */
	bool cleared = false;
	uint64_t commpage_flags = violin_cryptex_filter_dyld_flags(1, true, 0x9ULL, false, &cleared);
	assert(cleared == true && (commpage_flags & VIOLIN_DYLD_FLAGS_SKIP_IGNITION_BIT) == 0);

	const char *cryptex_root = ((commpage_flags & VIOLIN_DYLD_FLAGS_SKIP_IGNITION_BIT) == 0)
	    ? "/private/preboot/Cryptexes/OS" : NULL;
	assert(cryptex_root != NULL);

	sim_vfs_t vfs;
	sim_build_violin_topology(&vfs, true);
	sim_vnode_t *vp = NULL;

	const char *req = "/usr/lib/libobjc-trampolines.dylib";
	const char *loaded_path = NULL;
	char prefixed[256];
	if (sim_lookup_path(&vfs, vfs.rootvnode, req, 0, false, false, &vp) == 0) {
		loaded_path = req;
		sim_vnode_put(vp);
	} else if (cryptex_root != NULL) {
		snprintf(prefixed, sizeof(prefixed), "%s%s", cryptex_root, req);
		if (sim_lookup_path(&vfs, vfs.rootvnode, prefixed, 0, false, false, &vp) == 0) {
			loaded_path = prefixed;
			sim_vnode_put(vp);
		}
	}
	assert(loaded_path != NULL);
	assert(strcmp(loaded_path, "/private/preboot/Cryptexes/OS/usr/lib/libobjc-trampolines.dylib") == 0);
	sim_assert_zero_iocounts(&vfs, "after dyld end-to-end");
}

int
main(void)
{
	test_dyld_flags_filter();
	test_mount_and_dir_predicates();
	test_full_topology_overlay_on_and_off(true);
	test_full_topology_overlay_on_and_off(false);
	test_dyld_fallback_end_to_end();
	printf("PASS: wave30b-cryptex-vfs host TDD (all assertions + 0 vnode iocount leaks)\n");
	return 0;
}
