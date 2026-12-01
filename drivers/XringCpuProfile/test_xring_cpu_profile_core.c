// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "XringCpuProfileCore.h"

#include <assert.h>
#include <stdio.h>

typedef struct {
    xring_cpu_smc_res_t table[XRING_CPU_CLUSTER_MAX];
    uint32_t calls;
    uint64_t last_fid;
} mock_smc_ctx_t;

static void mock_smc(void *ctx, uint64_t fid, uint64_t arg1, xring_cpu_smc_res_t *out)
{
    mock_smc_ctx_t *m = (mock_smc_ctx_t *)ctx;
    m->calls++;
    m->last_fid = fid;
    assert(fid == XRING_FID_BL31_CPU_PROFILE_GET);
    if (arg1 < XRING_CPU_CLUSTER_MAX) {
        *out = m->table[arg1];
    } else {
        out->a0 = 1ULL;
    }
}

static void test_valid_five_domains(void)
{
    mock_smc_ctx_t m = {
        .table = {
            { 0ULL, 1804800ULL, 760ULL, 800ULL },
            { 0ULL, 1900800ULL, 780ULL, 800ULL },
            { 0ULL, 3043200ULL, 920ULL, 950ULL },
            { 0ULL, 3897600ULL, 1050ULL, 1050ULL },
            { 0ULL, 2400000ULL, 820ULL, 0ULL },
        },
        .calls = 0u,
        .last_fid = 0ULL,
    };
    xring_cpu_profile_snapshot_t snap;
    uint32_t ok = xring_cpu_profile_sample_all(mock_smc, &m, &snap);
    assert(ok == 5u);
    assert(m.calls == 5u);
    assert(m.last_fid == 0xC3002400ULL);
    assert(snap.valid_mask == 0x1Fu);
    assert(snap.clusters[0].freq_mhz == 1805u && snap.clusters[0].logic_volt_mv == 760u);
    assert(snap.clusters[2].freq_mhz == 3043u && snap.clusters[2].logic_volt_mv == 920u);
    assert(snap.clusters[3].freq_mhz == 3898u && snap.clusters[3].logic_volt_mv == 1050u);
    assert(snap.clusters[4].freq_mhz == 2400u && snap.clusters[4].mem_volt_mv == 0u);
}

static void test_partial_and_error_handling(void)
{
    mock_smc_ctx_t m = {
        .table = {
            { 0ULL, 1228800ULL, 700ULL, 700ULL },
            { 1ULL, 1800000ULL, 800ULL, 800ULL },   /* SMC error */
            { 0ULL, 50000ULL,   800ULL, 800ULL },   /* too low (<100 MHz) */
            { 0ULL, 3897600ULL, 2000ULL, 800ULL },  /* implausible voltage */
            { 0ULL, 2100000ULL, 850ULL, 850ULL },
        },
        .calls = 0u,
        .last_fid = 0ULL,
    };
    xring_cpu_profile_snapshot_t snap;
    uint32_t ok = xring_cpu_profile_sample_all(mock_smc, &m, &snap);
    assert(ok == 2u);
    assert(snap.valid_mask == ((1u << 0) | (1u << 4)));
    assert(snap.clusters[0].valid && snap.clusters[0].freq_mhz == 1229u);
    assert(!snap.clusters[1].valid && snap.clusters[1].freq_mhz == 0u);
    assert(!snap.clusters[2].valid);
    assert(!snap.clusters[3].valid);
    assert(snap.clusters[4].valid && snap.clusters[4].freq_mhz == 2100u);
}

static void test_null_guards(void)
{
    xring_cpu_profile_snapshot_t snap;
    assert(xring_cpu_profile_sample_all(NULL, NULL, &snap) == 0u);
    assert(xring_cpu_profile_sample_all(mock_smc, NULL, NULL) == 0u);
    assert(!xring_cpu_profile_decode_res(NULL, NULL));
}

int main(void)
{
    test_valid_five_domains();
    test_partial_and_error_handling();
    test_null_guards();
    printf("test_xring_cpu_profile_core: PASS (3/3 suites)\n");
    return 0;
}
