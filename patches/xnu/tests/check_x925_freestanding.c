// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * check_x925_freestanding.c — aarch64 freestanding build of ViolinSchedX925Core.h
 *   aarch64-linux-gnu-gcc -std=c11 -O2 -ffreestanding -nostdlib -mgeneral-regs-only
 *                         -fstack-usage -Wall -Wextra -Werror -c
 * Gates: every frame < 2048 B (.su), 0 FP/SIMD instructions, 0 `dc ivac`.
 */
#include "ViolinSchedX925Core.h"

typedef struct {
    uint32_t n;
    violin_x925_edge_t e[3][3][VIOLIN_X925_BUCKET_MAX];
} x925_fs_mat_t;

static bool x925_fs_get(void *ctx, uint32_t s, uint32_t d, uint32_t b, violin_x925_edge_t *out)
{
    const x925_fs_mat_t *m = (const x925_fs_mat_t *)ctx;
    if (m == (const x925_fs_mat_t *)0 || s >= m->n || d >= m->n || b >= VIOLIN_X925_BUCKET_MAX) {
        return false;
    }
    *out = m->e[s][d][b];
    return true;
}

uint32_t x925_fs_resolve(uint32_t has_pol, uint32_t raw_pol, uint32_t has_1t, uint32_t raw_1t);
uint32_t x925_fs_resolve(uint32_t has_pol, uint32_t raw_pol, uint32_t has_1t, uint32_t raw_1t)
{
    const uint32_t req = violin_x925_sanitize_requested(has_pol != 0u, raw_pol, 0u);
    const uint32_t one = violin_x925_sanitize_1t(has_1t != 0u, raw_1t);
    return violin_x925_effective_policy(req, one) | (violin_x925_phys_cluster_id(raw_pol & 3u) << 8);
}

uint32_t x925_fs_verify(uint32_t policy);
uint32_t x925_fs_verify(uint32_t policy)
{
    static const uint8_t types[3] = { VIOLIN_X925_PSET_E, VIOLIN_X925_PSET_M, VIOLIN_X925_PSET_P };
    x925_fs_mat_t m;
    m.n = 3u;
    uint8_t pref[VIOLIN_X925_BUCKET_MAX];
    for (uint32_t b = 0u; b < VIOLIN_X925_BUCKET_MAX; ++b) {
        pref[b] = violin_x925_preferred_pset(policy, b, 0u, 0u, 1u, 2u);
        for (uint32_t s = 0u; s < 3u; ++s) {
            for (uint32_t d = 0u; d < 3u; ++d) {
                violin_x925_edge_t e = { 0u, 0u, 0u };
                if (s != d) {
                    if (!violin_x925_edge_entry(policy, b, types[s], types[d], d, &e) ||
                        !violin_x925_perf_islands_adjust(types[s], types[d], d, b, &e)) {
                        return 0xFFFFFFFFu;
                    }
                }
                m.e[s][d][b] = e;
            }
        }
    }
    return violin_x925_verify_strictness(3u, x925_fs_get, &m) +
           violin_x925_verify_transitive(3u, x925_fs_get, &m) +
           violin_x925_verify_isolation(policy, 3u, types, pref, x925_fs_get, &m);
}
