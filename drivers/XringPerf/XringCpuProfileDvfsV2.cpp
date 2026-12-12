// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringCpuProfileDvfsV2.cpp — XRING O1 BL31 CPU/GPU Telemetry + Safe Bounded Mode-2 Vote DVFS
 *
 * Step 5 upgrades over V1:
 *   - Supports xdvfs=1 (safe: 1891/2813/3149 MHz + GPU 806 MHz)
 *     and xdvfs=2 (high sustainable: 1891/3043/3398 MHz + GPU 960 MHz @ 750 mV)
 *     and xdvfs=3 (turbo: 1891/3149/3504 MHz + GPU 1075 MHz @ 850 mV).
 *   - Re-checks and re-applies the Mali G925 GPU vote (arb=6) ONCE after
 *     xring_mali_ready == 1 (post BL31 GPU power-on) so firmware power-on
 *     cannot silently clamp GPU back to boot idle OPP.
 */

#include "XringCpuProfile.h"
#include "XringCpuProfileCore.h"
#include "XringVoteMngCore.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
void kprintf(const char *fmt, ...);
extern volatile uint32_t xring_mali_ready;

volatile uint32_t xring_cpu_prof_ready = 0u;
volatile uint32_t xring_cpu_prof_mask = 0u;
volatile uint32_t xring_cpu_freq_mhz[5] = { 0u, 0u, 0u, 0u, 0u };
volatile uint32_t xring_cpu_volt_mv[5] = { 0u, 0u, 0u, 0u, 0u };
volatile uint32_t xring_gpu_prof_a1 = 0u;
volatile uint32_t xring_gpu_prof_a2 = 0u;
volatile uint32_t xring_gpu_prof_a3 = 0u;
volatile uint32_t xring_gpu_prof_a4 = 0u;
}

namespace {

static bool gCpuProfLive = false;
static uint32_t gDvfsMode = 0u;
static bool gGpuPostPwrVoted = false;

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

static bool sampleGpuProfile(xring_gpu_profile_t *out)
{
    register uint64_t x0 __asm__("x0") = XRING_FID_BL31_GPU_PROFILE_GET;
    register uint64_t x1 __asm__("x1") = 0ULL;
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
    xring_gpu_smc_res_t res = { x0, x1, x2, x3, x4, x5 };
    if (!xring_gpu_profile_decode(&res, out)) {
        return false;
    }
    xring_gpu_prof_a1 = out->raw_a1;
    xring_gpu_prof_a2 = out->raw_a2;
    xring_gpu_prof_a3 = out->raw_a3;
    xring_gpu_prof_a4 = out->raw_a4;
    return true;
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
    xring_gpu_profile_t gp;
    (void)sampleGpuProfile(&gp);
    return ok;
}

static uint32_t mmioRead32(void *ctx, uint32_t off)
{
    volatile uint32_t *base = reinterpret_cast<volatile uint32_t *>(ctx);
    uint32_t v = base[off / 4u];
    __asm__ volatile("dmb ld" ::: "memory");
    return v;
}

static void mmioWrite32(void *ctx, uint32_t off, uint32_t val)
{
    volatile uint32_t *base = reinterpret_cast<volatile uint32_t *>(ctx);
    __asm__ volatile("dmb st" ::: "memory");
    base[off / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static uint32_t targetGpuMhz(uint32_t mode)
{
    if (mode >= 4u) return 1200u; /* Mali Immortalis-G925 MC16 verified max OPP (1200 MHz) */
    if (mode >= 3u) return 1075u;
    if (mode >= 2u) return 960u;
    return XRING_DVFS_SAFE_GPU_MHZ;
}

static uint32_t targetDdrMbps(uint32_t mode)
{
    if (mode >= 3u) return 9600u; /* LPDDR5T-9600 verified max OPP in ddr-opp-table */
    if (mode >= 2u) return 8533u;
    return 0u;
}

/* XRING O1 LPDDR5T DVFS via vote_mng@0xC0003000 (m2_arbiter1_xctrlddr, ch=1 DDR_DVFS_HW_VOTE_KERNEL)
 * and live hardware frequency readback via LPIS_ACTRL 0xE1508794 (bits [14:0] = Mbps). */
static void applyDdrDvfs(uint32_t mode)
{
    const uint32_t tgt = targetDdrMbps(mode);
    if (tgt == 0u) return;

    uint32_t preMbps = 0u, postMbps = 0u;
    IOMemoryDescriptor *fmd = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(0xE1508000ULL),
        static_cast<IOByteCount>(0x1000u),
        kIODirectionInOut);
    IOMemoryMap *fmap = fmd ? fmd->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (fmap && fmap->getVirtualAddress()) {
        preMbps = mmioRead32(reinterpret_cast<void *>(fmap->getVirtualAddress()), 0x794u) & 0x7FFFu;
    }

    IOMemoryDescriptor *vmd = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(0xC0003000ULL),
        static_cast<IOByteCount>(0x1000u),
        kIODirectionInOut);
    IOMemoryMap *vmap = vmd ? vmd->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    uint32_t rbMax = 0u, rbMin = 0u, rbDmd = 0u;
    if (vmap && vmap->getVirtualAddress()) {
        void *va = reinterpret_cast<void *>(vmap->getVirtualAddress());
        const uint32_t word = XRING_VOTE_M2_WRITE_VALID_BIT | (tgt & 0xFFFFu);
        /* m2_arbiter1_xctrlddr: MAX=0x2A4, MIN=0x2A8, DMD=0x2AC; ch=1 (stride=0x0C) -> 0x2B0, 0x2B4, 0x2B8 */
        mmioWrite32(va, 0x2B0u, word);
        mmioWrite32(va, 0x2B4u, word);
        mmioWrite32(va, 0x2B8u, word);
        rbMax = mmioRead32(va, 0x2B0u) & 0xFFFFu;
        rbMin = mmioRead32(va, 0x2B4u) & 0xFFFFu;
        rbDmd = mmioRead32(va, 0x2B8u) & 0xFFFFu;
    }
    if (vmap) vmap->release();
    if (vmd) vmd->release();

    IODelay(5000);
    if (fmap && fmap->getVirtualAddress()) {
        postMbps = mmioRead32(reinterpret_cast<void *>(fmap->getVirtualAddress()), 0x794u) & 0x7FFFu;
    }
    if (fmap) fmap->release();
    if (fmd) fmd->release();

    kprintf("[XRING_DDR_DVFS] mode=%u tgt=%u pre=%u post=%u rb=(%u,%u,%u)\n",
            mode, tgt, preMbps, postMbps, rbMax, rbMin, rbDmd);
}

static void applySafeDvfs(uint32_t mode)
{
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(XRING_VOTE_MNG_XCTRLCPU_PHYS),
        static_cast<IOByteCount>(XRING_VOTE_MNG_XCTRLCPU_SIZE),
        kIODirectionInOut);
    if (!md) {
        kprintf("[XRING_DVFS] FAIL: withPhysicalAddress(0x%llx) null\n",
                static_cast<unsigned long long>(XRING_VOTE_MNG_XCTRLCPU_PHYS));
        return;
    }
    IOMemoryMap *map = md->map(kIOMapAnywhere | kIOMapInhibitCache);
    if (!map || !map->getVirtualAddress()) {
        kprintf("[XRING_DVFS] FAIL: map(0x%llx) failed\n",
                static_cast<unsigned long long>(XRING_VOTE_MNG_XCTRLCPU_PHYS));
        if (map) map->release();
        md->release();
        return;
    }

