// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * test_sched_x925_core.c — Host TDD for ViolinSchedX925Core.h (Wave 3.0i).
 *
 *   gcc   -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined
 *   clang -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=undefined -fsanitize-trap=undefined
 *
 * Covers: boot-arg resolution, bit-exact legacy equivalence vs Plan E Path 2A header and
 * Path 2B header, the policy-3 routing matrix for every QoS bucket, XNU
 * sched_edge_config_verify() strictness + transitivity on every topology, UT/BG
 * off-X925 isolation, negative (fault-injection) verifier tests, and an Edge
 * choose/steal routing model that reproduces the wave3.0h root cause.
 */
#include <stdio.h>
#include <string.h>

#include "ViolinSchedX925Core.h"
#include "ViolinEdgeSched2ACore.h"
#include "ViolinEdgeSched2BCore.h"

static unsigned g_checks;
static unsigned g_fail;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        g_checks++;                                                                  \
        if (!(cond)) {                                                               \
            g_fail++;                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                            \
    } while (0)

enum { E = VIOLIN_X925_PSET_E, P = VIOLIN_X925_PSET_P, M = VIOLIN_X925_PSET_M };
#define NB VIOLIN_X925_BUCKET_MAX
#define INV VIOLIN_X925_PSET_ID_INVALID

/* ----------------------------------------------------------------------------- */
/* XNU-like matrix built exactly as sched_edge_cpu_init_completed() would        */
/* ----------------------------------------------------------------------------- */
typedef struct {
    uint32_t npsets;
    uint8_t types[VIOLIN_X925_MAX_PSETS];
    uint8_t ncpu[VIOLIN_X925_MAX_PSETS];
    violin_x925_edge_t e[VIOLIN_X925_MAX_PSETS][VIOLIN_X925_MAX_PSETS][NB];
    uint8_t pref[NB];
} matrix_t;

static bool mat_get(void *ctx, uint32_t s, uint32_t d, uint32_t b, violin_x925_edge_t *out)
{
    const matrix_t *m = (const matrix_t *)ctx;
    if (m == NULL || s >= m->npsets || d >= m->npsets || b >= NB || out == NULL) {
        return false;
    }
    *out = m->e[s][d][b];
    return true;
}

static bool build_matrix(matrix_t *m, uint32_t policy, uint32_t npsets, const uint8_t *types, const uint8_t *ncpu)
{
    memset(m, 0, sizeof(*m));
    m->npsets = npsets;
    uint8_t ep = INV, mp = INV, pp = INV;
    for (uint32_t i = 0; i < npsets; ++i) {
        m->types[i] = types[i];
        m->ncpu[i] = ncpu ? ncpu[i] : 1u;
        if (types[i] == E && ep == INV) ep = (uint8_t)i;
        else if (types[i] == M && mp == INV) mp = (uint8_t)i;
        else if (types[i] == P && pp == INV) pp = (uint8_t)i;
    }
    for (uint32_t b = 0; b < NB; ++b) {
        m->pref[b] = violin_x925_preferred_pset(policy, b, 0u, ep, mp, pp);
    }
    for (uint32_t s = 0; s < npsets; ++s) {
        for (uint32_t d = 0; d < npsets; ++d) {
            for (uint32_t b = 0; b < NB; ++b) {
                violin_x925_edge_t e;
                if (s == d) {
                    memset(&e, 0, sizeof(e)); /* XNU never sets self edges */
                } else {
                    if (!violin_x925_edge_entry(policy, b, types[s], types[d], d, &e)) return false;
                    if (!violin_x925_perf_islands_adjust(types[s], types[d], d, b, &e)) return false;
                }
                m->e[s][d][b] = e;
            }
        }
    }
    return true;
}

