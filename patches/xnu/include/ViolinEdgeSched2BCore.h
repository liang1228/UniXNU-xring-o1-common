// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * ViolinEdgeSched2BCore.h — Freestanding C11 policy core for XRING O1 (violin)
 * 3-cluster HAS_MCORE XNU Edge AMP scheduler (E=0..3 / M=4..7 / P=8..9)
 * supporting 3 same-binary A/B/B' modes via boot-arg violin_sched_policy=0|1|2:
 *
 *   - policy=0 (Group A, default OFF):
 *       Uniform 10-core Edge (all buckets -> boot_pset E; all edges 1/1/0).
 *   - policy=1 (Group B, Path 2A proven on silicon 2026-12-06):
 *       FIXPRI/FG -> P(2), IN/DF -> M(1), UT/BG -> E(0).
 *       P->M(63), P->E(128), M->E(64), M->P(no_spill), E->M(steal_only), E->P(no_spill).
 *   - policy=2 (Group B', HyperOS Perfetto-aligned A725H-primary UI):
 *       FIXPRI -> P(2), FG/IN/DF -> M(1), UT/BG -> E(0).
 *       Bucket-graded M->P: FIXPRI/FG/IN allow weighted burst spill up to P (weight 64 < M->E 128);
 *       DF/UT/BG prohibit M->P (0/0/0) so non-interactive work stays strictly off X925.
 *       P->M(63), P->E(128), E->M(steal_only), E->P(no_spill).
 *       Satisfies XNU sched_edge_config_verify() non-decreasing QoS strictness & full transitivity.
 */
#ifndef VIOLIN_EDGE_SCHED_2B_CORE_H
#define VIOLIN_EDGE_SCHED_2B_CORE_H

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
#define VIOLIN_SCHED_POLICY_A_DEFAULT   0u /* Default OFF: uniform 10-core Edge */
#define VIOLIN_SCHED_POLICY_B_2A        1u /* Path 2A: FIXPRI/FG->P, IN/DF->M, UT/BG->E */
#define VIOLIN_SCHED_POLICY_BP_M_UI     2u /* Path 2B (B'): FIXPRI->P, FG/IN/DF->M, UT/BG->E + M->P interactive burst */
#define VIOLIN_SCHED_POLICY_MAX         2u

typedef struct {
    uint32_t migration_weight;
    uint8_t  migration_allowed;
    uint8_t  steal_allowed;
} violin_edge_2b_spec_t;

static inline uint32_t __attribute__((unused)) violin_edge_2b_sanitize_policy(uint32_t raw)
{
    if (raw == VIOLIN_SCHED_POLICY_B_2A) {
        return VIOLIN_SCHED_POLICY_B_2A;
    }
    if (raw == VIOLIN_SCHED_POLICY_BP_M_UI) {
        return VIOLIN_SCHED_POLICY_BP_M_UI;
    }
    return VIOLIN_SCHED_POLICY_A_DEFAULT;
}

static inline uint32_t __attribute__((unused)) violin_edge_2b_phys_cluster_id(uint32_t cluster_type)
{
    if (cluster_type == VIOLIN_CLUSTER_TYPE_M) {
        return 1u;
    }
    if (cluster_type == VIOLIN_CLUSTER_TYPE_P) {
        return 2u;
    }
    return 0u;
}

static inline uint8_t __attribute__((unused)) violin_edge_2b_preferred_pset(
    uint32_t policy,
    uint32_t bucket,
    uint8_t boot_pset,
    uint8_t e_pset,
    uint8_t m_pset,
    uint8_t p_pset)
{
    const uint32_t pol = violin_edge_2b_sanitize_policy(policy);
    if (pol == VIOLIN_SCHED_POLICY_A_DEFAULT) {
        return boot_pset;
    }

    if (pol == VIOLIN_SCHED_POLICY_B_2A) {
        if (bucket <= VIOLIN_BUCKET_SHARE_FG) {
            if (p_pset != VIOLIN_PSET_ID_INVALID) return p_pset;
            if (m_pset != VIOLIN_PSET_ID_INVALID) return m_pset;
            return boot_pset;
        }
        if (bucket <= VIOLIN_BUCKET_SHARE_DF) {
            if (m_pset != VIOLIN_PSET_ID_INVALID) return m_pset;
            if (p_pset != VIOLIN_PSET_ID_INVALID) return p_pset;
            return boot_pset;
        }
        return (e_pset != VIOLIN_PSET_ID_INVALID) ? e_pset : boot_pset;
    }

    /* Policy B' (pol == 2): HyperOS-aligned A725H-primary UI
     *   - FIXPRI     -> P(2) (fallback M -> boot)
     *   - FG / IN/DF -> M(1) (4x A725H everyday interactive workhorse; fallback P -> boot)
     *   - UT / BG    -> E(0) (2x A520 + 2x A725L; zero policy4 pollution)
     */
    if (bucket == VIOLIN_BUCKET_FIXPRI) {
        if (p_pset != VIOLIN_PSET_ID_INVALID) return p_pset;
        if (m_pset != VIOLIN_PSET_ID_INVALID) return m_pset;
        return boot_pset;
    }
    if (bucket <= VIOLIN_BUCKET_SHARE_DF) {
        if (m_pset != VIOLIN_PSET_ID_INVALID) return m_pset;
        if (p_pset != VIOLIN_PSET_ID_INVALID) return p_pset;
        return boot_pset;
    }
    return (e_pset != VIOLIN_PSET_ID_INVALID) ? e_pset : boot_pset;
}

static inline bool __attribute__((unused)) violin_edge_2b_edge_entry(
    uint32_t policy,
    uint32_t bucket,
    uint32_t src_type,
    uint32_t dst_type,
    uint32_t dst_pset_id,
    violin_edge_2b_spec_t *out)
{
    if (out == (violin_edge_2b_spec_t *)0 ||
        bucket >= VIOLIN_BUCKET_SCHED_MAX ||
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

    const uint32_t pol = violin_edge_2b_sanitize_policy(policy);
    if (pol == VIOLIN_SCHED_POLICY_A_DEFAULT) {
        out->migration_weight = (src_type == VIOLIN_PSET_AMP_P && dst_type == VIOLIN_PSET_AMP_M)
                                ? dst_pset_id
                                : 0u;
        out->migration_allowed = 1u;
        out->steal_allowed = 1u;
        return true;
    }

    /* Common P -> M / P -> E / E -> M / E -> P rules shared by Policy B and Policy B' */
    if (src_type == VIOLIN_PSET_AMP_P && dst_type == VIOLIN_PSET_AMP_M) {
        /* XNU CONFIG_SCHED_PERF_ISLANDS subtracts dst_pset_id (1) -> effective 63 < P->E (128) */
        out->migration_weight = (dst_pset_id < 64u) ? 64u : (dst_pset_id + 1u);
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
        /* Idle M may steal E backlog; E never proactively wakes M */
        out->migration_weight = 0u;
        out->migration_allowed = 0u;
        out->steal_allowed = 1u;
        return true;
    }
    if (src_type == VIOLIN_PSET_AMP_E && dst_type == VIOLIN_PSET_AMP_P) {
        /* Background NEVER touches X925 */
        out->migration_weight = 0u;
        out->migration_allowed = 0u;
        out->steal_allowed = 0u;
        return true;
    }

    if (pol == VIOLIN_SCHED_POLICY_B_2A) {
        if (src_type == VIOLIN_PSET_AMP_M && dst_type == VIOLIN_PSET_AMP_E) {
            out->migration_weight = 64u;
            out->migration_allowed = 1u;
            out->steal_allowed = 1u;
            return true;
        }
        /* M -> P: no_spill under Policy B */
        out->migration_weight = 0u;
        out->migration_allowed = 0u;
        out->steal_allowed = 0u;
        return true;
    }

    /* Policy B' (pol == 2):
     *   - M -> P: interactive buckets (FIXPRI/FG/IN) burst up to X925 (weight 64 < M->E 128);
     *             DF/UT/BG strictly no_spill (0/0/0) -> non-decreasing QoS strictness satisfied!
     *   - M -> E: interactive buckets spill to E only after P (weight 128 > 64; also satisfies
     *             M->P->E transitivity); DF/UT/BG spill normally to E (weight 64).
     */
    if (src_type == VIOLIN_PSET_AMP_M && dst_type == VIOLIN_PSET_AMP_P) {
        if (bucket <= VIOLIN_BUCKET_SHARE_IN) {
            out->migration_weight = 64u;
            out->migration_allowed = 1u;
            out->steal_allowed = 1u;
        } else {
            out->migration_weight = 0u;
            out->migration_allowed = 0u;
            out->steal_allowed = 0u;
        }
        return true;
    }
    if (src_type == VIOLIN_PSET_AMP_M && dst_type == VIOLIN_PSET_AMP_E) {
        out->migration_weight = (bucket <= VIOLIN_BUCKET_SHARE_IN) ? 128u : 64u;
        out->migration_allowed = 1u;
        out->steal_allowed = 1u;
        return true;
    }

    return false;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_EDGE_SCHED_2B_CORE_H */