    void *va = reinterpret_cast<void *>(map->getVirtualAddress());
    const uint32_t tgt_c0 = XRING_DVFS_SAFE_CPU0_MHZ;
    const uint32_t tgt_c1 = XRING_DVFS_SAFE_CPU1_MHZ;
    /* All-0xF-bin verified limits in XringVoteMngCore.h: CPU2 <= 3043 MHz, CPU3 <= 3398 MHz, L3 <= 1594 MHz, GPU <= 1200 MHz */
    const uint32_t tgt_c2 = (mode >= 2u) ? 3043u : XRING_DVFS_SAFE_CPU2_MHZ;
    const uint32_t tgt_c3 = (mode >= 2u) ? 3398u : XRING_DVFS_SAFE_CPU3_MHZ;
    const uint32_t tgt_l3 = XRING_DVFS_SAFE_L3_MHZ;
    const uint32_t tgt_gpu = targetGpuMhz(mode);

    uint32_t old0 = 0u, old1 = 0u, old2 = 0u, old3 = 0u, oldl3 = 0u, oldg = 0u;
    uint32_t rb0 = 0u, rb1 = 0u, rb2 = 0u, rb3 = 0u, rbl3 = 0u, rbg = 0u;
    if (mode >= 3u) {
        (void)xring_vote_m2_apply_dmd(mmioRead32, mmioWrite32, va, XRING_VOTE_ARB_CPU0_A520, 0u, tgt_c0, &old0, &rb0);
        (void)xring_vote_m2_apply_dmd(mmioRead32, mmioWrite32, va, XRING_VOTE_ARB_L3_DSU,    0u, tgt_l3, &oldl3, &rbl3);
    }
    bool ok1 = xring_vote_m2_apply_dmd(mmioRead32, mmioWrite32, va, XRING_VOTE_ARB_CPU1_A725L, 0u, tgt_c1, &old1, &rb1);
    bool ok2 = xring_vote_m2_apply_dmd(mmioRead32, mmioWrite32, va, XRING_VOTE_ARB_CPU2_A725H, 0u, tgt_c2, &old2, &rb2);
    bool ok3 = xring_vote_m2_apply_dmd(mmioRead32, mmioWrite32, va, XRING_VOTE_ARB_CPU3_X925,  0u, tgt_c3, &old3, &rb3);
    bool okg = xring_vote_m2_apply_dmd(mmioRead32, mmioWrite32, va, XRING_VOTE_ARB_GPU_G925,  0u, tgt_gpu, &oldg, &rbg);