/* ----------------------------------------------------------------------------- */
static void test_resolution(void)
{
    CHECK(violin_x925_sanitize_requested(false, 7u, 0u) == 0u);
    CHECK(violin_x925_sanitize_requested(false, 0u, 2u) == 2u);
    CHECK(violin_x925_sanitize_requested(false, 0u, 9u) == 1u);
    for (uint32_t r = 0; r <= 3u; ++r) CHECK(violin_x925_sanitize_requested(true, r, 0u) == r);
    CHECK(violin_x925_sanitize_requested(true, 4u, 0u) == 1u);
    CHECK(violin_x925_sanitize_requested(true, 0xFFFFFFFFu, 0u) == 1u);

    CHECK(violin_x925_sanitize_1t(false, 0u) == 1u);
    CHECK(violin_x925_sanitize_1t(true, 0u) == 0u);
    CHECK(violin_x925_sanitize_1t(true, 1u) == 1u);
    CHECK(violin_x925_sanitize_1t(true, 5u) == 1u);

    /* x925_1t=1 (default): wave3.0h's existing `violin_sched_policy=1` becomes policy 3 */
    CHECK(violin_x925_effective_policy(0u, 1u) == 0u);
    CHECK(violin_x925_effective_policy(1u, 1u) == 3u);
    CHECK(violin_x925_effective_policy(2u, 1u) == 2u);
    CHECK(violin_x925_effective_policy(3u, 1u) == 3u);
    CHECK(violin_x925_effective_policy(9u, 1u) == 3u);
    /* x925_1t=0: instant same-binary A/B back to exact Path 2A */
    CHECK(violin_x925_effective_policy(0u, 0u) == 0u);
    CHECK(violin_x925_effective_policy(1u, 0u) == 1u);
    CHECK(violin_x925_effective_policy(2u, 0u) == 2u);
    CHECK(violin_x925_effective_policy(3u, 0u) == 3u);
    CHECK(violin_x925_effective_policy(9u, 0u) == 1u);

    CHECK(violin_x925_phys_cluster_id(VIOLIN_X925_CLUSTER_SMP) == 0u);
    CHECK(violin_x925_phys_cluster_id(VIOLIN_X925_CLUSTER_E) == 0u);
    CHECK(violin_x925_phys_cluster_id(VIOLIN_X925_CLUSTER_M) == 1u);
    CHECK(violin_x925_phys_cluster_id(VIOLIN_X925_CLUSTER_P) == 2u);
    for (uint32_t c = 0; c < 6u; ++c) {
        CHECK(violin_x925_phys_cluster_id(c) == violin_edge_2a_phys_cluster_id(c));
        CHECK(violin_x925_phys_cluster_id(c) == violin_edge_2b_phys_cluster_id(c));
    }
}

/* ----------------------------------------------------------------------------- */
static void test_constants_match_legacy(void)
{
    CHECK(VIOLIN_X925_PSET_E == VIOLIN_PSET_AMP_E && VIOLIN_X925_PSET_P == VIOLIN_PSET_AMP_P &&
          VIOLIN_X925_PSET_M == VIOLIN_PSET_AMP_M);
    CHECK(VIOLIN_X925_CLUSTER_SMP == VIOLIN_CLUSTER_TYPE_SMP && VIOLIN_X925_CLUSTER_E == VIOLIN_CLUSTER_TYPE_E &&
          VIOLIN_X925_CLUSTER_P == VIOLIN_CLUSTER_TYPE_P && VIOLIN_X925_CLUSTER_M == VIOLIN_CLUSTER_TYPE_M);
    CHECK(VIOLIN_X925_BUCKET_FIXPRI == VIOLIN_BUCKET_FIXPRI && VIOLIN_X925_BUCKET_FG == VIOLIN_BUCKET_SHARE_FG &&
          VIOLIN_X925_BUCKET_IN == VIOLIN_BUCKET_SHARE_IN && VIOLIN_X925_BUCKET_DF == VIOLIN_BUCKET_SHARE_DF &&
          VIOLIN_X925_BUCKET_UT == VIOLIN_BUCKET_SHARE_UT && VIOLIN_X925_BUCKET_BG == VIOLIN_BUCKET_SHARE_BG &&
          VIOLIN_X925_BUCKET_MAX == VIOLIN_BUCKET_SCHED_MAX);
    CHECK(VIOLIN_X925_PSET_ID_INVALID == VIOLIN_PSET_ID_INVALID);
    CHECK(VIOLIN_X925_POLICY_A_UNIFORM == VIOLIN_SCHED_POLICY_A_DEFAULT);
    CHECK(VIOLIN_X925_POLICY_B_2A == VIOLIN_SCHED_POLICY_B_2A);
    CHECK(VIOLIN_X925_POLICY_BP_2B == VIOLIN_SCHED_POLICY_BP_M_UI);
}

