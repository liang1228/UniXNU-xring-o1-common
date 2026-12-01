// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringCpuProfile.cpp — XRING O1 Read-Only BL31 CPU Cluster Frequency & Voltage Telemetry
 *
 * Calls read-only BL31 SMC FID_BL31_CPU_PROFILE_GET (0xC3002400) for clusters 0..4
 * (2xA520, 2xA725L, 4xA725H, 2xX925, L3/DSU). Strictly zero MMIO/DVFS writes;
 * safe standby under violin_qemu=1.
 */

#include "XringCpuProfile.h"
#include "XringCpuProfileCore.h"

#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
void kprintf(const char *fmt, ...);

volatile uint32_t xring_cpu_prof_ready = 0u;
volatile uint32_t xring_cpu_prof_mask = 0u;
volatile uint32_t xring_cpu_freq_mhz[5] = { 0u, 0u, 0u, 0u, 0u };
volatile uint32_t xring_cpu_volt_mv[5] = { 0u, 0u, 0u, 0u, 0u };
}

namespace {

static bool gCpuProfLive = false;

static void smcCallCpuProfile(void *, uint64_t fid, uint64_t arg1, xring_cpu_smc_res_t *out)
{
    register uint64_t x0 __asm__("x0") = fid;
    register uint64_t x1 __asm__("x1") = arg1;
    register uint64_t x2 __asm__("x2") = 0ULL;
    register uint64_t x3 __asm__("x3") = 0ULL;
    register uint64_t x4 __asm__("x4") = 0ULL;
    register uint64_t x5 __asm__("x5") = 0ULL;
    register uint64_t x6 __asm__("x6") = 0ULL;
    register uint64_t x7 __asm__("x7") = 0ULL;
    __asm__ volatile(
        "smc #0\n"
        : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
        :
        : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory"
    );
    out->a0 = x0;
    out->a1 = x1;
    out->a2 = x2;
    out->a3 = x3;
}

static uint32_t sampleAndPublish()
{
    xring_cpu_profile_snapshot_t snap;
    uint32_t ok = xring_cpu_profile_sample_all(smcCallCpuProfile, nullptr, &snap);
    xring_cpu_prof_mask = snap.valid_mask;
    for (uint32_t i = 0u; i < XRING_CPU_CLUSTER_MAX; ++i) {
        xring_cpu_freq_mhz[i] = snap.clusters[i].freq_mhz;
        xring_cpu_volt_mv[i] = snap.clusters[i].logic_volt_mv;
    }
    return ok;
}

} // namespace

extern "C" void xring_cpu_profile_start(void)
{
    uint32_t en = 0u;
    if (!PE_parse_boot_argn("xring-cpu-prof", &en, sizeof(en)) || en != 1u) {
        return;
    }

    uint32_t isQemu = 0u;
    (void)PE_parse_boot_argn("violin_qemu", &isQemu, sizeof(isQemu));
    if (isQemu == 1u) {
        xring_cpu_prof_ready = 0u;
        kprintf("[XRING_CPU_PROF] PASS: QEMU standby\n");
        return;
    }

    uint32_t ok = sampleAndPublish();
    gCpuProfLive = (ok > 0u);
    xring_cpu_prof_ready = gCpuProfLive ? 1u : 0u;
    kprintf("[XRING_CPU_PROF] %s: mask=0x%x mhz=(%u,%u,%u,%u,%u) mv=(%u,%u,%u,%u,%u)\n",
            gCpuProfLive ? "PASS" : "SKIP",
            xring_cpu_prof_mask,
            xring_cpu_freq_mhz[0], xring_cpu_freq_mhz[1], xring_cpu_freq_mhz[2],
            xring_cpu_freq_mhz[3], xring_cpu_freq_mhz[4],
            xring_cpu_volt_mv[0], xring_cpu_volt_mv[1], xring_cpu_volt_mv[2],
            xring_cpu_volt_mv[3], xring_cpu_volt_mv[4]);
}

extern "C" void xring_cpu_profile_refresh(void)
{
    if (!gCpuProfLive) {
        return;
    }
    (void)sampleAndPublish();
}