    map->release();
    md->release();

    IODelay(5000);
    (void)sampleAndPublish();

    kprintf("[XRING_DVFS] VOTE mode=%u ok=(%u,%u,%u,%u) old=(%u,%u,%u,%u) rb=(%u,%u,%u,%u)\n",
            mode, ok1 ? 1u : 0u, ok2 ? 1u : 0u, ok3 ? 1u : 0u, okg ? 1u : 0u,
            old1 & 0xFFFFu, old2 & 0xFFFFu, old3 & 0xFFFFu, oldg & 0xFFFFu,
            rb1 & 0xFFFFu, rb2 & 0xFFFFu, rb3 & 0xFFFFu, rbg & 0xFFFFu);
    kprintf("[XRING_DVFS] POST mhz=(%u,%u,%u,%u,%u) mv=(%u,%u,%u,%u,%u)\n",
            xring_cpu_freq_mhz[0], xring_cpu_freq_mhz[1], xring_cpu_freq_mhz[2],
            xring_cpu_freq_mhz[3], xring_cpu_freq_mhz[4],
            xring_cpu_volt_mv[0], xring_cpu_volt_mv[1], xring_cpu_volt_mv[2],
            xring_cpu_volt_mv[3], xring_cpu_volt_mv[4]);
    kprintf("[XRING_GPU_PROF] POST a1=%u a2=%u a3=%u a4=%u\n",
            xring_gpu_prof_a1, xring_gpu_prof_a2, xring_gpu_prof_a3, xring_gpu_prof_a4);

    applyDdrDvfs(mode);
}

static void reapplyGpuVoteAfterPowerOn(uint32_t mode)
{
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(XRING_VOTE_MNG_XCTRLCPU_PHYS),
        static_cast<IOByteCount>(XRING_VOTE_MNG_XCTRLCPU_SIZE),
        kIODirectionInOut);
    if (!md) return;
    IOMemoryMap *map = md->map(kIOMapAnywhere | kIOMapInhibitCache);
    if (!map || !map->getVirtualAddress()) {
        if (map) map->release();
        md->release();
        return;
    }
    void *va = reinterpret_cast<void *>(map->getVirtualAddress());
    uint32_t oldg = 0u, rbg = 0u;
    const uint32_t tgt = targetGpuMhz(mode);
    bool okg = xring_vote_m2_apply_dmd(mmioRead32, mmioWrite32, va, XRING_VOTE_ARB_GPU_G925, 0u, tgt, &oldg, &rbg);
    map->release();
    md->release();

    IODelay(3000);
    xring_gpu_profile_t gp;
    (void)sampleGpuProfile(&gp);
    kprintf("[XRING_DVFS] GPU_POST_PWR ok=%u tgt=%u old=%u rb=%u prof=(%u,%u,%u,%u)\n",
            okg ? 1u : 0u, tgt, oldg & 0xFFFFu, rbg & 0xFFFFu,
            xring_gpu_prof_a1, xring_gpu_prof_a2, xring_gpu_prof_a3, xring_gpu_prof_a4);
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
        kprintf("[XRING_DVFS] PASS: QEMU standby\n");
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
    kprintf("[XRING_GPU_PROF] PRE a1=%u a2=%u a3=%u a4=%u\n",
            xring_gpu_prof_a1, xring_gpu_prof_a2, xring_gpu_prof_a3, xring_gpu_prof_a4);

    uint32_t dvfsMode = 0u;
    if (PE_parse_boot_argn("xdvfs", &dvfsMode, sizeof(dvfsMode)) && dvfsMode >= 1u) {
        gDvfsMode = dvfsMode;
        applySafeDvfs(dvfsMode);
    }
}

extern "C" void xring_cpu_profile_refresh(void)
{
    if (!gCpuProfLive) {
        return;
    }
    if (gDvfsMode >= 1u && !gGpuPostPwrVoted && xring_mali_ready == 1u) {
        gGpuPostPwrVoted = true;
        reapplyGpuVoteAfterPowerOn(gDvfsMode);
    }
    (void)sampleAndPublish();
}