/* Bit-exact equivalence: policies 0/1 vs Plan E 2A header; 0/1/2 vs 2B header. */
static void test_legacy_equivalence(void)
{
    static const uint8_t ids[] = { 0u, 1u, 2u, 3u, INV };
    unsigned mismatch = 0;
    for (uint32_t pol = 0; pol <= 2u; ++pol) {
        for (uint32_t b = 0; b < NB; ++b) {
            for (uint32_t s = 0; s < 3u; ++s) {
                for (uint32_t d = 0; d < 3u; ++d) {
                    for (uint32_t id = 0; id < 80u; ++id) {
                        violin_x925_edge_t x;
                        violin_edge_2b_spec_t y;
                        bool okx = violin_x925_edge_entry(pol, b, s, d, id, &x);
                        bool oky = violin_edge_2b_edge_entry(pol, b, s, d, id, &y);
                        if (okx != oky || x.migration_weight != y.migration_weight ||
                            x.migration_allowed != y.migration_allowed || x.steal_allowed != y.steal_allowed) {
                            mismatch++;
                        }
                        if (pol <= 1u) {
                            violin_edge_2a_spec_t z;
                            bool okz = violin_edge_2a_edge_entry(pol, s, d, id, &z);
                            if (okx != okz || x.migration_weight != z.migration_weight ||
                                x.migration_allowed != z.migration_allowed || x.steal_allowed != z.steal_allowed) {
                                mismatch++;
                            }
                        }
                    }
                }
            }
            for (unsigned a = 0; a < 5; ++a) for (unsigned c = 0; c < 5; ++c) for (unsigned d = 0; d < 5; ++d) {
                for (uint8_t boot = 0; boot < 3; ++boot) {
                    uint8_t px = violin_x925_preferred_pset(pol, b, boot, ids[a], ids[c], ids[d]);
                    uint8_t py = violin_edge_2b_preferred_pset(pol, b, boot, ids[a], ids[c], ids[d]);
                    if (px != py) mismatch++;
                    if (pol <= 1u) {
                        uint8_t pz = violin_edge_2a_preferred_pset(pol, b, boot, ids[a], ids[c], ids[d]);
                        if (px != pz) mismatch++;
                    }
                }
            }
        }
    }
    CHECK(mismatch == 0u);
    g_checks += 3u * NB * 9u * 80u; /* account exhaustive comparisons */
}

/* ----------------------------------------------------------------------------- */
static void expect_edge(uint32_t pol, uint32_t b, uint32_t s, uint32_t d, uint32_t id,
                        uint32_t w, uint8_t mig, uint8_t steal)
{
    violin_x925_edge_t e;
    CHECK(violin_x925_edge_entry(pol, b, s, d, id, &e));
    CHECK(e.migration_weight == w);
    CHECK(e.migration_allowed == mig);
    CHECK(e.steal_allowed == steal);
}

