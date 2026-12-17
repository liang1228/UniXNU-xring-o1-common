// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * ViolinEdgeSched2ACore.h — Freestanding C11 policy core for XRING O1 (violin)
 * 3-cluster HAS_MCORE XNU Edge AMP scheduler (Path 2A: E=0..3 / M=4..7 / P=8..9)
 * with default-OFF same-binary A/B toggle (violin_sched_policy=0|1).
 *
 * Shared single-source-of-truth between:
 *   1. Host ASan+UBSan unit tests (test_violin_edge_sched_2a.c)
 *   2. XNU xnu-12377.121.6 osfmk/arm64/machine_routines.c & osfmk/kern/sched_clutch.c
 *
 * Verified live violin (O81A) hardware clusters (2026-12-04):
 *   - E (cpu0..3): 2x Cortex-A520 (1.80 GHz, cap=350) + 2x Cortex-A725L (1.89 GHz, cap=543)
 *   - M (cpu4..7): 4x Cortex-A725H (3.04 GHz, cap=874)
 *   - P (cpu8..9): 2x Cortex-X925  (3.40 GHz, cap=1024)
 */
#ifndef VIOLIN_EDGE_SCHED_2A_CORE_H
#define VIOLIN_EDGE_SCHED_2A_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Must match xnu-12377 osfmk/arm/machine_routines.h cluster_type_t */
#define VIOLIN_CLUSTER_TYPE_SMP    0u
#define VIOLIN_CLUSTER_TYPE_E      1u
#define VIOLIN_CLUSTER_TYPE_P      2u
#define VIOLIN_CLUSTER_TYPE_M      3u

/* Must match xnu-12377 osfmk/kern/processor.h pset_type_t */
#define VIOLIN_PSET_AMP_E          0u
#define VIOLIN_PSET_AMP_P          1u
#define VIOLIN_PSET_AMP_M          2u
#define VIOLIN_PSET_TYPE_MAX       3u

/* Must match xnu-12377 osfmk/kern/sched.h sched_bucket_t */
#define VIOLIN_BUCKET_FIXPRI       0u
#define VIOLIN_BUCKET_SHARE_FG     1u
#define VIOLIN_BUCKET_SHARE_IN     2u
#define VIOLIN_BUCKET_SHARE_DF     3u
#define VIOLIN_BUCKET_SHARE_UT     4u
#define VIOLIN_BUCKET_SHARE_BG     5u
#define VIOLIN_BUCKET_SCHED_MAX    6u

#define VIOLIN_PSET_ID_INVALID     0xFFu

/* Boot-arg violin_sched_policy values */
#define VIOLIN_SCHED_POLICY_A_DEFAULT  0u  /* Default OFF: uniform 10-core Edge, no QoS tiering */
#define VIOLIN_SCHED_POLICY_B_2A       1u  /* Path 2A: FIXPRI/FG->P, IN/DF->M, UT/BG->E + controlled spill */

typedef struct {
    uint32_t migration_weight;
    uint8_t  migration_allowed;
    uint8_t  steal_allowed;
} violin_edge_2a_spec_t;

/*
 * Map cluster_type_t to dense phys_cluster_id under !HAS_CLUSTER (XRING O1 MT=1
 * puts core index 0..9 in MPIDR Aff1, so HAS_CLUSTER cannot be enabled).
 * Returns: E/SMP -> 0, M -> 1, P -> 2 (all <= MAX_CPU_CLUSTER_PHY_ID = 2).
 */
static inline uint32_t __attribute__((unused)) violin_edge_2a_phys_cluster_id(uint32_t cluster_type)
{
    if (cluster_type == VIOLIN_CLUSTER_TYPE_M) {
        return 1u;
    }
    if (cluster_type == VIOLIN_CLUSTER_TYPE_P) {
        return 2u;
    }
    return 0u;
}

/*
 * Select initial preferred pset_id for a sched_clutch_bucket_group.
 * Safe for degraded topologies (1cpu / 2-cluster) when m_pset or p_pset is VIOLIN_PSET_ID_INVALID.
 */
