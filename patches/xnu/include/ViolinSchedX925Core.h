// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * ViolinSchedX925Core.h — Freestanding C11 policy core for XRING O1 (violin)
 * 3-cluster HAS_MCORE XNU Edge AMP scheduler (E=cpu0..3 / M=cpu4..7 / P=cpu8..9)
 * — Wave 3.0i "X925-Priority Single-Core / Interactive Compute" (policy 3).
 *
 * Single source of truth shared by:
 *   1. Host ASan+UBSan / UBSan-trap / aarch64 freestanding tests (test_sched_x925_core.c)
 *   2. Isolated xnu-12377.121.6 osfmk/kern/sched_clutch.c rebuild (build_sched_x925.py)
 *
 * Root cause addressed (verified against Plan E RELEASE sched_clutch.o + wave3.0h boot-args):
 *   wave3.0h boots `violin_sched_policy=1` on Plan E's Path-2A sched_clutch.o, i.e.
 *   FIXPRI/FG -> P, IN/DF -> M, UT/BG -> E with M->P and E->P = no_spill (0/0/0).
 *   Single-threaded CLI/SSH/benchmark/compute threads run at default QoS (pri 31 ->
 *   TH_BUCKET_SHARE_DF) or IN, so their clutch bucket group prefers M (A725H) and the
 *   Edge matrix forbids both migration AND steal into the X925 pset: an idle X925 can
 *   never pick them up, and the PM v9.5 X925 (cluster 3) 3398 MHz / DDR 9600 tier is
 *   never triggered by them.
 *
 * Policy encoding (requested value = boot-arg `violin_sched_policy`, exported global
 * `_violin_sched_policy`, also the DWC3 `sched.policy` knob 0..1 — semantics kept):
 *   0 (A)   : uniform 10-core Edge (all buckets -> boot pset; all edges free).
 *   1 (B)   : Path 2A (bit-identical to ViolinEdgeSched2ACore.h) — only when
 *             `violin_x925_1t=0`; with the default `violin_x925_1t=1`, a requested 1
 *             is promoted to the effective policy 3 below (ZERO new boot-args needed).
 *   2 (B')  : Path 2B (bit-identical to ViolinEdgeSched2BCore.h).
 *   3 (X925): FIXPRI/FG/IN/DF -> P (X925), UT/BG -> E (strict, never P).
 *             P->M weighted 64 (XNU PERF_ISLANDS subtracts M pset_id 1 -> 63) and
 *             P->E 128: 3..10 thread workloads overflow P -> M -> E smoothly.
 *             M->P (FIXPRI..DF) 1/1/32 and M->E 1/1/128; M->P (UT/BG) 0/0/0.
 *             E->M steal_only 0/1/0 (2A semantics), E->P 0/0/0 (all buckets).
 *   Unknown non-zero requested values keep Plan E 2A semantics ("non-zero = 2A on").
 *
 * The matrices satisfy xnu-12377 sched_edge_config_verify():
 *   - non-decreasing QoS strictness (lower bucket never more permissive than higher)
 *   - full transitivity (any migration path a->..->d implies a direct a->d edge with
 *     migration AND steal allowed)
 * and RELEASE kernels (where sched_edge_config_verify() is compiled out) re-run the
 * identical checks at boot via violin_x925_verify_*() below.
 *
 * Pure freestanding C11 (<stdbool.h>, <stdint.h> only): no libc, no FP, no heap,
 * no recursion, no static pointer tables (zero __DATA_CONST growth in XNU).
 */
#ifndef VIOLIN_SCHED_X925_CORE_H
#define VIOLIN_SCHED_X925_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Must match xnu-12377 osfmk/arm/machine_routines.h cluster_type_t */
#define VIOLIN_X925_CLUSTER_SMP        0u
#define VIOLIN_X925_CLUSTER_E          1u
#define VIOLIN_X925_CLUSTER_P          2u
#define VIOLIN_X925_CLUSTER_M          3u

/* Must match xnu-12377 osfmk/kern/processor.h pset_type_t (HAS_MCORE) */
#define VIOLIN_X925_PSET_E             0u
#define VIOLIN_X925_PSET_P             1u
#define VIOLIN_X925_PSET_M             2u
#define VIOLIN_X925_PSET_TYPE_MAX      3u

/* Must match xnu-12377 osfmk/kern/sched.h sched_bucket_t */
#define VIOLIN_X925_BUCKET_FIXPRI      0u
#define VIOLIN_X925_BUCKET_FG          1u
#define VIOLIN_X925_BUCKET_IN          2u
#define VIOLIN_X925_BUCKET_DF          3u
#define VIOLIN_X925_BUCKET_UT          4u
#define VIOLIN_X925_BUCKET_BG          5u
#define VIOLIN_X925_BUCKET_MAX         6u

#define VIOLIN_X925_PSET_ID_INVALID    0xFFu
#define VIOLIN_X925_MAX_PSETS          8u

/* Requested / effective policy values */
#define VIOLIN_X925_POLICY_A_UNIFORM   0u
#define VIOLIN_X925_POLICY_B_2A        1u
#define VIOLIN_X925_POLICY_BP_2B       2u
#define VIOLIN_X925_POLICY_X925        3u
#define VIOLIN_X925_POLICY_MAX         3u

/* boot-arg violin_x925_1t default (absent => 1 => requested 1 promoted to 3) */
#define VIOLIN_X925_1T_DEFAULT         1u

/* Policy 3 edge weights (pre-PERF_ISLANDS values handed to XNU) */
#define VIOLIN_X925_W_P_TO_M           64u   /* XNU subtracts dst pset_id (M=1) -> 63 */
#define VIOLIN_X925_W_P_TO_E           128u
#define VIOLIN_X925_W_M_TO_P           32u
#define VIOLIN_X925_W_M_TO_E           128u
#define VIOLIN_X925_W_LEGACY_M_TO_E    64u
#define VIOLIN_X925_W_2B_M_TO_P        64u
#define VIOLIN_X925_W_2B_M_TO_E_HI     128u

typedef struct {
    uint32_t migration_weight;
    uint8_t  migration_allowed;
    uint8_t  steal_allowed;
} violin_x925_edge_t;

/* ---------------------------------------------------------------------------
 * Boot-arg resolution
 * ------------------------------------------------------------------------- */

/* `violin_sched_policy`: absent -> keep current (0); 0..3 verbatim; other non-zero -> 1 (Plan E 2A compat). */
static inline uint32_t __attribute__((unused))
violin_x925_sanitize_requested(bool has_arg, uint32_t raw, uint32_t current)
{
    if (!has_arg) {
        return (current <= VIOLIN_X925_POLICY_MAX) ? current : VIOLIN_X925_POLICY_B_2A;
    }
    if (raw <= VIOLIN_X925_POLICY_MAX) {
        return raw;
    }
    return VIOLIN_X925_POLICY_B_2A;
}

/* `violin_x925_1t`: absent -> 1 (default ON); 0 -> 0; any other value -> 1. */
static inline uint32_t __attribute__((unused))
violin_x925_sanitize_1t(bool has_arg, uint32_t raw)
{
    if (!has_arg) {
        return VIOLIN_X925_1T_DEFAULT;
    }
    return (raw == 0u) ? 0u : 1u;
}

/* Effective scheduling policy from the requested value (global/knob) and violin_x925_1t. */
static inline uint32_t __attribute__((unused))
violin_x925_effective_policy(uint32_t requested, uint32_t x925_1t)
{
    uint32_t r = (requested <= VIOLIN_X925_POLICY_MAX) ? requested : VIOLIN_X925_POLICY_B_2A;
    if (r == VIOLIN_X925_POLICY_B_2A && x925_1t != 0u) {
        return VIOLIN_X925_POLICY_X925;
    }
    return r;
}

/* Dense phys_cluster_id under !HAS_CLUSTER (identical to Path 2A/2B): E/SMP->0, M->1, P->2. */
static inline uint32_t __attribute__((unused))
violin_x925_phys_cluster_id(uint32_t cluster_type)
{
    if (cluster_type == VIOLIN_X925_CLUSTER_M) {
        return 1u;
    }
    if (cluster_type == VIOLIN_X925_CLUSTER_P) {
        return 2u;
    }
    return 0u;
}

/* ---------------------------------------------------------------------------
 * Preferred pset per scheduling bucket
 * ------------------------------------------------------------------------- */

static inline uint8_t
violin_x925_pick2(uint8_t first, uint8_t second, uint8_t boot_pset)
{
    if (first != VIOLIN_X925_PSET_ID_INVALID) {
        return first;
    }
    if (second != VIOLIN_X925_PSET_ID_INVALID) {
        return second;
    }
    return boot_pset;
}

static inline uint8_t __attribute__((unused))
violin_x925_preferred_pset(
    uint32_t eff_policy,
    uint32_t bucket,
    uint8_t boot_pset,
    uint8_t e_pset,
    uint8_t m_pset,
    uint8_t p_pset)
{
    const uint8_t e_or_boot = (e_pset != VIOLIN_X925_PSET_ID_INVALID) ? e_pset : boot_pset;

    switch (eff_policy) {
    case VIOLIN_X925_POLICY_B_2A:
        if (bucket <= VIOLIN_X925_BUCKET_FG) {
            return violin_x925_pick2(p_pset, m_pset, boot_pset);
        }
        if (bucket <= VIOLIN_X925_BUCKET_DF) {
            return violin_x925_pick2(m_pset, p_pset, boot_pset);
        }
        return e_or_boot;
    case VIOLIN_X925_POLICY_BP_2B:
        if (bucket == VIOLIN_X925_BUCKET_FIXPRI) {
            return violin_x925_pick2(p_pset, m_pset, boot_pset);
        }
        if (bucket <= VIOLIN_X925_BUCKET_DF) {
            return violin_x925_pick2(m_pset, p_pset, boot_pset);
        }
        return e_or_boot;
    case VIOLIN_X925_POLICY_X925:
        /* FIXPRI / FG / IN / DF -> X925 (fallback A725H -> boot); UT / BG -> E */
        if (bucket <= VIOLIN_X925_BUCKET_DF) {
            return violin_x925_pick2(p_pset, m_pset, boot_pset);
        }
        return e_or_boot;
    default:
        return boot_pset;
    }
}

/* ---------------------------------------------------------------------------
 * Edge matrix entry (pre-PERF_ISLANDS value; XNU applies P->M -= dst_pset_id)
 * ------------------------------------------------------------------------- */

static inline void
violin_x925_set(violin_x925_edge_t *out, uint32_t w, uint8_t mig, uint8_t steal)
{
    out->migration_weight = w;
    out->migration_allowed = mig;
    out->steal_allowed = steal;
}

static inline bool __attribute__((unused))
violin_x925_edge_entry(
    uint32_t eff_policy,
    uint32_t bucket,
    uint32_t src_type,
    uint32_t dst_type,
    uint32_t dst_pset_id,
    violin_x925_edge_t *out)
{
    if (out == (violin_x925_edge_t *)0 ||
        bucket >= VIOLIN_X925_BUCKET_MAX ||
        src_type >= VIOLIN_X925_PSET_TYPE_MAX ||
        dst_type >= VIOLIN_X925_PSET_TYPE_MAX ||
        eff_policy > VIOLIN_X925_POLICY_MAX) {
        return false;
    }

    if (src_type == dst_type) {
        violin_x925_set(out, 0u, 1u, 1u);
        return true;
    }

    if (eff_policy == VIOLIN_X925_POLICY_A_UNIFORM) {
        violin_x925_set(out,
                        (src_type == VIOLIN_X925_PSET_P && dst_type == VIOLIN_X925_PSET_M) ? dst_pset_id : 0u,
                        1u, 1u);
        return true;
    }

    /* Shared by 2A / 2B / X925 */
    if (src_type == VIOLIN_X925_PSET_P && dst_type == VIOLIN_X925_PSET_M) {
        violin_x925_set(out, (dst_pset_id < VIOLIN_X925_W_P_TO_M) ? VIOLIN_X925_W_P_TO_M : (dst_pset_id + 1u), 1u, 1u);
        return true;
    }
    if (src_type == VIOLIN_X925_PSET_P && dst_type == VIOLIN_X925_PSET_E) {
        violin_x925_set(out, VIOLIN_X925_W_P_TO_E, 1u, 1u);
        return true;
    }
    if (src_type == VIOLIN_X925_PSET_E && dst_type == VIOLIN_X925_PSET_M) {
        /* steal_only: an idle A725H may drain queued E backlog; E never pushes to M */
        violin_x925_set(out, 0u, 0u, 1u);
        return true;
    }
    if (src_type == VIOLIN_X925_PSET_E && dst_type == VIOLIN_X925_PSET_P) {
        /* Background / E-preferred work NEVER migrates to or is stolen by X925 */
        violin_x925_set(out, 0u, 0u, 0u);
        return true;
    }

    /* Remaining: M -> E, M -> P */
    if (eff_policy == VIOLIN_X925_POLICY_B_2A) {
        if (dst_type == VIOLIN_X925_PSET_E) {
            violin_x925_set(out, VIOLIN_X925_W_LEGACY_M_TO_E, 1u, 1u);
        } else {
            violin_x925_set(out, 0u, 0u, 0u);
        }
        return true;
    }

    const bool interactive_2b = (bucket <= VIOLIN_X925_BUCKET_IN);
    const bool compute_x925 = (bucket <= VIOLIN_X925_BUCKET_DF);

    if (eff_policy == VIOLIN_X925_POLICY_BP_2B) {
        if (dst_type == VIOLIN_X925_PSET_P) {
            if (interactive_2b) {
                violin_x925_set(out, VIOLIN_X925_W_2B_M_TO_P, 1u, 1u);
            } else {
                violin_x925_set(out, 0u, 0u, 0u);
            }
        } else {
            violin_x925_set(out, interactive_2b ? VIOLIN_X925_W_2B_M_TO_E_HI : VIOLIN_X925_W_LEGACY_M_TO_E, 1u, 1u);
        }
        return true;
    }

    /* Policy 3 (X925) */
    if (dst_type == VIOLIN_X925_PSET_P) {
        if (compute_x925) {
            violin_x925_set(out, VIOLIN_X925_W_M_TO_P, 1u, 1u);
        } else {
            violin_x925_set(out, 0u, 0u, 0u);
        }
    } else {
        violin_x925_set(out, VIOLIN_X925_W_M_TO_E, 1u, 1u);
    }
    return true;
}

/*
 * Model of xnu-12377 sched_edge_cpu_init_completed() HAS_MCORE && CONFIG_SCHED_PERF_ISLANDS
 * post-processing (sched_clutch.c L6427-6440). Returns false if XNU's assert3u would fire.
 */
static inline bool __attribute__((unused))
violin_x925_perf_islands_adjust(
    uint32_t src_type,
    uint32_t dst_type,
    uint32_t dst_pset_id,
    uint32_t bucket,
    violin_x925_edge_t *edge)
{
    if (edge == (violin_x925_edge_t *)0) {
        return false;
    }
    if (src_type == VIOLIN_X925_PSET_M && dst_type == VIOLIN_X925_PSET_M) {
        if (bucket == VIOLIN_X925_BUCKET_BG) {
            violin_x925_set(edge, 0u, 0u, 0u);
        } else {
            static const uint32_t k_friction_us[VIOLIN_X925_BUCKET_MAX] = { 0u, 0u, 250u, 500u, 1000u, 2000u };
            edge->migration_weight = (bucket < VIOLIN_X925_BUCKET_MAX) ? k_friction_us[bucket] : 0u;
        }
        return true;
    }
    if (src_type == VIOLIN_X925_PSET_P && dst_type == VIOLIN_X925_PSET_M) {
        if (edge->migration_weight < dst_pset_id) {
            return false;
        }
        edge->migration_weight -= dst_pset_id;
    }
    return true;
}

/* ---------------------------------------------------------------------------
 * sched_edge_config_verify() port (usable in RELEASE kernels and on host)
 * ------------------------------------------------------------------------- */

typedef bool (*violin_x925_edge_get_fn)(void *ctx, uint32_t src, uint32_t dst,
                                        uint32_t bucket, violin_x925_edge_t *out);

/* Number of non-decreasing-QoS-strictness violations (XNU PERMISSIVE_MIGRATION_BUCKET = FIXPRI). */
static inline uint32_t __attribute__((unused))
violin_x925_verify_strictness(uint32_t npsets, violin_x925_edge_get_fn get, void *ctx)
{
    if (get == (violin_x925_edge_get_fn)0 || npsets > VIOLIN_X925_MAX_PSETS) {
        return 1u;
    }
    uint32_t violations = 0u;
    for (uint32_t s = 0u; s < npsets; ++s) {
        for (uint32_t d = 0u; d < npsets; ++d) {
            for (uint32_t b = 1u; b < VIOLIN_X925_BUCKET_MAX; ++b) {
                violin_x925_edge_t e, hi;
                if (!get(ctx, s, d, b, &e) || !get(ctx, s, d, b - 1u, &hi)) {
                    violations++;
                    continue;
                }
                if ((e.migration_allowed && !hi.migration_allowed) ||
                    (e.steal_allowed && !hi.steal_allowed)) {
                    violations++;
                }
            }
        }
    }
    return violations;
}

/*
 * Number of transitivity violations: iterative (bounded-stack) equivalent of XNU's
 * sched_edge_config_verify_transitive_traverse() DFS over reverse migration edges.
 */
static inline uint32_t __attribute__((unused))
violin_x925_verify_transitive(uint32_t npsets, violin_x925_edge_get_fn get, void *ctx)
{
    if (get == (violin_x925_edge_get_fn)0 || npsets > VIOLIN_X925_MAX_PSETS) {
        return 1u;
    }
    uint32_t violations = 0u;
    for (uint32_t b = 0u; b < VIOLIN_X925_BUCKET_MAX; ++b) {
        for (uint32_t dst = 0u; dst < npsets; ++dst) {
            uint8_t stack[VIOLIN_X925_MAX_PSETS];
            uint32_t sp = 0u;
            uint32_t visited = 1u << dst;
            stack[sp++] = (uint8_t)dst;
            while (sp > 0u) {
                const uint32_t curr = stack[--sp];
                for (uint32_t next = 0u; next < npsets; ++next) {
                    if (next == curr) {
                        continue;
                    }
                    violin_x925_edge_t path;
                    if (!get(ctx, next, curr, b, &path)) {
                        violations++;
                        continue;
                    }
                    if (!path.migration_allowed) {
                        continue;
                    }
                    if (next != dst) {
                        violin_x925_edge_t direct;
                        if (!get(ctx, next, dst, b, &direct) ||
                            !direct.migration_allowed || !direct.steal_allowed) {
                            violations++;
                        }
                    }
                    if ((visited & (1u << next)) == 0u && sp < VIOLIN_X925_MAX_PSETS) {
                        visited |= (1u << next);
                        stack[sp++] = (uint8_t)next;
                    }
                }
            }
        }
    }
    return violations;
}

/*
 * Isolation / routing-intent violations for a live matrix:
 *   - policies 1/2/3: UT and BG never prefer P (when E exists), and no edge from a
 *     non-P pset into a P pset allows migration or steal for UT/BG.
 *   - policy 3: FIXPRI/FG/IN/DF prefer P (when P exists); UT/BG prefer E (when E exists).
 * `types[i]` is the pset_type of pset i, `pref[b]` the default preferred pset of bucket b.
 */
static inline uint32_t __attribute__((unused))
violin_x925_verify_isolation(
    uint32_t eff_policy,
    uint32_t npsets,
    const uint8_t *types,
    const uint8_t *pref,
    violin_x925_edge_get_fn get,
    void *ctx)
{
    if (types == (const uint8_t *)0 || pref == (const uint8_t *)0 ||
        get == (violin_x925_edge_get_fn)0 || npsets > VIOLIN_X925_MAX_PSETS) {
        return 1u;
    }
    if (eff_policy == VIOLIN_X925_POLICY_A_UNIFORM) {
        return 0u;
    }
    bool has_e = false, has_p = false;
    for (uint32_t i = 0u; i < npsets; ++i) {
        has_e = has_e || (types[i] == VIOLIN_X925_PSET_E);
        has_p = has_p || (types[i] == VIOLIN_X925_PSET_P);
    }
    uint32_t violations = 0u;
    for (uint32_t b = 0u; b < VIOLIN_X925_BUCKET_MAX; ++b) {
        const uint32_t pp = pref[b];
        const bool pref_valid = (pp < npsets);
        if (!pref_valid) {
            violations++;
            continue;
        }
        const bool bg_class = (b >= VIOLIN_X925_BUCKET_UT);
        if (bg_class && has_e && types[pp] != VIOLIN_X925_PSET_E) {
            violations++;
        }
        if (eff_policy == VIOLIN_X925_POLICY_X925 && !bg_class && has_p &&
            types[pp] != VIOLIN_X925_PSET_P) {
            violations++;
        }
        if (!bg_class) {
            continue;
        }
        for (uint32_t s = 0u; s < npsets; ++s) {
            if (types[s] == VIOLIN_X925_PSET_P) {
                continue;
            }
            for (uint32_t d = 0u; d < npsets; ++d) {
                if (types[d] != VIOLIN_X925_PSET_P) {
                    continue;
                }
                violin_x925_edge_t e;
                if (!get(ctx, s, d, b, &e) || e.migration_allowed || e.steal_allowed) {
                    violations++;
                }
            }
        }
    }
    return violations;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_SCHED_X925_CORE_H */