static void test_policy3_matrix(void)
{
    const uint32_t X = VIOLIN_X925_POLICY_X925;
    /* E=0, M=1, P=2 on violin */
    for (uint32_t b = 0; b < NB; ++b) {
        const bool compute = (b <= VIOLIN_X925_BUCKET_DF);
        uint8_t pref = violin_x925_preferred_pset(X, b, 0u, 0u, 1u, 2u);
        CHECK(pref == (compute ? 2u : 0u));
        expect_edge(X, b, P, M, 1u, 64u, 1u, 1u);
        expect_edge(X, b, P, E, 0u, 128u, 1u, 1u);
        expect_edge(X, b, M, E, 0u, 128u, 1u, 1u);
        expect_edge(X, b, M, P, 2u, compute ? 32u : 0u, compute ? 1u : 0u, compute ? 1u : 0u);
        expect_edge(X, b, E, M, 1u, 0u, 0u, 1u);
        expect_edge(X, b, E, P, 2u, 0u, 0u, 0u);
        expect_edge(X, b, E, E, 0u, 0u, 1u, 1u);
        expect_edge(X, b, M, M, 1u, 0u, 1u, 1u);
        expect_edge(X, b, P, P, 2u, 0u, 1u, 1u);
        /* XNU PERF_ISLANDS: P->M 64 - pset_id(1) = 63 < P->E 128 => overflow to A725H first */
        violin_x925_edge_t e;
        CHECK(violin_x925_edge_entry(X, b, P, M, 1u, &e));
        CHECK(violin_x925_perf_islands_adjust(P, M, 1u, b, &e));
        CHECK(e.migration_weight == 63u && e.migration_weight < VIOLIN_X925_W_P_TO_E);
    }
    /* Fallbacks for degraded topologies */
    CHECK(violin_x925_preferred_pset(X, VIOLIN_X925_BUCKET_DF, 0u, 0u, 1u, INV) == 1u);
    CHECK(violin_x925_preferred_pset(X, VIOLIN_X925_BUCKET_DF, 0u, 0u, INV, INV) == 0u);
    CHECK(violin_x925_preferred_pset(X, VIOLIN_X925_BUCKET_UT, 3u, INV, 1u, 2u) == 3u);
    CHECK(violin_x925_preferred_pset(X, VIOLIN_X925_BUCKET_FIXPRI, 0u, 0u, INV, 1u) == 1u);
    CHECK(violin_x925_preferred_pset(7u, VIOLIN_X925_BUCKET_FG, 5u, 0u, 1u, 2u) == 5u);

    /* Invalid inputs fail closed */
    violin_x925_edge_t e;
    CHECK(!violin_x925_edge_entry(X, NB, P, M, 1u, &e));
    CHECK(!violin_x925_edge_entry(X, 0u, 3u, M, 1u, &e));
    CHECK(!violin_x925_edge_entry(X, 0u, P, 3u, 1u, &e));
    CHECK(!violin_x925_edge_entry(4u, 0u, P, M, 1u, &e));
    CHECK(!violin_x925_edge_entry(X, 0u, P, M, 1u, NULL));
    CHECK(!violin_x925_perf_islands_adjust(P, M, 1u, 0u, NULL));
    e.migration_weight = 0u; e.migration_allowed = 1u; e.steal_allowed = 1u;
    CHECK(!violin_x925_perf_islands_adjust(P, M, 1u, 0u, &e)); /* XNU assert3u would fire */
}

/* ----------------------------------------------------------------------------- */
typedef struct { const char *name; uint32_t n; uint8_t types[VIOLIN_X925_MAX_PSETS]; uint8_t ncpu[VIOLIN_X925_MAX_PSETS]; } topo_t;

static const topo_t k_topos[] = {
    { "violin-EMP", 3u, { E, M, P }, { 4u, 4u, 2u } },
    { "qemu-2cluster-EP", 2u, { E, P }, { 4u, 6u } },
    { "qemu-1cpu-E", 1u, { E }, { 1u } },
    { "permuted-PEM", 3u, { P, E, M }, { 2u, 4u, 4u } },
    { "two-M-islands-EMPM", 4u, { E, M, P, M }, { 4u, 2u, 2u, 2u } },
    { "two-E-EEMP", 4u, { E, E, M, P }, { 2u, 2u, 4u, 2u } },
    { "max8", 8u, { E, E, M, M, P, P, M, E }, { 1, 1, 1, 1, 1, 1, 1, 1 } },
};