static inline uint8_t __attribute__((unused)) violin_edge_2a_preferred_pset(
    uint32_t policy,
    uint32_t bucket,
    uint8_t boot_pset,
    uint8_t e_pset,
    uint8_t m_pset,
    uint8_t p_pset)
{
    if (policy == VIOLIN_SCHED_POLICY_A_DEFAULT) {
        return boot_pset;
    }

    if (bucket <= VIOLIN_BUCKET_SHARE_FG) {
        if (p_pset != VIOLIN_PSET_ID_INVALID) {
            return p_pset;
        }
        if (m_pset != VIOLIN_PSET_ID_INVALID) {
            return m_pset;
        }
        return boot_pset;
    }

    if (bucket <= VIOLIN_BUCKET_SHARE_DF) {
        if (m_pset != VIOLIN_PSET_ID_INVALID) {
            return m_pset;
        }
        if (p_pset != VIOLIN_PSET_ID_INVALID) {
            return p_pset;
        }
        return boot_pset;
    }

    /* TH_BUCKET_SHARE_UT / TH_BUCKET_SHARE_BG */
    if (e_pset != VIOLIN_PSET_ID_INVALID) {
        return e_pset;
    }
    return boot_pset;
}

/*
 * Compute pre-PERF_ISLANDS edge_config_defaults entry for (src_type -> dst_type).
 *
 * NOTE on XNU xnu-12377 sched_clutch.c:6436-6440 (#if HAS_MCORE && CONFIG_SCHED_PERF_ISLANDS):
 *   For src_type == PSET_AMP_P && dst_type == PSET_AMP_M, XNU asserts
 *   (edge_config.sce_migration_weight >= dst_pset->pset_id) and subtracts dst_pset->pset_id.
 *   Therefore:
 *     - Mode A (policy==0): P->M supplies weight = dst_pset_id so effective weight == 0.
 *     - Mode B (policy==1): P->M supplies weight = 64 (effective 64 - dst_pset_id = 63 < P->E 128).
 */
static inline bool __attribute__((unused)) violin_edge_2a_edge_entry(
    uint32_t policy,
    uint32_t src_type,
    uint32_t dst_type,
    uint32_t dst_pset_id,
    violin_edge_2a_spec_t *out)
{
    if (out == (violin_edge_2a_spec_t *)0 ||
        src_type >= VIOLIN_PSET_TYPE_MAX ||
        dst_type >= VIOLIN_PSET_TYPE_MAX) {
        return false;
    }

    if (src_type == dst_type) {
        out->migration_weight = 0u;
        out->migration_allowed = 1u;
        out->steal_allowed = 1u;
        return true;
    }

    if (policy == VIOLIN_SCHED_POLICY_A_DEFAULT) {
        out->migration_weight = (src_type == VIOLIN_PSET_AMP_P && dst_type == VIOLIN_PSET_AMP_M)
                                ? dst_pset_id
                                : 0u;
        out->migration_allowed = 1u;
        out->steal_allowed = 1u;
        return true;
    }

    /* Policy B (Path 2A):
     *   P -> M : weighted_spill (64 -> effective 63), never lock UI on X925
     *   M -> E : weighted_spill (64)
     *   P -> E : weighted_spill (128 > 63), satisfies transitivity and prefers M before E
     *   M -> P : no_spill (keep X925 cool & idle-ready for FIXPRI/FG)
     *   E -> M : steal_only (mig=0, steal=1: idle M helps drain E backlog without proactive wakeup)
     *   E -> P : no_spill (background never touches X925)
     */
    if (src_type == VIOLIN_PSET_AMP_P && dst_type == VIOLIN_PSET_AMP_M) {
        out->migration_weight = (dst_pset_id < 64u) ? 64u : (dst_pset_id + 1u);
        out->migration_allowed = 1u;
        out->steal_allowed = 1u;
        return true;
    }
    if (src_type == VIOLIN_PSET_AMP_M && dst_type == VIOLIN_PSET_AMP_E) {
        out->migration_weight = 64u;
        out->migration_allowed = 1u;
        out->steal_allowed = 1u;
        return true;
    }
    if (src_type == VIOLIN_PSET_AMP_P && dst_type == VIOLIN_PSET_AMP_E) {
        out->migration_weight = 128u;
        out->migration_allowed = 1u;
        out->steal_allowed = 1u;
        return true;
    }
    if (src_type == VIOLIN_PSET_AMP_E && dst_type == VIOLIN_PSET_AMP_M) {
        out->migration_weight = 0u;
        out->migration_allowed = 0u;
        out->steal_allowed = 1u;
        return true;
    }

    /* M -> P and E -> P */
    out->migration_weight = 0u;
    out->migration_allowed = 0u;
    out->steal_allowed = 0u;
    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_EDGE_SCHED_2A_CORE_H */