static void test_xnu_verify_all_topologies(void)
{
    for (size_t t = 0; t < sizeof(k_topos) / sizeof(k_topos[0]); ++t) {
        uint32_t m_islands = 0;
        for (uint32_t i = 0; i < k_topos[t].n; ++i) m_islands += (k_topos[t].types[i] == M);
        for (uint32_t pol = 0; pol <= VIOLIN_X925_POLICY_MAX; ++pol) {
            /* Legacy uniform policy 0 + XNU's BG M->M no_spill is only transitive with <= 1 M island
             * (violin has exactly one M pset); policies 1/2/3 are verified on every topology. */
            if (pol == VIOLIN_X925_POLICY_A_UNIFORM && m_islands > 1u) continue;
            matrix_t m;
            bool built = build_matrix(&m, pol, k_topos[t].n, k_topos[t].types, k_topos[t].ncpu);
            CHECK(built);
            uint32_t s = violin_x925_verify_strictness(m.npsets, mat_get, &m);
            uint32_t tr = violin_x925_verify_transitive(m.npsets, mat_get, &m);
            uint32_t iso = violin_x925_verify_isolation(pol, m.npsets, m.types, m.pref, mat_get, &m);
            if (s || tr || iso) {
                fprintf(stderr, "topo=%s pol=%u strict=%u trans=%u iso=%u\n", k_topos[t].name, pol, s, tr, iso);
            }
            CHECK(s == 0u);
            CHECK(tr == 0u);
            CHECK(iso == 0u);
        }
    }
}

/* Fault injection: the ported verifier must catch each class of violation. */
static void test_verifier_negative(void)
{
    static const uint8_t t[] = { E, M, P };
    static const uint8_t c[] = { 4u, 4u, 2u };
    matrix_t m;

    /* 1. strictness: DF allows M->P but IN (higher QoS) does not */
    CHECK(build_matrix(&m, VIOLIN_X925_POLICY_X925, 3u, t, c));
    m.e[1][2][VIOLIN_X925_BUCKET_IN].migration_allowed = 0u;
    CHECK(violin_x925_verify_strictness(3u, mat_get, &m) >= 1u);

    /* 2. strictness via steal: UT steal allowed on E->P while DF is not */
    CHECK(build_matrix(&m, VIOLIN_X925_POLICY_X925, 3u, t, c));
    m.e[0][2][VIOLIN_X925_BUCKET_UT].steal_allowed = 1u;
    CHECK(violin_x925_verify_strictness(3u, mat_get, &m) >= 1u);
    CHECK(violin_x925_verify_isolation(VIOLIN_X925_POLICY_X925, 3u, m.types, m.pref, mat_get, &m) >= 1u);

    /* 3. transitivity: P->M->E allowed but direct P->E forbidden */
    CHECK(build_matrix(&m, VIOLIN_X925_POLICY_X925, 3u, t, c));
    for (uint32_t b = 0; b < NB; ++b) m.e[2][0][b].migration_allowed = 0u, m.e[2][0][b].steal_allowed = 0u;
    CHECK(violin_x925_verify_transitive(3u, mat_get, &m) >= 1u);

    /* 4. transitivity: migration allowed but steal disallowed on the direct edge */
    CHECK(build_matrix(&m, VIOLIN_X925_POLICY_X925, 3u, t, c));
    m.e[1][0][VIOLIN_X925_BUCKET_FG].steal_allowed = 0u;
    CHECK(violin_x925_verify_transitive(3u, mat_get, &m) >= 1u);

    /* 5. transitivity: E->M migration at DF (where M->P is allowed) => E->P must be allowed (it is not) */
    CHECK(build_matrix(&m, VIOLIN_X925_POLICY_X925, 3u, t, c));
    m.e[0][1][VIOLIN_X925_BUCKET_DF].migration_allowed = 1u;
    CHECK(violin_x925_verify_transitive(3u, mat_get, &m) >= 1u);
    /* ...whereas at UT (M->P forbidden) the same E->M migration stays transitive */
    CHECK(build_matrix(&m, VIOLIN_X925_POLICY_X925, 3u, t, c));
    m.e[0][1][VIOLIN_X925_BUCKET_UT].migration_allowed = 1u;
    CHECK(violin_x925_verify_transitive(3u, mat_get, &m) == 0u);

    /* 6. isolation: BG preferred on P */
    CHECK(build_matrix(&m, VIOLIN_X925_POLICY_X925, 3u, t, c));
    m.pref[VIOLIN_X925_BUCKET_BG] = 2u;
    CHECK(violin_x925_verify_isolation(VIOLIN_X925_POLICY_X925, 3u, m.types, m.pref, mat_get, &m) == 1u);
    /* 7. isolation: policy 3 DF not preferred on P (i.e. a 2A-style DF->M) */
    CHECK(build_matrix(&m, VIOLIN_X925_POLICY_X925, 3u, t, c));
    m.pref[VIOLIN_X925_BUCKET_DF] = 1u;
    CHECK(violin_x925_verify_isolation(VIOLIN_X925_POLICY_X925, 3u, m.types, m.pref, mat_get, &m) == 1u);
    /* 8. isolation: invalid preferred id */
    m.pref[VIOLIN_X925_BUCKET_DF] = 9u;
    CHECK(violin_x925_verify_isolation(VIOLIN_X925_POLICY_X925, 3u, m.types, m.pref, mat_get, &m) == 1u);

    /* 9. bad arguments fail closed */
    CHECK(violin_x925_verify_strictness(3u, NULL, &m) == 1u);
    CHECK(violin_x925_verify_transitive(9u, mat_get, &m) == 1u);
    CHECK(violin_x925_verify_isolation(3u, 3u, NULL, m.pref, mat_get, &m) == 1u);
    /* getter failure counts as violation */
    CHECK(violin_x925_verify_strictness(4u, mat_get, &m) >= 1u);
    CHECK(violin_x925_verify_transitive(4u, mat_get, &m) >= 1u);
}

/* ----------------------------------------------------------------------------- */
/* Edge placement / steal model (sched_edge_migrate_edges_evaluate + steal silos) */
/* ----------------------------------------------------------------------------- */
#define EXEC_US 100u

typedef struct {
    matrix_t m;
    uint32_t depth[VIOLIN_X925_MAX_PSETS][NB]; /* cumulative runnable+running at bucket <= b */
    uint32_t placed[VIOLIN_X925_MAX_PSETS];
} sim_t;

static uint32_t sim_load(const sim_t *s, uint32_t p, uint32_t b)
{
    return (s->depth[p][b] / s->m.ncpu[p]) * EXEC_US;
}

static uint32_t sim_choose(const sim_t *s, uint32_t b)
{
    const uint32_t pref = s->m.pref[b];
    const uint32_t pl = sim_load(s, pref, b);
    if (pl == 0u) {
        return pref;
    }
    /* spill order: by migration weight (disallowed = UINT32_MAX), then pset id; native first */
    uint32_t order[VIOLIN_X925_MAX_PSETS];
    uint32_t n = 0;
    for (uint32_t d = 0; d < s->m.npsets; ++d) if (d != pref) order[n++] = d;
    for (uint32_t i = 0; i < n; ++i) for (uint32_t j = i + 1; j < n; ++j) {
        const violin_x925_edge_t *a = &s->m.e[pref][order[i]][b], *c = &s->m.e[pref][order[j]][b];
        uint32_t wa = a->migration_allowed ? a->migration_weight : 0xFFFFFFFFu;
        uint32_t wc = c->migration_allowed ? c->migration_weight : 0xFFFFFFFFu;
        if (wc < wa || (wc == wa && order[j] < order[i])) { uint32_t tmp = order[i]; order[i] = order[j]; order[j] = tmp; }
    }
    uint32_t selected = pref, max_delta = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t d = order[i];
            const bool native = (s->m.types[d] == s->m.types[pref]);
            if ((pass == 0) != native) continue;
            const violin_x925_edge_t *e = &s->m.e[pref][d][b];
            if (!e->migration_allowed) continue;
            const uint32_t dl = sim_load(s, d, b);
            const bool crosses_island = native && e->migration_weight > 0u;
            if (dl == 0u && !crosses_island) return d;
            if (dl > pl) continue;
            const uint32_t delta = pl - dl;
            if (delta < e->migration_weight) continue;
            if (delta < max_delta) continue;
            if (delta == max_delta) {
                bool sel_h = (s->m.types[selected] == s->m.types[pref]);
                bool cand_h = native;
                if (sel_h || !cand_h) continue;
            }
            max_delta = delta;
            selected = d;
        }
    }
    return selected;
}

static uint32_t sim_place(sim_t *s, uint32_t b)
{
    uint32_t p = sim_choose(s, b);
    for (uint32_t k = b; k < NB; ++k) s->depth[p][k]++;
    s->placed[p]++;
    return p;
}

/* XNU steal: idle pset may take a queued thread of silo `pref` iff same pset or silo->idle steal_allowed. */
static bool sim_can_steal(const matrix_t *m, uint32_t silo, uint32_t idle, uint32_t b)
{
    return (silo == idle) || m->e[silo][idle][b].steal_allowed;
}

static void sim_init(sim_t *s, uint32_t policy)
{
    static const uint8_t t[] = { E, M, P };
    static const uint8_t c[] = { 4u, 4u, 2u };
    memset(s, 0, sizeof(*s));
    CHECK(build_matrix(&s->m, policy, 3u, t, c));
}

static void test_routing_model(void)
{
    sim_t s;
    const uint32_t PE = 0u, PM = 1u, PP = 2u;

    /* ROOT CAUSE (wave3.0h, effective policy 1 = Path 2A): 1T default-QoS (DF) & IN land on A725H */
    sim_init(&s, VIOLIN_X925_POLICY_B_2A);
    CHECK(sim_place(&s, VIOLIN_X925_BUCKET_DF) == PM);
    sim_init(&s, VIOLIN_X925_POLICY_B_2A);
    CHECK(sim_place(&s, VIOLIN_X925_BUCKET_IN) == PM);
    /* ...and an idle X925 can NEVER steal them back (M->P steal = 0) */
    CHECK(!sim_can_steal(&s.m, PM, PP, VIOLIN_X925_BUCKET_DF));
    CHECK(!sim_can_steal(&s.m, PM, PP, VIOLIN_X925_BUCKET_IN));
    /* policy 0 (uniform) puts everything on boot pset E */
    sim_init(&s, VIOLIN_X925_POLICY_A_UNIFORM);
    CHECK(sim_place(&s, VIOLIN_X925_BUCKET_DF) == PE);

    /* FIX (policy 3): every compute bucket 1T lands on X925, UT/BG on E */
    for (uint32_t b = 0; b < NB; ++b) {
        sim_init(&s, VIOLIN_X925_POLICY_X925);
        CHECK(sim_place(&s, b) == ((b <= VIOLIN_X925_BUCKET_DF) ? PP : PE));
    }
    /* idle X925 reclaims P-preferred threads queued on M or E (same-silo steal) */
    sim_init(&s, VIOLIN_X925_POLICY_X925);
    CHECK(sim_can_steal(&s.m, PP, PP, VIOLIN_X925_BUCKET_DF));
    /* idle X925 never steals UT/BG (E->P steal 0); idle A725H may drain E backlog */
    CHECK(!sim_can_steal(&s.m, PE, PP, VIOLIN_X925_BUCKET_UT));
    CHECK(!sim_can_steal(&s.m, PE, PP, VIOLIN_X925_BUCKET_BG));
    CHECK(sim_can_steal(&s.m, PE, PM, VIOLIN_X925_BUCKET_UT));

    /* 2T -> both X925; 3T..6T -> A725H; 7T..10T -> E: saturate all 10 cores */
    sim_init(&s, VIOLIN_X925_POLICY_X925);
    uint32_t got[10];
    for (int i = 0; i < 10; ++i) got[i] = sim_place(&s, VIOLIN_X925_BUCKET_DF);
    CHECK(got[0] == PP && got[1] == PP);
    for (int i = 2; i < 6; ++i) CHECK(got[i] == PM);
    for (int i = 6; i < 10; ++i) CHECK(got[i] == PE);
    CHECK(s.placed[PP] == 2u && s.placed[PM] == 4u && s.placed[PE] == 4u);

    /* Mixed: 8 UT daemons saturate E (and beyond) but NEVER spill to X925 */
    sim_init(&s, VIOLIN_X925_POLICY_X925);
    for (int i = 0; i < 8; ++i) CHECK(sim_place(&s, VIOLIN_X925_BUCKET_UT) == PE);
    for (int i = 0; i < 8; ++i) CHECK(sim_place(&s, VIOLIN_X925_BUCKET_BG) == PE);
    CHECK(s.placed[PP] == 0u);
    /* ... and a foreground 1T still gets X925 immediately */
    CHECK(sim_place(&s, VIOLIN_X925_BUCKET_FG) == PP);

    /* FIXPRI (RT/audio) + FG + DF compete: two X925 then overflow to A725H */
    sim_init(&s, VIOLIN_X925_POLICY_X925);
    CHECK(sim_place(&s, VIOLIN_X925_BUCKET_FIXPRI) == PP);
    CHECK(sim_place(&s, VIOLIN_X925_BUCKET_FG) == PP);
    CHECK(sim_place(&s, VIOLIN_X925_BUCKET_DF) == PM);

    /* Policy 2 (2B) unchanged: DF -> M, FIXPRI -> P */
    sim_init(&s, VIOLIN_X925_POLICY_BP_2B);
    CHECK(sim_place(&s, VIOLIN_X925_BUCKET_DF) == PM);
    CHECK(sim_place(&s, VIOLIN_X925_BUCKET_FIXPRI) == PP);
}

static const char *k_bucket_names[NB] = { "FIXPRI", "FG", "IN", "DF", "UT", "BG" };
static const char *k_type_names[3] = { "E", "P", "M" };

/* Emit the effective (post-PERF_ISLANDS) violin E=0/M=1/P=2 matrix for every policy as JSON. */
static int dump_matrix(void)
{
    static const uint8_t t[] = { E, M, P };
    static const uint8_t c[] = { 4u, 4u, 2u };
    printf("{\n  \"topology\": {\"pset0\": \"E cpu0-3\", \"pset1\": \"M cpu4-7\", \"pset2\": \"P cpu8-9 (X925)\"},\n");
    printf("  \"edge_format\": \"migration_allowed/steal_allowed/weight (after XNU PERF_ISLANDS P->M -= pset_id)\",\n");
    printf("  \"policies\": {\n");
    for (uint32_t pol = 0; pol <= VIOLIN_X925_POLICY_MAX; ++pol) {
        matrix_t m;
        if (!build_matrix(&m, pol, 3u, t, c)) return 1;
        printf("    \"%u\": {\n      \"preferred\": {", pol);
        for (uint32_t b = 0; b < NB; ++b) {
            printf("%s\"%s\": \"%s\"", b ? ", " : "", k_bucket_names[b], k_type_names[m.types[m.pref[b]]]);
        }
        printf("},\n      \"edges\": {\n");
        bool first = true;
        for (uint32_t s = 0; s < 3u; ++s) for (uint32_t d = 0; d < 3u; ++d) {
            if (s == d) continue;
            printf("%s        \"%s>%s\": {", first ? "" : ",\n", k_type_names[t[s]], k_type_names[t[d]]);
            first = false;
            for (uint32_t b = 0; b < NB; ++b) {
                const violin_x925_edge_t *e = &m.e[s][d][b];
                printf("%s\"%s\": \"%u/%u/%u\"", b ? ", " : "", k_bucket_names[b],
                       e->migration_allowed, e->steal_allowed, e->migration_weight);
            }
            printf("}");
        }
        printf("\n      },\n      \"verify\": {\"strict\": %u, \"trans\": %u, \"iso\": %u}\n    }%s\n",
               violin_x925_verify_strictness(3u, mat_get, &m), violin_x925_verify_transitive(3u, mat_get, &m),
               violin_x925_verify_isolation(pol, 3u, m.types, m.pref, mat_get, &m),
               pol < VIOLIN_X925_POLICY_MAX ? "," : "");
    }
    printf("  }\n}\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--dump-matrix") == 0) {
        return dump_matrix();
    }
    test_resolution();
    test_constants_match_legacy();
    test_legacy_equivalence();
    test_policy3_matrix();
    test_xnu_verify_all_topologies();
    test_verifier_negative();
    test_routing_model();
    if (g_fail != 0u) {
        printf("X925_CORE_TDD FAIL checks=%u failures=%u\n", g_checks, g_fail);
        return 1;
    }
    printf("X925_CORE_TDD PASS checks=%u failures=0\n", g_checks);
    return 0;
}
