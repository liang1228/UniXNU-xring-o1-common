// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringVcodecHw.cpp — Clean-room XNU arm64e (RELEASE) Hardware Video Codec
 * (VENC VC9000E + VDEC VC9000D) & Media SMMUv3 (media2_smmu + media1_smmu)
 * kernel driver core for Xiaomi Pad 7S Pro (violin / O81A / XRING O1).
 *
 * Strict architectural invariants:
 *   - ZERO OSMetaClass subclasses (0 __ZTV, 0 __mod_init_func -> preserves
 *     __DATA_CONST <= 97 page budget and 0 new PAC vtables).
 *   - Default OFF (vcodec.hw=0) and QEMU bypass (violin_qemu=1): ZERO physical
 *     MMIO map/read/write and ZERO SMC/FF-A calls unless explicitly opted-in
 *     on live silicon via COM4 (`set vcodec.hw 1|2|3`) or boot-arg `vcodec-hw`.
 *   - Hard TZ/SMC red line: NEVER executes `smc #0` with x0 == 0xC3000C00.
 *   - Media1 live display protection: VDEC never votes `media1_subsys (0x08)`
 *     OFF (`preserve_media1_display = true` invariant).
 *   - ARMv8 non-coherent SMMU (`COHACC=0`) maintenance strictly uses `dc cvac`
 *     and `dc civac` + `dsb ish` (never EL1-trapping invalidate-only ops).
 */

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "XringMediaSmmuCore.h"
#include "XringVcodecCore.h"

extern "C" {
void kprintf(const char *fmt, ...);
}

/* ============================================================================
 * Exported Plugin Globals (violin-driver-plugin-v1 Contract)
 * ============================================================================ */

extern "C" {
volatile uint32_t violin_knob_vcodec_hw = 0u;
volatile uint32_t xring_vcodec_selftest_ok = 0u;

int xring_vcodec_boot_init(void);
int xring_vcodec_selftest(uint32_t *passed_out);
int xring_vcodec_apply_runtime_knob(void);
size_t xring_vcodec_format_diag(char *out, size_t cap);
int xring_vcodec_vt_hw_ready(void);
int xring_vcodec_vt_submit_surface_frame(uint64_t y_pa,
                                         uint64_t uv_pa,
                                         uint32_t width,
                                         uint32_t height,
                                         uint32_t codec_fourcc,
                                         uint32_t *out_cmdbuf_id);
void xring_vcodec_get_hw_stats(uint32_t *out_mode,
                               uint32_t *out_hw_ready,
                               uint32_t *out_jobs_submitted,
                               uint32_t *out_jobs_done,
                               uint32_t *out_smc_blocked);
}

namespace {

/* ============================================================================
 * Global Driver State (All POD / Zero-Initialized -> 0 __mod_init_func)
 * ============================================================================ */

static IOLock *gVcodecLock = nullptr;
static bool gBootArgsParsed = false;
static struct XringVcodecPolicy gPolicy;
static uint32_t gActiveMode = 0u;
static uint32_t gIsQemu = 0u;
static uint32_t gHwMmioTouches = 0u;
static uint32_t gSmcC00Blocked = 0u;
static uint32_t gRealCacheCleanOps = 0u;
static uint32_t gRealCacheInvalOps = 0u;
static bool gPreflightOk = false;
static bool gVencProbeOk = false;
static bool gHwBridgeReady = false;
static uint32_t gLastIdr0 = 0u;
static uint32_t gLastIdr5 = 0u;
static uint32_t gLastVcmdId = 0u;
static uint32_t gLastVceId = 0u;
static uint32_t gHwJobsSubmitted = 0u;
static uint32_t gHwJobsCompleted = 0u;
static bool gHwDmaLoopbackOk = false;
static uint32_t gLastFailStage = 0u;
static int32_t gLastFailRc = 0;
static uint32_t gLastSmmuCr0 = 0u;
static uint32_t gLastSmmuCons = 0u;
static uint32_t gLastSmmuGerr = 0u;
static uint32_t gLastVoteAck = 0u;
static uint32_t gLastVoteMsg2 = 0u;
static uint32_t gLastM2Rst1 = 0u;
static uint32_t gLastM2ClkSt2 = 0u;
static uint32_t gLastM2ClkSt5 = 0u;
static uint32_t gLastVcdId = 0u;
static uint32_t gLastVcdBuildId = 0u;
static uint32_t gLastVdecDmaMode = 0u; /* 0=none, 1=stage1, 2=bypass */

constexpr uint32_t kMedia2SmmuMapSize = static_cast<uint32_t>(XRING_MSMMU_MEDIA2_SIZE);
constexpr uint32_t kMedia1SmmuMapSize = static_cast<uint32_t>(XRING_MSMMU_MEDIA1_SIZE);
static_assert(kMedia2SmmuMapSize == 0x20000u, "media2_smmu must cover 128 KiB (Page 0 + Page 1)");
static_assert(kMedia1SmmuMapSize == 0x20000u, "media1_smmu must cover 128 KiB (Page 0 + Page 1)");
static_assert(XRING_MSMMU_REG_EVTQ_PROD + 4u <= kMedia2SmmuMapSize, "EVTQ_PROD must fit inside media2_smmu map");
static_assert(XRING_MSMMU_REG_EVTQ_CONS + 4u <= kMedia2SmmuMapSize, "EVTQ_CONS must fit inside media2_smmu map");

static IOLock *ensureVcodecLock(void)
{
    IOLock *lk = __atomic_load_n(&gVcodecLock, __ATOMIC_ACQUIRE);
    if (lk) {
        return lk;
    }
    IOLock *created = IOLockAlloc();
    if (!created) {
        return __atomic_load_n(&gVcodecLock, __ATOMIC_ACQUIRE);
    }
    IOLock *expected = nullptr;
    if (__atomic_compare_exchange_n(&gVcodecLock, &expected, created, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return created;
    }
    IOLockFree(created);
    return expected;
}

static void ensureBootArgsParsedLocked(void)
{
    if (!gBootArgsParsed) {
        uint32_t argQemu = 0u;
        (void)PE_parse_boot_argn("violin_qemu", &argQemu, sizeof(argQemu));
        gIsQemu = (argQemu != 0u) ? 1u : 0u;
        gBootArgsParsed = true;
    }
}

/* ============================================================================
 * Low-Level ARM64 Guarded SMC, COHACC=0 Cache Maintenance, and MMIO Helpers
 * ============================================================================ */

static void xnuVcodecSmcCall(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                             uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                             uint64_t out[8], void *)
{
    /* Hard EL1 safety red line: NEVER execute smc #0 with 0xC3000C00 */
    if (xring_vcodec_smc_is_forbidden(a0)) {
        __atomic_add_fetch(&gSmcC00Blocked, 1u, __ATOMIC_RELAXED);
        memset(out, 0, sizeof(uint64_t) * 8u);
        out[0] = ~0ULL;
        return;
    }
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    register uint64_t x4 __asm__("x4") = a4;
    register uint64_t x5 __asm__("x5") = a5;
    register uint64_t x6 __asm__("x6") = a6;
    register uint64_t x7 __asm__("x7") = a7;
    __asm__ volatile(
        "smc #0"
        : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
          "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
        :
        : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    out[0] = x0; out[1] = x1; out[2] = x2; out[3] = x3;
    out[4] = x4; out[5] = x5; out[6] = x6; out[7] = x7;
}

/* Real ARMv8 COHACC=0 cache maintenance (64-byte line; strictly dc cvac / dc civac
 * with full-system dsb sy barriers so writes reach PoC/DRAM before non-coherent SMMU
 * or VCMD MMIO doorbells — matching live-working XringMaliCsf & XringDwc3). */
static void arm64CacheCleanPoC(void *, const void *va, size_t len)
{
    if (!va || len == 0u) return;
    uintptr_t start = reinterpret_cast<uintptr_t>(va) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = (reinterpret_cast<uintptr_t>(va) + len + 63u) & ~static_cast<uintptr_t>(63u);
    __asm__ volatile("dsb sy" ::: "memory");
    for (uintptr_t addr = start; addr < end; addr += 64u) {
        __asm__ volatile("dc cvac, %0" :: "r"(addr) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
    __atomic_add_fetch(&gRealCacheCleanOps, 1u, __ATOMIC_RELAXED);
}

static void arm64CacheInvalPoC(void *, void *va, size_t len)
{
    if (!va || len == 0u) return;
    uintptr_t start = reinterpret_cast<uintptr_t>(va) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = (reinterpret_cast<uintptr_t>(va) + len + 63u) & ~static_cast<uintptr_t>(63u);
    __asm__ volatile("dsb sy" ::: "memory");
    /* dc civac is EL1-safe on shared cachelines (clean+invalidate to PoC) */
    for (uintptr_t addr = start; addr < end; addr += 64u) {
        __asm__ volatile("dc civac, %0" :: "r"(addr) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
    __atomic_add_fetch(&gRealCacheInvalOps, 1u, __ATOMIC_RELAXED);
}

struct MmioWin {
    IOMemoryDescriptor *md;
    IOMemoryMap *map;
    volatile uint32_t *va;
    uint32_t size;
};

static bool mapMmioWin(uint64_t phys, uint32_t size, bool readOnly, MmioWin *w)
{
    memset(w, 0, sizeof(*w));
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(phys),
        static_cast<IOByteCount>(size),
        readOnly ? kIODirectionIn : kIODirectionInOut);
    if (!md) return false;
    IOOptionBits opts = kIOMapAnywhere | kIOMapInhibitCache;
    if (readOnly) opts |= kIOMapReadOnly;
    IOMemoryMap *map = md->map(opts);
    if (!map || !map->getVirtualAddress()) {
        if (map) map->release();
        md->release();
        return false;
    }
    w->md = md;
    w->map = map;
    w->va = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    w->size = size;
    return true;
}

static void unmapMmioWin(MmioWin *w)
{
    if (!w) return;
    if (w->map) { w->map->release(); w->map = nullptr; }
    if (w->md) { w->md->release(); w->md = nullptr; }
    w->va = nullptr;
    w->size = 0u;
}

static inline uint32_t winRd32(const MmioWin *w, uint32_t off)
{
    if (!w || !w->va || (off & 3u) != 0u || off + 4u > w->size) {
        return 0xFFFFFFFFu;
    }
    __atomic_add_fetch(&gHwMmioTouches, 1u, __ATOMIC_RELAXED);
    uint32_t v = w->va[off >> 2];
    __asm__ volatile("dmb ld" ::: "memory");
    return v;
}

static inline void winWr32(const MmioWin *w, uint32_t off, uint32_t val)
{
    if (!w || !w->va || (off & 3u) != 0u || off + 4u > w->size) {
        return;
    }
    __atomic_add_fetch(&gHwMmioTouches, 1u, __ATOMIC_RELAXED);
    __asm__ volatile("dsb sy" ::: "memory");
    w->va[off >> 2] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline void winWr64(const MmioWin *w, uint32_t off, uint64_t val)
{
    if (!w || !w->va || (off & 7u) != 0u || off + 8u > w->size) {
        return;
    }
    __atomic_add_fetch(&gHwMmioTouches, 1u, __ATOMIC_RELAXED);
    __asm__ volatile("dsb sy" ::: "memory");
    volatile uint64_t *p64 = reinterpret_cast<volatile uint64_t *>(
        reinterpret_cast<uintptr_t>(w->va) + off);
    *p64 = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

/* ============================================================================
 * Real 16 KiB <40-bit OAS DMA Pool (IOBufferMemoryDescriptor)
 * ============================================================================ */

constexpr uint32_t kDmaPoolMaxPages = 24u;

struct KernelDma16kPool {
    IOBufferMemoryDescriptor *mds[kDmaPoolMaxPages];
    uint64_t *vas[kDmaPoolMaxPages];
    uint64_t pas[kDmaPoolMaxPages];
    uint32_t count;
};

static int kernelDmaAlloc16k(void *ctx, uint64_t **outVa, uint64_t *outPa)
{
    auto *pool = reinterpret_cast<KernelDma16kPool *>(ctx);
    if (!pool || pool->count >= kDmaPoolMaxPages) {
        return -1;
    }
    IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                        static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                        static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                        static_cast<IOOptionBits>(kIOMapWriteCombineCache);
    /* Prefer < 8 GiB physical window (Bank 0 / lower Bank 1, matching live working
     * DPU/MT6639 DMA ranges < 0x2_0000_0000); fall back to < 40-bit OAS only if exhausted. */
    IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        opts,
        XRING_MSMMU_PAGE_SIZE_16K,
        ((1ULL << 33) - 1ULL) & ~0x3FFFULL);
    if (!md) {
        md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            opts,
            XRING_MSMMU_PAGE_SIZE_16K,
            ((1ULL << 40) - 1ULL) & ~0x3FFFULL);
    }
    if (!md) {
        return -2;
    }
    if (md->prepare() != kIOReturnSuccess) {
        md->release();
        return -3;
    }
    IOByteCount segLen = 0u;
    uint64_t pa = static_cast<uint64_t>(md->getPhysicalSegment(0u, &segLen, kIOMemoryMapperNone));
    uint64_t *va = reinterpret_cast<uint64_t *>(md->getBytesNoCopy());
    if (!va || pa == 0ULL || segLen < XRING_MSMMU_PAGE_SIZE_16K ||
        (pa & 0x3FFFULL) != 0ULL || pa >= (1ULL << 40)) {
        md->complete();
        md->release();
        return -4;
    }
    memset(va, 0, XRING_MSMMU_PAGE_SIZE_16K);
    /* Clean+invalidate any pre-existing WB cachelines for this physical 16 KiB page to PoC */
    arm64CacheInvalPoC(nullptr, va, XRING_MSMMU_PAGE_SIZE_16K);
    uint32_t idx = pool->count++;
    pool->mds[idx] = md;
    pool->vas[idx] = va;
    pool->pas[idx] = pa;
    *outVa = va;
    *outPa = pa;
    return 0;
}

static void kernelDmaFree16k(void *, uint64_t *, uint64_t) {}

static uint64_t *kernelDmaPaToVa(void *ctx, uint64_t pa)
{
    auto *pool = reinterpret_cast<KernelDma16kPool *>(ctx);
    if (!pool) return nullptr;
    for (uint32_t i = 0u; i < pool->count; ++i) {
        if (pool->pas[i] == pa) {
            return pool->vas[i];
        }
    }
    return nullptr;
}

static void kernelDmaReleaseAll(KernelDma16kPool *pool)
{
    if (!pool) return;
    for (uint32_t i = 0u; i < pool->count; ++i) {
        if (pool->mds[i]) {
            pool->mds[i]->complete();
            pool->mds[i]->release();
            pool->mds[i] = nullptr;
        }
        pool->vas[i] = nullptr;
        pool->pas[i] = 0ULL;
    }
    pool->count = 0u;
}

/* ============================================================================
 * Live-Silicon Media2 / SMMUv3 / VENC Hardware Context & Callbacks
 * ============================================================================ */

struct LiveVencHwState {
    MmioWin voteMng;     /* 0xE010_6000 (4K) */
    MmioWin dvsMedia;    /* 0xEB01_6000 (4K RO) */
    MmioWin media2Crg;   /* 0xE560_9000 (4K) */
    MmioWin smmuTcu;     /* 0xE560_0000 (4K) */
    MmioWin smmuTbu4;    /* 0xE560_1000 (4K, +0x100 bias -> 0xE560_1100) */
    MmioWin smmuId;      /* 0xE560_2000 (4K) */
    MmioWin media2Smmu;  /* 0xE540_0000 (64K for CR0/CMDQ/EVTQ) */
    MmioWin venc0;       /* 0xE530_0000 (16K: VCMD+SLICE+MAIN+EFBC+AXIFE0) */
    struct XringVcodecFfaClient ffa;
    struct XringVcodecVencPmFsm pmFsm;
    bool smmuHwEnabled;
    KernelDma16kPool dmaPool;
    uint64_t *metaVa;
    uint64_t metaPa;
    uint64_t *workVa;
    uint64_t workPa;
    uint64_t *outBsVas[4];
    uint64_t outBsPas[4];
    uint64_t cmdBufIova;
    uint64_t statusBufIova;
    uint64_t outBsIova;
    uint32_t rdyCmdbufCount;
    struct XringVcodecBridge bridge;
};

static LiveVencHwState *gLiveHw = nullptr;

static uint32_t liveVoteRd32(void *ctx, uint32_t off)
{
    return winRd32(&reinterpret_cast<LiveVencHwState *>(ctx)->voteMng, off);
}
static void liveVoteWr32(void *ctx, uint32_t off, uint32_t val)
{
    winWr32(&reinterpret_cast<LiveVencHwState *>(ctx)->voteMng, off, val);
}
static uint32_t liveDvsRd32(void *ctx, uint32_t off)
{
    return winRd32(&reinterpret_cast<LiveVencHwState *>(ctx)->dvsMedia, off);
}
static uint32_t liveM2CrgRd32(void *ctx, uint32_t off)
{
    return winRd32(&reinterpret_cast<LiveVencHwState *>(ctx)->media2Crg, off);
}
static uint32_t liveSmmuRd32(void *ctx, uint32_t off)
{
    return winRd32(&reinterpret_cast<LiveVencHwState *>(ctx)->media2Smmu, off);
}
static void liveSmmuWr32(void *ctx, uint32_t off, uint32_t val)
{
    winWr32(&reinterpret_cast<LiveVencHwState *>(ctx)->media2Smmu, off, val);
}
static void liveSmmuWr64(void *ctx, uint32_t off, uint64_t val)
{
    winWr64(&reinterpret_cast<LiveVencHwState *>(ctx)->media2Smmu, off, val);
}
static uint32_t liveVencRd32(void *ctx, uint32_t off)
{
    return winRd32(&reinterpret_cast<LiveVencHwState *>(ctx)->venc0, off);
}
static uint32_t liveTcuRd32(void *ctx, uint32_t off)
{
    return winRd32(&reinterpret_cast<LiveVencHwState *>(ctx)->smmuTcu, off);
}
static void liveTcuWr32(void *ctx, uint32_t off, uint32_t val)
{
    winWr32(&reinterpret_cast<LiveVencHwState *>(ctx)->smmuTcu, off, val);
}
static uint32_t liveTbu4Rd32(void *ctx, uint32_t off)
{
    return winRd32(&reinterpret_cast<LiveVencHwState *>(ctx)->smmuTbu4, 0x100u + off);
}
static void liveTbu4Wr32(void *ctx, uint32_t off, uint32_t val)
{
    winWr32(&reinterpret_cast<LiveVencHwState *>(ctx)->smmuTbu4, 0x100u + off, val);
}
static void liveSmmuIdWr32(void *ctx, uint32_t off, uint32_t val)
{
    winWr32(&reinterpret_cast<LiveVencHwState *>(ctx)->smmuId, off, val);
}

static int liveMedia2BusClkCtrl(void *ctx, uint32_t clkId, bool enable, uint64_t)
{
    auto *hw = reinterpret_cast<LiveVencHwState *>(ctx);
    if (!hw || !hw->media2Crg.va) return -1;
    uint32_t gt1Off = enable ? XRING_VCODEC_M2_CRG_CLKGT1_W1S : XRING_VCODEC_M2_CRG_CLKGT1_W1C;
    uint32_t gt0Off = enable ? XRING_VCODEC_M2_CRG_CLKGT0_W1S : XRING_VCODEC_M2_CRG_CLKGT0_W1C;
    if (clkId == XRING_VCODEC_CLK_ACLK_MEDIA2_BUS) {
        if (enable) {
            winWr32(&hw->media2Crg, XRING_VCODEC_M2_CRG_CLKDIV3,
                    XRING_VCODEC_M2_CLKDIV3_SC_GT_BUS_HIWORD);
        }
        winWr32(&hw->media2Crg, gt1Off, XRING_VCODEC_M2_CLKGT1_ACLK_BUS);
    } else if (clkId == XRING_VCODEC_CLK_MEDIA2_NOC_DATA) {
        if (enable) {
            winWr32(&hw->media2Crg, XRING_VCODEC_M2_CRG_CLKDIV8,
                    XRING_VCODEC_M2_CLKDIV8_SC_GT_NOC_HIWORD);
        }
        winWr32(&hw->media2Crg, gt1Off, XRING_VCODEC_M2_CLKGT1_NOC_DATA);
    } else if (clkId == XRING_VCODEC_CLK_PCLK_MEDIA2_CFG) {
        winWr32(&hw->media2Crg, gt0Off,
                XRING_VCODEC_M2_CLKGT0_ACLK_TCU | XRING_VCODEC_M2_CLKGT0_PCLK_TCU);
        if (enable) {
            uint32_t rst1 = winRd32(&hw->media2Crg, XRING_VCODEC_M2_CRG_RST1_RO);
            gLastM2Rst1 = rst1;
            uint32_t needRst1 = XRING_VCODEC_M2_RST1_TCU |
                                XRING_VCODEC_M2_RST1_NOC |
                                XRING_VCODEC_M2_RST1_NOC_DATA;
            if ((rst1 & needRst1) != needRst1) {
                winWr32(&hw->media2Crg, XRING_VCODEC_M2_CRG_RST1_W1S, needRst1);
                gLastM2Rst1 = winRd32(&hw->media2Crg, XRING_VCODEC_M2_CRG_RST1_RO);
            }
            gLastM2ClkSt2 = winRd32(&hw->media2Crg, XRING_VCODEC_M2_CRG_CLKST2);
            gLastM2ClkSt5 = winRd32(&hw->media2Crg, XRING_VCODEC_M2_CRG_CLKST5);
        }
    }
    IODelay(10u);
    return 0;
}

/* Strictly NS-EL1 MEDIA2_CRG TPC flowctrl release (NEVER calls SMC 0xC3000C00!) */
static int liveNsFlowctrlCfg(void *ctx, uint32_t)
{
    auto *hw = reinterpret_cast<LiveVencHwState *>(ctx);
    if (!hw || !hw->media2Crg.va) return -1;
    winWr32(&hw->media2Crg, XRING_VCODEC_M2_CRG_RST0_W1S, XRING_VCODEC_M2_RST0_PRST_TPC);
    winWr32(&hw->media2Crg, XRING_VCODEC_M2_CRG_CLKGT0_W1S, XRING_VCODEC_M2_CLKGT0_PCLK_TPC);
    IODelay(5u);
    return 0;
}

static int liveSmmuTcuCtrl(void *ctx, bool powerOn)
{
    return xring_msmmu_qch_power_ctrl(liveTcuRd32, liveTcuWr32, ctx, false, powerOn, 10000u);
}

static int liveVencClkCtrl(void *ctx, uint32_t, bool enable, uint64_t)
{
    auto *hw = reinterpret_cast<LiveVencHwState *>(ctx);
    if (!hw || !hw->media2Crg.va) return -1;
    uint32_t mask = XRING_VCODEC_M2_CLKGT0_VENC_CORE |
                    XRING_VCODEC_M2_CLKGT0_VENC_AXI |
                    XRING_VCODEC_M2_CLKGT0_VENC_CFG;
    /* Clock-gate only: VENC resets are deasserted strictly AFTER xsp1 venc_subsys ON */
    winWr32(&hw->media2Crg,
            enable ? XRING_VCODEC_M2_CRG_CLKGT0_W1S : XRING_VCODEC_M2_CRG_CLKGT0_W1C,
            mask);
    IODelay(10u);
    return 0;
}

static int liveVencXspRegulator(void *ctx, uint16_t partId, uint32_t regId, bool enable)
{
    auto *hw = reinterpret_cast<LiveVencHwState *>(ctx);
    if (!hw || partId != XRING_VCODEC_FFA_XSP1_PART_ID) return -2;
    if (!hw->ffa.initialized) {
        int irc = xring_vcodec_ffa_init(&hw->ffa, xnuVcodecSmcCall, nullptr);
        if (irc != 0) return irc;
    }
    int rc = xring_vcodec_ffa_regulator(&hw->ffa, regId, enable, nullptr);
    if (rc == 0 && enable && regId == XRING_VCODEC_REG_VENC_SUBSYS && hw->media2Crg.va) {
        /* Deassert VENC resets strictly AFTER xsp1 venc_subsys (0x0F) power-on succeeds */
        winWr32(&hw->media2Crg, XRING_VCODEC_M2_CRG_RST0_W1S, XRING_VCODEC_M2_RST0_VENC_MASK);
        IODelay(10u);
    }
    return rc;
}

static int liveDvsReadLowtemp(void *ctx, bool *outLowTemp)
{
    uint32_t raw = liveDvsRd32(ctx, XRING_VCODEC_DVS_LOWTEMP_OFF);
    if (raw == 0xFFFFFFFFu) {
        *outLowTemp = true;
        return -1;
    }
    *outLowTemp = (((raw & XRING_VCODEC_DVS_LOWTEMP_MASK) >> XRING_VCODEC_DVS_LOWTEMP_SHIFT) != 0u);
    return 0;
}

static int liveDvsVoteRate(void *ctx, uint32_t, uint32_t, uint64_t rateHz)
{
    auto *hw = reinterpret_cast<LiveVencHwState *>(ctx);
    if (!hw) return -1;
    if (!hw->ffa.initialized) {
        int irc = xring_vcodec_ffa_init(&hw->ffa, xnuVcodecSmcCall, nullptr);
        if (irc != 0) return irc;
    }
    return xring_vcodec_ffa_clk_dvfs(&hw->ffa, XRING_VCODEC_DVS_CFG_VENC,
                                     rateHz > XRING_VCODEC_VENC_RATE_104M5_HZ);
}

static int liveSmmuTbu4Ctrl(void *ctx, bool enable, uint32_t sid, uint32_t ssid, uint32_t ssidv)
{
    int rc = xring_msmmu_qch_power_ctrl(liveTbu4Rd32, liveTbu4Wr32, ctx, true, enable, 10000u);
    if (rc == 0 && enable) {
        xring_msmmu_program_sid_ports(liveSmmuIdWr32, ctx, XRING_MSMMU_MEDIA2_VENC, sid, ssid, ssidv);
    }
    return rc;
}

static int liveAxifeFlush(void *ctx)
{
    auto *hw = reinterpret_cast<LiveVencHwState *>(ctx);
    if (!hw || !hw->venc0.va) return -1;
    winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_AXIFE0 + XRING_VCODEC_AXIFE_REG_FLUSH_EN, 1u);
    for (uint32_t i = 0u; i < 2000u; ++i) {
        if ((winRd32(&hw->venc0, XRING_VCODEC_VENC_OFF_AXIFE0 + XRING_VCODEC_AXIFE_REG_HWCFG) &
             XRING_VCODEC_AXIFE_FLUSH_DONE_BIT) != 0u) {
            return 0;
        }
        IODelay(5u);
    }
    return 0;
}

static void liveUdelay(void *, uint32_t us)
{
    if (us > 0u) {
        IODelay(us);
    }
}

static void fillLivePmOps(struct XringVcodecVencPmOps *pm)
{
    memset(pm, 0, sizeof(*pm));
    pm->vote_mng_rd32 = liveVoteRd32;
    pm->vote_mng_wr32 = liveVoteWr32;
    pm->media2_bus_clk_ctrl = liveMedia2BusClkCtrl;
    pm->ns_flowctrl_cfg = liveNsFlowctrlCfg;
    pm->smmu_tcu_ctrl = liveSmmuTcuCtrl;
    pm->venc_clk_ctrl = liveVencClkCtrl;
    pm->venc_xsp_regulator = liveVencXspRegulator;
    pm->dvs_read_lowtemp = liveDvsReadLowtemp;
    pm->dvs_vote_rate = liveDvsVoteRate;
    pm->smmu_tbu4_ctrl = liveSmmuTbu4Ctrl;
    pm->axife_flush = liveAxifeFlush;
    pm->udelay = liveUdelay;
}

static void unmapLiveHwWindows(LiveVencHwState *hw)
{
    if (!hw) return;
    unmapMmioWin(&hw->venc0);
    unmapMmioWin(&hw->media2Smmu);
    unmapMmioWin(&hw->smmuId);
    unmapMmioWin(&hw->smmuTbu4);
    unmapMmioWin(&hw->smmuTcu);
    unmapMmioWin(&hw->media2Crg);
    unmapMmioWin(&hw->dvsMedia);
    unmapMmioWin(&hw->voteMng);
}

static __attribute__((noinline)) void teardownLiveBridgeLocked(void)
{
    gHwBridgeReady = false;
    gHwDmaLoopbackOk = false;
    if (!gLiveHw) return;

    if (gLiveHw->smmuHwEnabled && gLiveHw->media2Smmu.va) {
        struct XringMsmmuHwOps hops = { liveSmmuRd32, liveSmmuWr32, liveSmmuWr64 };
        (void)xring_msmmu_hw_disable(&hops, gLiveHw, 10000u);
        gLiveHw->smmuHwEnabled = false;
    }
    if (gLiveHw->pmFsm.state != XRING_VCODEC_VENC_PM_OFF) {
        (void)xring_vcodec_venc_pm_power_off(&gLiveHw->pmFsm);
    }
    unmapLiveHwWindows(gLiveHw);
    kernelDmaReleaseAll(&gLiveHw->dmaPool);
    IOFreeData(gLiveHw, sizeof(LiveVencHwState));
    gLiveHw = nullptr;
}

static __attribute__((noinline)) int runLiveMode1PreflightLocked(void)
{
    auto *hw = reinterpret_cast<LiveVencHwState *>(IOMallocZeroData(sizeof(LiveVencHwState)));
    if (!hw) return -1;
    struct XringVcodecPreflightResult res;
    memset(&res, 0, sizeof(res));

    int rc = -2;
    if (mapMmioWin(XRING_VCODEC_VOTE_MNG_BASE, 0x1000u, true, &hw->voteMng) &&
        mapMmioWin(XRING_VCODEC_DVS_MEDIA_BASE, 0x1000u, true, &hw->dvsMedia)) {
        struct XringVcodecPreflightOps ops;
        ops.vote_mng_rd32 = liveVoteRd32;
        ops.dvs_media_rd32 = liveDvsRd32;
        ops.smc = xnuVcodecSmcCall;
        ops.smc_ctx = nullptr;
        ops.ctx = hw;
        rc = xring_vcodec_run_preflight(&ops, &res);
        gPreflightOk = (rc == 0 && res.xsp1_online);
    }
    unmapLiveHwWindows(hw);
    IOFreeData(hw, sizeof(LiveVencHwState));
    kprintf("[XRING_VCODEC] preflight rc=%d arb2_idle=%u low_temp=%u venc_v=%u vdec_v=%u xsp1=%u smcC00=%u\n",
            rc, res.vote_arb2_idle ? 1u : 0u, res.low_temp ? 1u : 0u,
            res.venc_ch3_volt, res.vdec_ch1_volt, res.xsp1_online ? 1u : 0u, gSmcC00Blocked);
    return rc;
}

static __attribute__((noinline)) int runLiveMode2ProbeLocked(void)
{
    auto *hw = reinterpret_cast<LiveVencHwState *>(IOMallocZeroData(sizeof(LiveVencHwState)));
    auto *res = reinterpret_cast<struct XringVcodecVencProbeResult *>(
        IOMallocZeroData(sizeof(struct XringVcodecVencProbeResult)));
    if (!hw || !res) {
        if (hw) IOFreeData(hw, sizeof(LiveVencHwState));
        if (res) IOFreeData(res, sizeof(struct XringVcodecVencProbeResult));
        return -1;
    }

    bool mapped =
        mapMmioWin(XRING_VCODEC_VOTE_MNG_BASE, 0x1000u, false, &hw->voteMng) &&
        mapMmioWin(XRING_VCODEC_DVS_MEDIA_BASE, 0x1000u, true, &hw->dvsMedia) &&
        mapMmioWin(XRING_VCODEC_M2_CRG_BASE, 0x1000u, false, &hw->media2Crg) &&
        mapMmioWin(XRING_MSMMU_MEDIA2_TCU_BASE, 0x1000u, false, &hw->smmuTcu) &&
        mapMmioWin(0xE5601000ULL, 0x1000u, false, &hw->smmuTbu4) &&
        mapMmioWin(XRING_MSMMU_MEDIA2_ID_BASE, 0x1000u, false, &hw->smmuId) &&
        mapMmioWin(XRING_MSMMU_MEDIA2_BASE, 0x1000u, true, &hw->media2Smmu) &&
        mapMmioWin(XRING_VCODEC_VENC0_BASE, 0x4000u, false, &hw->venc0);

    int rc = -2;
    if (mapped) {
        struct XringVcodecVencProbeOps ops;
        memset(&ops, 0, sizeof(ops));
        ops.preflight.vote_mng_rd32 = liveVoteRd32;
        ops.preflight.dvs_media_rd32 = liveDvsRd32;
        ops.preflight.smc = xnuVcodecSmcCall;
        ops.preflight.smc_ctx = nullptr;
        ops.preflight.ctx = hw;
        fillLivePmOps(&ops.pm_ops);
        ops.pm_ctx = hw;
        ops.media2_crg_rd32 = liveM2CrgRd32;
        ops.smmu_rd32 = liveSmmuRd32;
        ops.venc_rd32 = liveVencRd32;
        ops.ro_ctx = hw;

        rc = xring_vcodec_run_venc_probe(&ops, res);
        gPreflightOk = (res->preflight.status == 0 && res->preflight.xsp1_online);
        gVencProbeOk = (rc == 0 && res->powered_off_clean);
        gLastIdr0 = res->smmu_idr0;
        gLastIdr5 = res->smmu_idr5;
        gLastVcmdId = res->vcmd_id.raw;
        gLastVceId = res->vce_id.raw;
        gLastVoteAck = res->last_vote_ack;
        gLastVoteMsg2 = res->last_vote_msg2;
        if (rc != 0) {
            gLastFailStage = res->pm_fail_stage;
            gLastFailRc = (res->power_off_rc != 0) ? res->power_off_rc :
                          ((res->power_on_rc != 0) ? res->power_on_rc : rc);
        } else {
            gLastFailStage = 0u;
            gLastFailRc = 0;
        }
    }

    unmapLiveHwWindows(hw);
    kprintf("[XRING_VCODEC] probe2 rc=%d on=%d off=%d clean=%u stg=%u vack=0x%x/%x idr5=0x%08x vcmd=0x%08x vce=0x%08x\n",
            rc, res->power_on_rc, res->power_off_rc, res->powered_off_clean ? 1u : 0u,
            res->pm_fail_stage, res->last_vote_ack, res->last_vote_msg2,
            res->smmu_idr5, res->vcmd_id.raw, res->vce_id.raw);

    IOFreeData(res, sizeof(struct XringVcodecVencProbeResult));
    IOFreeData(hw, sizeof(LiveVencHwState));
    return rc;
}

static void captureLiveSmmuSnapLocked(LiveVencHwState *hw)
{
    if (!hw || !hw->media2Smmu.va) return;
    gLastSmmuCr0 = liveSmmuRd32(hw, XRING_MSMMU_REG_CR0);
    gLastSmmuCons = liveSmmuRd32(hw, XRING_MSMMU_REG_CMDQ_CONS);
    uint32_t gerr = liveSmmuRd32(hw, XRING_MSMMU_REG_GERROR);
    uint32_t gerrn = liveSmmuRd32(hw, XRING_MSMMU_REG_GERRORN);
    gLastSmmuGerr = (gerr ^ gerrn) & 0xFFFFu;
}

static __attribute__((noinline)) int bringUpLiveMode3BridgeLocked(void)
{
    if (gLiveHw && gHwBridgeReady) {
        return 0;
    }
    teardownLiveBridgeLocked();
    gLastFailStage = 0u;
    gLastFailRc = 0;
    gHwDmaLoopbackOk = false;

    auto *hw = reinterpret_cast<LiveVencHwState *>(IOMallocZeroData(sizeof(LiveVencHwState)));
    if (!hw) {
        gLastFailStage = 29u;
        gLastFailRc = -1;
        return -1;
    }

    bool mapped =
        mapMmioWin(XRING_VCODEC_VOTE_MNG_BASE, 0x1000u, false, &hw->voteMng) &&
        mapMmioWin(XRING_VCODEC_DVS_MEDIA_BASE, 0x1000u, true, &hw->dvsMedia) &&
        mapMmioWin(XRING_VCODEC_M2_CRG_BASE, 0x1000u, false, &hw->media2Crg) &&
        mapMmioWin(XRING_MSMMU_MEDIA2_TCU_BASE, 0x1000u, false, &hw->smmuTcu) &&
        mapMmioWin(0xE5601000ULL, 0x1000u, false, &hw->smmuTbu4) &&
        mapMmioWin(XRING_MSMMU_MEDIA2_ID_BASE, 0x1000u, false, &hw->smmuId) &&
        mapMmioWin(XRING_MSMMU_MEDIA2_BASE, kMedia2SmmuMapSize, false, &hw->media2Smmu) &&
        mapMmioWin(XRING_VCODEC_VENC0_BASE, 0x4000u, false, &hw->venc0);
    if (!mapped) {
        gLastFailStage = 30u;
        gLastFailRc = -2;
        unmapLiveHwWindows(hw);
        IOFreeData(hw, sizeof(LiveVencHwState));
        return -2;
    }

    /* 1. Preflight check before powering Media2/VENC */
    struct XringVcodecPreflightOps pfOps = {
        liveVoteRd32, liveDvsRd32, xnuVcodecSmcCall, nullptr, hw
    };
    struct XringVcodecPreflightResult pfRes;
    int rc = xring_vcodec_run_preflight(&pfOps, &pfRes);
    gPreflightOk = (rc == 0 && pfRes.xsp1_online);
    if (!gPreflightOk) {
        gLastFailStage = 31u;
        gLastFailRc = rc;
        kprintf("[XRING_VCODEC] mode3 FAIL stg=31(pf) rc=%d xsp1=%u ack=0x%x\n",
                rc, pfRes.xsp1_online ? 1u : 0u, pfRes.vote_ack);
        unmapLiveHwWindows(hw);
        IOFreeData(hw, sizeof(LiveVencHwState));
        return -3;
    }

    /* 2. Allocate 16 KiB physically contiguous <40-bit OAS Normal-NC/WC DMA structures */
    if (kernelDmaAlloc16k(&hw->dmaPool, &hw->metaVa, &hw->metaPa) != 0 ||
        kernelDmaAlloc16k(&hw->dmaPool, &hw->workVa, &hw->workPa) != 0) {
        gLastFailStage = 32u;
        gLastFailRc = -4;
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveHwWindows(hw);
        IOFreeData(hw, sizeof(LiveVencHwState));
        return -4;
    }
    for (uint32_t i = 0u; i < 4u; ++i) {
        if (kernelDmaAlloc16k(&hw->dmaPool, &hw->outBsVas[i], &hw->outBsPas[i]) != 0) {
            gLastFailStage = 33u;
            gLastFailRc = -5;
            kernelDmaReleaseAll(&hw->dmaPool);
            unmapLiveHwWindows(hw);
            IOFreeData(hw, sizeof(LiveVencHwState));
            return -5;
        }
    }

    /* 3. Ordered 9-step Media2/VENC power-on (0 SMC 0xC3000C00) */
    struct XringVcodecVencPmOps pmOps;
    fillLivePmOps(&pmOps);
    rc = xring_vcodec_venc_pm_init(&hw->pmFsm, &pmOps, hw);
    if (rc == 0) {
        rc = xring_vcodec_venc_pm_power_on(&hw->pmFsm, XRING_VCODEC_VENC_RATE_334M2_HZ);
    }
    gLastVoteAck = hw->pmFsm.last_vote_ack;
    gLastVoteMsg2 = hw->pmFsm.last_vote_msg2;
    if (rc != 0) {
        gLastFailStage = hw->pmFsm.fail_stage ? hw->pmFsm.fail_stage : 34u;
        gLastFailRc = rc;
        kprintf("[XRING_VCODEC] mode3 FAIL stg=%u(pm_on) rc=%d vack=0x%x/%x rst1=0x%x\n",
                gLastFailStage, rc, gLastVoteAck, gLastVoteMsg2, gLastM2Rst1);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveHwWindows(hw);
        IOFreeData(hw, sizeof(LiveVencHwState));
        return -6;
    }

    /* 4. Verify live hardware IDs and SMMU COHACC=0 / GRAN16K=1 capabilities */
    uint32_t idr0 = liveSmmuRd32(hw, XRING_MSMMU_REG_IDR0);
    uint32_t idr1 = liveSmmuRd32(hw, XRING_MSMMU_REG_IDR1);
    uint32_t idr3 = liveSmmuRd32(hw, XRING_MSMMU_REG_IDR3);
    uint32_t idr5 = liveSmmuRd32(hw, XRING_MSMMU_REG_IDR5);
    struct XringMsmmuCaps caps;
    (void)xring_msmmu_decode_caps(idr0, idr1, idr3, idr5, &caps);
    uint32_t vcmdRaw = liveVencRd32(hw, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_HW_ID);
    uint32_t vceRaw = liveVencRd32(hw, XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_REG_HW_ID);
    struct XringVcodecVcmdIdInfo vcmdId;
    struct XringVcodecVceHwIdInfo vceId;
    (void)xring_vcodec_decode_vcmd_hw_id(vcmdRaw, &vcmdId);
    (void)xring_vcodec_decode_vce_hw_id(vceRaw, &vceId);

    gLastIdr0 = idr0;
    gLastIdr5 = idr5;
    gLastVcmdId = vcmdRaw;
    gLastVceId = vceRaw;

    if (xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA2_VENC) != XRING_MSMMU_OK ||
        !vcmdId.valid || !vceId.valid) {
        gLastFailStage = 35u;
        gLastFailRc = -7;
        kprintf("[XRING_VCODEC] mode3 FAIL stg=35(id) idr0=0x%08x idr5=0x%08x vcmd=0x%08x vce=0x%08x\n",
                idr0, idr5, vcmdRaw, vceRaw);
        (void)xring_vcodec_venc_pm_power_off(&hw->pmFsm);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveHwWindows(hw);
        IOFreeData(hw, sizeof(LiveVencHwState));
        return -7;
    }
    gVencProbeOk = true;

    /* 5. Enable media2_smmu@0xE540_0000 + 16K Context + CMDQ drain verification
     *    Attempt 0: CR1 = NC/OSH (0x0820); if hardware raises CERROR, retry ONCE
     *    with Android xring_smmuv3.c exact CR1 = WB/ISH (0x0D75). */
    auto *metaBase = reinterpret_cast<uint8_t *>(hw->metaVa);
    auto *steTbl = reinterpret_cast<struct XringMsmmuSte *>(metaBase + 0x0000u);
    auto *cdTbl = reinterpret_cast<struct XringMsmmuCd *>(metaBase + 0x0400u);
    auto *cmdqEntries = reinterpret_cast<struct XringMsmmuCmd *>(metaBase + 0x1000u);
    auto *evtqEntries = reinterpret_cast<struct XringMsmmuEvtRaw *>(metaBase + 0x2000u);

    struct XringMsmmuHwOps hops = { liveSmmuRd32, liveSmmuWr32, liveSmmuWr64 };
    struct XringMsmmuHwEnableCfg ecfg;
    struct XringVcodecBridgeInitParams bip;
    uint32_t usedCr1 = XRING_MSMMU_CR1_NC_OSH;
    int smmuRc = -1;
    uint32_t smmuFailStg = 36u;

    for (uint32_t attempt = 0u; attempt < 2u; ++attempt) {
        memset(hw->metaVa, 0, XRING_MSMMU_PAGE_SIZE_16K);
        arm64CacheInvalPoC(nullptr, hw->metaVa, XRING_MSMMU_PAGE_SIZE_16K);

        memset(&ecfg, 0, sizeof(ecfg));
        ecfg.strtab_base_pa = hw->metaPa + 0x0000u;
        ecfg.strtab_log2size = 4u; /* 16 linear STEs (covers SID=4) */
        ecfg.strtab_2lvl = false;
        ecfg.cmdq_base_pa = hw->metaPa + 0x1000u;
        ecfg.cmdq_log2size = 5u;   /* 32 entries = 512 B */
        ecfg.cmdq_entries = cmdqEntries;
        ecfg.cache_clean = arm64CacheCleanPoC;
        ecfg.udelay = liveUdelay;
        ecfg.udelay_ctx = hw;
        ecfg.evtq_base_pa = hw->metaPa + 0x2000u;
        ecfg.evtq_log2size = 5u;   /* 32 entries = 1024 B */
        ecfg.cohacc = caps.cohacc; /* Live silicon: false */
        ecfg.poll_limit = 10000u;
        ecfg.cr1_override = (attempt == 0u) ? 0u : XRING_MSMMU_CR1_WB_ISH;
        usedCr1 = (attempt == 0u) ? XRING_MSMMU_CR1_NC_OSH : XRING_MSMMU_CR1_WB_ISH;

        smmuRc = xring_msmmu_hw_enable(&hops, hw, &ecfg);
        if (smmuRc != XRING_MSMMU_OK) {
            smmuFailStg = 36u;
        } else {
            hw->smmuHwEnabled = true;

            memset(&bip, 0, sizeof(bip));
            bip.engine = XRING_VCODEC_ENGINE_VENC;
            bip.vcmd_slots = 16u;
            bip.smmu_params.inst = XRING_MSMMU_MEDIA2_VENC;
            bip.smmu_params.asid = 1u;
            bip.smmu_params.cohacc = caps.cohacc;
            bip.smmu_params.ste_slot = &steTbl[4]; /* VENC SID=4 */
            bip.smmu_params.cd_table = cdTbl;
            bip.smmu_params.cd_table_pa = hw->metaPa + 0x0400u;
            bip.smmu_params.cmdq_entries = cmdqEntries;
            bip.smmu_params.cmdq_base_pa = hw->metaPa + 0x1000u;
            bip.smmu_params.cmdq_log2_entries = 5u;
            bip.smmu_params.evtq_entries = evtqEntries;
            bip.smmu_params.evtq_base_pa = hw->metaPa + 0x2000u;
            bip.smmu_params.evtq_log2_entries = 5u;
            bip.smmu_params.pt_ops.alloc_table = kernelDmaAlloc16k;
            bip.smmu_params.pt_ops.free_table = kernelDmaFree16k;
            bip.smmu_params.pt_ops.pa_to_va = kernelDmaPaToVa;
            bip.smmu_params.pt_ops.cache_clean = arm64CacheCleanPoC;
            bip.smmu_params.pt_ctx = &hw->dmaPool;
            bip.smmu_params.q_ops.rd32 = liveSmmuRd32;
            bip.smmu_params.q_ops.wr32 = liveSmmuWr32;
            bip.smmu_params.q_ops.cache_clean = arm64CacheCleanPoC;
            bip.smmu_params.q_ops.cache_inval = arm64CacheInvalPoC;
            bip.smmu_params.q_ctx = hw;
            bip.smmu_params.cache_clean = arm64CacheCleanPoC;
            bip.smmu_params.cache_inval = arm64CacheInvalPoC;
            bip.smmu_params.cache_ctx = nullptr;

            smmuRc = xring_vcodec_bridge_init(&hw->bridge, &bip);
            if (smmuRc != 0) {
                smmuFailStg = 37u;
            } else {
                smmuRc = xring_msmmu_cmdq_wait_drained(&hw->bridge.smmu.cmdq, 5000u, liveUdelay, hw);
                if (smmuRc != 0) {
                    smmuFailStg = 38u;
                }
            }
        }
        captureLiveSmmuSnapLocked(hw);
        if (smmuRc == 0) {
            break;
        }
        uint32_t cmdqLo = liveSmmuRd32(hw, XRING_MSMMU_REG_CMDQ_BASE);
        uint32_t cmdqHi = liveSmmuRd32(hw, XRING_MSMMU_REG_CMDQ_BASE + 4u);
        uint32_t tcuCg = liveTcuRd32(hw, XRING_MSMMU_TCU_QCH_CG_STATE);
        uint32_t tcuPd = liveTcuRd32(hw, XRING_MSMMU_TCU_QCH_PD_STATE);
        gLastM2ClkSt2 = winRd32(&hw->media2Crg, XRING_VCODEC_M2_CRG_CLKST2);
        gLastM2ClkSt5 = winRd32(&hw->media2Crg, XRING_VCODEC_M2_CRG_CLKST5);
        gLastM2Rst1 = winRd32(&hw->media2Crg, XRING_VCODEC_M2_CRG_RST1_RO);
        kprintf("[XRING_VCODEC] mode3 smmu try=%u stg=%u rc=%d cr1=0x%x cons=0x%08x cerr=%u gerr=0x%x "
                "pa=0x%llx cmdqb=0x%08x_%08x st2=0x%x st5=0x%x rst1=0x%x tcu=0x%x/%x\n",
                attempt, smmuFailStg, smmuRc, usedCr1, gLastSmmuCons,
                xring_msmmu_cmdq_cerror(gLastSmmuCons), gLastSmmuGerr,
                static_cast<unsigned long long>(hw->metaPa),
                cmdqHi, cmdqLo, gLastM2ClkSt2, gLastM2ClkSt5, gLastM2Rst1, tcuCg, tcuPd);
        /* Quiesce CR0 BEFORE zeroing metaVa on retry or freeing metaPa on teardown */
        (void)xring_msmmu_hw_disable(&hops, hw, 10000u);
        hw->smmuHwEnabled = false;
        if (smmuRc != XRING_MSMMU_ERR_CERROR) {
            break;
        }
    }

    if (smmuRc != 0) {
        gLastFailStage = smmuFailStg;
        gLastFailRc = smmuRc;
        gLiveHw = hw;
        teardownLiveBridgeLocked();
        return (smmuFailStg == 36u) ? -8 : -9;
    }

    rc = xring_msmmu_ctx_map_sg(&hw->bridge.smmu, &hw->workPa, 1u,
                                XRING_MSMMU_MAP_READ | XRING_MSMMU_MAP_WRITE, &hw->cmdBufIova);
    if (rc == 0) {
        rc = xring_msmmu_cmdq_wait_drained(&hw->bridge.smmu.cmdq, 5000u, liveUdelay, hw);
    }
    if (rc != 0) {
        gLastFailStage = 39u;
        gLastFailRc = rc;
        captureLiveSmmuSnapLocked(hw);
        kprintf("[XRING_VCODEC] mode3 FAIL stg=39(map_work) rc=%d cons=0x%08x gerr=0x%x\n",
                rc, gLastSmmuCons, gLastSmmuGerr);
        gLiveHw = hw;
        teardownLiveBridgeLocked();
        return -9;
    }

    hw->statusBufIova = hw->cmdBufIova + 0x2000u;
    rc = xring_msmmu_ctx_map_sg(&hw->bridge.smmu, hw->outBsPas, 4u,
                                XRING_MSMMU_MAP_READ | XRING_MSMMU_MAP_WRITE, &hw->outBsIova);
    if (rc == 0) {
        rc = xring_msmmu_cmdq_wait_drained(&hw->bridge.smmu.cmdq, 5000u, liveUdelay, hw);
    }
    if (rc != 0) {
        gLastFailStage = 40u;
        gLastFailRc = rc;
        captureLiveSmmuSnapLocked(hw);
        kprintf("[XRING_VCODEC] mode3 FAIL stg=40(map_out) rc=%d cons=0x%08x gerr=0x%x\n",
                rc, gLastSmmuCons, gLastSmmuGerr);
        gLiveHw = hw;
        teardownLiveBridgeLocked();
        return -9;
    }
    captureLiveSmmuSnapLocked(hw);

    /* 6. Initialize VC9000E SRAM clock gate, AXIFE0 normal mode (vcx_axife.c:98-118),
     *    and VCMD soft-reset + AXI burst + hardware timeout watchdog (vcmdregistertable.h) */
    winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_REG_CLK_GATE_SRAM,
            XRING_VCODEC_VCE_CG_SRAM_INIT);
    winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_AXIFE0 + XRING_VCODEC_AXIFE_REG_FRONTEND_EN, 0x02u);
    winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_AXIFE0 + XRING_VCODEC_AXIFE_REG_WORK_MODE, 0x00u);

    auto initVcmdRegs = [&](void) {
        winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_CTL, 0u);
        winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 0x04u);
        for (uint32_t r = 0u; r < 1000u; ++r) {
            if ((winRd32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL) & 0x04u) == 0u) {
                break;
            }
            IODelay(2u);
        }
        uint32_t staleIrq = winRd32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS);
        if (staleIrq != 0u) {
            winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS, staleIrq);
        }
        winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_CNT, 0u);
        winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_RDY_CNT, 0u);
        winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_CFG, (16u << 16));
        winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXT_INT_GATE, 0xFFFF0000u);
        winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_TIMEOUT, (1u << 31) | 0x0FFFFFFFu);
        winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_CTL, 0x1Fu);
        hw->rdyCmdbufCount = 0u;
    };
    initVcmdRegs();

    /* 7. Non-fatal 1-shot read-only VCMD RREG(VC9000E HW_ID) + END live DMA verification
     *    Exercises real VCMD -> TBU4(SID=4,SSID=8) -> media2_smmu(16K LPAE) -> DRAM path. */
    {
        auto *workBase = reinterpret_cast<uint8_t *>(hw->workVa);
        auto *cmdVa = reinterpret_cast<uint32_t *>(workBase);
        auto *statVa = reinterpret_cast<uint32_t *>(workBase + 0x2000u);
        uint32_t smokeBytes = 0u;
        statVa[0] = 0u;
        arm64CacheCleanPoC(nullptr, statVa, 64u);
        if (xring_vcodec_build_venc_id_rreg_cmdbuf(cmdVa, hw->cmdBufIova, 2048u,
                                                  hw->statusBufIova, &smokeBytes) == 0) {
            arm64CacheCleanPoC(nullptr, cmdVa, smokeBytes);
            hw->rdyCmdbufCount++;
            winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ADDR_LSB,
                    static_cast<uint32_t>(hw->cmdBufIova & 0xFFFFFFFFULL));
            winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ADDR_MSB,
                    static_cast<uint32_t>(hw->cmdBufIova >> 32));
            winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_LENGTH, smokeBytes / 8u);
            winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ID, 0u);
            winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_RDY_CNT, hw->rdyCmdbufCount);
            winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 1u);

            uint32_t irqStat = 0u;
            for (uint32_t poll = 0u; poll < 500u; ++poll) {
                irqStat = winRd32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS);
                if ((irqStat & 0x1Fu) != 0u) {
                    winWr32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS, irqStat & 0x1Fu);
                    break;
                }
                IODelay(20u);
            }
            arm64CacheInvalPoC(nullptr, statVa, 64u);
            uint32_t gotId = statVa[0];
            gHwDmaLoopbackOk = ((irqStat & XRING_VCODEC_VCMD_IRQ_END) != 0u && gotId == vceRaw);

            struct XringMsmmuEvtDecoded ev;
            for (uint32_t e = 0u; e < 4u; ++e) {
                if (xring_msmmu_evtq_pop(&hw->bridge.smmu.evtq, &ev) != XRING_MSMMU_OK) {
                    break;
                }
                kprintf("[XRING_VCODEC] smoke evt=0x%02x sid=%u ssid=%u(v=%u) iova=0x%llx\n",
                        static_cast<unsigned>(ev.event_id), ev.sid, ev.ssid, ev.ssidv ? 1u : 0u,
                        static_cast<unsigned long long>(ev.iova));
            }
            if (!gHwDmaLoopbackOk) {
                kprintf("[XRING_VCODEC] smoke dma_chk=0 irq=0x%x got=0x%08x exp=0x%08x state=0x%x\n",
                        irqStat, gotId, vceRaw,
                        winRd32(&hw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_WORK_STATE));
                initVcmdRegs();
            }
        }
    }
    captureLiveSmmuSnapLocked(hw);

    gLiveHw = hw;
    gHwBridgeReady = true;
    kprintf("[XRING_VCODEC] bridge ACTIVE: cr1=0x%x cons=0x%x gerr=0x%x dma_chk=%u vcmd=0x%08x vce=0x%08x smcC00=%u\n",
            usedCr1, gLastSmmuCons, gLastSmmuGerr, gHwDmaLoopbackOk ? 1u : 0u,
            vcmdRaw, vceRaw, gSmcC00Blocked);
    return 0;
}

/* ============================================================================
 * Live-Silicon Media1 / VDEC (VC9000D 0x9001 + media1_smmu@0xE7800000) Modes 4 & 5
 * Strictly preserves 3.2K 120 Hz DPU display (0 media1_subsys OFF votes, 0 SMC 0xC3000C00).
 * ============================================================================ */

struct LiveVdecHwState {
    MmioWin media1Crg;   /* 0xE7A0_0000 (4K) */
    MmioWin smmuTcu;     /* 0xE7A0_4000 (4K) */
    MmioWin smmuTbu0;    /* 0xE7A0_5000 (4K) */
    MmioWin smmuId;      /* 0xE7A0_3000 (4K, +0x200 bias -> 0xE7A0_3200) */
    MmioWin media1Smmu;  /* 0xE780_0000 (128K Page 0 + Page 1) */
    MmioWin vdec0;       /* 0xE740_0000 (16K: VCMD + AXIFE + VC9000D) */
    struct XringVcodecFfaClient ffa;
    struct XringVcodecVdecPmFsm pmFsm;
    bool tcuWasAlreadyOn;
    bool smmuHwEnabled;
    KernelDma16kPool dmaPool;
    uint64_t *metaVa;
    uint64_t metaPa;
    uint64_t *workVa;
    uint64_t workPa;
    struct XringVcodecBridge bridge;
};

static uint32_t liveVdecM1CrgRd32(void *ctx, uint32_t off)
{
    return winRd32(&reinterpret_cast<LiveVdecHwState *>(ctx)->media1Crg, off);
}
static void liveVdecM1CrgWr32(void *ctx, uint32_t off, uint32_t val)
{
    winWr32(&reinterpret_cast<LiveVdecHwState *>(ctx)->media1Crg, off, val);
}
static uint32_t liveVdecSmmuRd32(void *ctx, uint32_t off)
{
    return winRd32(&reinterpret_cast<LiveVdecHwState *>(ctx)->media1Smmu, off);
}
static void liveVdecSmmuWr32(void *ctx, uint32_t off, uint32_t val)
{
    winWr32(&reinterpret_cast<LiveVdecHwState *>(ctx)->media1Smmu, off, val);
}
static void liveVdecSmmuWr64(void *ctx, uint32_t off, uint64_t val)
{
    winWr64(&reinterpret_cast<LiveVdecHwState *>(ctx)->media1Smmu, off, val);
}
static uint32_t liveVdecTcuRd32(void *ctx, uint32_t off)
{
    return winRd32(&reinterpret_cast<LiveVdecHwState *>(ctx)->smmuTcu, off);
}
static void liveVdecTcuWr32(void *ctx, uint32_t off, uint32_t val)
{
    winWr32(&reinterpret_cast<LiveVdecHwState *>(ctx)->smmuTcu, off, val);
}
static uint32_t liveVdecTbu0Rd32(void *ctx, uint32_t off)
{
    return winRd32(&reinterpret_cast<LiveVdecHwState *>(ctx)->smmuTbu0, off);
}
static void liveVdecTbu0Wr32(void *ctx, uint32_t off, uint32_t val)
{
    winWr32(&reinterpret_cast<LiveVdecHwState *>(ctx)->smmuTbu0, off, val);
}
static void liveVdecSmmuIdWr32(void *ctx, uint32_t off, uint32_t val)
{
    /* media1_smmu_id sits at 0xE7A0_3200; mapped page-aligned at 0xE7A0_3000 */
    winWr32(&reinterpret_cast<LiveVdecHwState *>(ctx)->smmuId, 0x200u + off, val);
}
static void liveVdecUdelay(void *, uint32_t us)
{
    IODelay(us);
}

static int liveVdecXspRegulator(void *ctx, uint16_t partId, uint32_t regId, bool enable)
{
    auto *hw = reinterpret_cast<LiveVdecHwState *>(ctx);
    if (!hw || partId != XRING_VCODEC_FFA_XSP1_PART_ID) return -2;
    /* Hard display protection guard: NEVER vote media1_subsys (0x08) OFF */
    if (regId == XRING_VCODEC_REG_MEDIA1_SUBSYS && !enable) return -9;
    if (!hw->ffa.initialized) {
        int irc = xring_vcodec_ffa_init(&hw->ffa, xnuVcodecSmcCall, nullptr);
        if (irc != 0) return irc;
    }
    return xring_vcodec_ffa_regulator(&hw->ffa, regId, enable, nullptr);
}

static int liveVdecDvsChCtrl(void *ctx, bool unbypass)
{
    auto *hw = reinterpret_cast<LiveVdecHwState *>(ctx);
    if (!hw) return -1;
    if (!hw->ffa.initialized) {
        int irc = xring_vcodec_ffa_init(&hw->ffa, xnuVcodecSmcCall, nullptr);
        if (irc != 0) return irc;
    }
    return xring_vcodec_ffa_clk_dvfs(&hw->ffa, XRING_VCODEC_DVS_CFG_VDEC, unbypass);
}

static int liveVdecTcuCtrl(void *ctx, bool enable)
{
    auto *hw = reinterpret_cast<LiveVdecHwState *>(ctx);
    if (!hw) return -1;
    if (enable) {
        uint32_t pd = liveVdecTcuRd32(ctx, XRING_MSMMU_TCU_QCH_PD_STATE);
        hw->tcuWasAlreadyOn = ((pd & XRING_MSMMU_QACCEPTN_PD) != 0u);
        if (hw->tcuWasAlreadyOn) return 0;
        return xring_msmmu_qch_power_ctrl(liveVdecTcuRd32, liveVdecTcuWr32, ctx, false, true, 10000u);
    }
    if (hw->tcuWasAlreadyOn) return 0;
    return xring_msmmu_qch_power_ctrl(liveVdecTcuRd32, liveVdecTcuWr32, ctx, false, false, 10000u);
}

static int liveVdecTbu0Ctrl(void *ctx, bool enable, uint32_t sid, uint32_t ssid, uint32_t ssidv)
{
    int rc = xring_msmmu_qch_power_ctrl(liveVdecTbu0Rd32, liveVdecTbu0Wr32, ctx, true, enable, 10000u);
    if (rc == 0 && enable) {
        xring_msmmu_program_sid_ports(liveVdecSmmuIdWr32, ctx, XRING_MSMMU_MEDIA1_VDEC, sid, ssid, ssidv);
    }
    return rc;
}

static int liveVdecAxifeCtrl(void *ctx, bool enable)
{
    auto *hw = reinterpret_cast<LiveVdecHwState *>(ctx);
    if (!hw || !hw->vdec0.va) return -1;
    if (enable) {
        /* Exact hantro_axife.c AXIFEEnable order: +0x2C non-secure=0, then +0x28 frontend_en=2 */
        winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VCODEC_AXIFE_REG_WORK_MODE, 0x0u);
        winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VCODEC_AXIFE_REG_FRONTEND_EN, 0x2u);
        IODelay(5u);
        return 0;
    }
    /* Exact hantro_axife.c AXIFEFlush: +0x8C=1, poll +0x00 BIT(31) */
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VCODEC_AXIFE_REG_FLUSH_EN, 0x1u);
    for (uint32_t i = 0u; i < 500u; ++i) {
        uint32_t st = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VCODEC_AXIFE_REG_HWCFG);
        if ((st & XRING_VCODEC_AXIFE_FLUSH_DONE_BIT) != 0u) {
            return 0;
        }
        IODelay(10u);
    }
    return -1;
}

static bool mapLiveVdecWindows(LiveVdecHwState *hw)
{
    if (!mapMmioWin(XRING_VCODEC_M1_CRG_BASE, 0x1000u, false, &hw->media1Crg)) return false;
    if (!mapMmioWin(XRING_MSMMU_MEDIA1_TCU_BASE, 0x1000u, false, &hw->smmuTcu)) return false;
    if (!mapMmioWin(XRING_MSMMU_MEDIA1_TBU0_BASE, 0x1000u, false, &hw->smmuTbu0)) return false;
    if (!mapMmioWin(0xE7A03000ULL, 0x1000u, false, &hw->smmuId)) return false;
    if (!mapMmioWin(XRING_MSMMU_MEDIA1_BASE, kMedia1SmmuMapSize, false, &hw->media1Smmu)) return false;
    if (!mapMmioWin(XRING_VCODEC_VDEC0_BASE, 0x4000u, false, &hw->vdec0)) return false;
    return true;
}

static void unmapLiveVdecWindows(LiveVdecHwState *hw)
{
    if (!hw) return;
    unmapMmioWin(&hw->vdec0);
    unmapMmioWin(&hw->media1Smmu);
    unmapMmioWin(&hw->smmuId);
    unmapMmioWin(&hw->smmuTbu0);
    unmapMmioWin(&hw->smmuTcu);
    unmapMmioWin(&hw->media1Crg);
}

static int liveVdecSmmuHwCfg(void *ctx, bool enable)
{
    auto *hw = reinterpret_cast<LiveVdecHwState *>(ctx);
    if (!hw) return -1;
    if (enable) {
        /* Mode 5 configures media1_smmu explicitly in Phase 5A/5B after ID validation. */
        return 0;
    }
    if (hw->smmuHwEnabled) {
        struct XringMsmmuHwOps hops = { liveVdecSmmuRd32, liveVdecSmmuWr32, liveVdecSmmuWr64 };
        int rc = xring_msmmu_hw_disable(&hops, hw, 10000u);
        hw->smmuHwEnabled = false;
        return rc;
    }
    return 0;
}

static void fillLiveVdecPmOps(struct XringVcodecVdecPmOps *ops)
{
    memset(ops, 0, sizeof(*ops));
    ops->media1_crg_rd32 = liveVdecM1CrgRd32;
    ops->media1_crg_wr32 = liveVdecM1CrgWr32;
    ops->xsp_regulator   = liveVdecXspRegulator;
    ops->smmu_tbu0_ctrl  = liveVdecTbu0Ctrl;
    ops->smmu_tcu_ctrl   = liveVdecTcuCtrl;
    ops->smmu_hw_cfg     = liveVdecSmmuHwCfg;
    ops->dvs_ch_ctrl     = liveVdecDvsChCtrl;
    ops->axife_ctrl      = liveVdecAxifeCtrl;
    ops->udelay_fn       = liveVdecUdelay;
}

static void resetLiveVdecVcmd(LiveVdecHwState *hw)
{
    /* Exact hantro_vcmd.c vcmd_reset_asic() sequence: stop START_TRIGGER first,
     * assert RESET_CORE (bit 2), and poll for self-clear. */
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_CTL, 0x0u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 0x0u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 0x4u);
    for (uint32_t i = 0u; i < 100u; ++i) {
        if ((winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL) & 0x4u) == 0u) {
            break;
        }
        IODelay(10u);
    }
    uint32_t st = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS);
    if (st != 0u) {
        winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS, st);
    }
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_CNT, 0x0u);
    for (uint32_t off = XRING_VCODEC_VCMD_REG_CONTROL; off <= 0x74u; off += 4u) {
        winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + off, 0x0u);
    }
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXT_INT_GATE, 0x0000FFFFu);
}

static bool executeLiveVdecVcmdProbe(LiveVdecHwState *hw,
                                     const char *tag,
                                     uint64_t cmdBa,
                                     uint64_t dstBa,
                                     uint32_t mmioVcmdId,
                                     uint32_t mmioVcdId,
                                     uint32_t mmioBuildId,
                                     uint32_t mmioSynth50)
{
    auto *workBase = reinterpret_cast<uint8_t *>(hw->workVa);
    auto *cmdVa = reinterpret_cast<uint32_t *>(workBase + 0x0000u);
    auto *dstVa = reinterpret_cast<uint32_t *>(workBase + 0x1000u);

    for (uint32_t i = 0u; i < 256u; ++i) {
        dstVa[i] = 0xDEADBEEFu;
    }
    arm64CacheInvalPoC(nullptr, dstVa, 1024u);

    uint32_t cmdBytes = 0u;
    int brc = xring_vcodec_build_vdec_rreg_probe_cmdbuf(cmdVa, 256u, dstBa, &cmdBytes);
    if (brc != XRING_VCODEC_VCMD_OK) {
        kprintf("[XRING_VCODEC] vdec %s cmdbuf build FAIL rc=%d\n", tag, brc);
        return false;
    }
    arm64CacheCleanPoC(nullptr, cmdVa, cmdBytes);

    /* Exact hantro_vcmd.c vcmd_start() programming */
    resetLiveVdecVcmd(hw);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 0x0u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_CTL, 0x5Fu);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_TIMEOUT, 0x80000000u | 50000000u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_CFG, 0x00100000u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ADDR_LSB,
            static_cast<uint32_t>(cmdBa & 0xFFFFFFFFULL));
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ADDR_MSB,
            static_cast<uint32_t>(cmdBa >> 32));
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_LENGTH, cmdBytes / 8u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ID, 0u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_RDY_CNT, 1u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 0x1u);
    gHwJobsSubmitted++;

    uint32_t irqStat = 0u;
    for (uint32_t poll = 0u; poll < 500u; ++poll) {
        irqStat = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS);
        if ((irqStat & 0x1Fu) != 0u) {
            winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS, irqStat & 0x1Fu);
            break;
        }
        IODelay(100u);
    }

    uint32_t workSt = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_WORK_STATE);
    uint32_t exeCnt = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_CNT);
    uint32_t cmdExe = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CMD_EXE);
    uint32_t axiAr  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALAR);
    uint32_t axiR   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALR);
    uint32_t axiAw  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALAW);
    uint32_t axiW   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALW);
    uint32_t axiB   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALB);

    arm64CacheInvalPoC(nullptr, dstVa, 1024u);
    uint32_t gotVcmd  = dstVa[0u];
    uint32_t gotVcd   = dstVa[0x100u / 4u];
    uint32_t gotS50   = dstVa[0x100u / 4u + 50u];
    uint32_t gotBuild = dstVa[0x200u / 4u];

    bool ok = ((irqStat & XRING_VCODEC_VCMD_IRQ_END) != 0u) &&
              ((irqStat & (XRING_VCODEC_VCMD_IRQ_BUS_ERR |
                           XRING_VCODEC_VCMD_IRQ_TIMEOUT |
                           XRING_VCODEC_VCMD_IRQ_CMD_ERR)) == 0u) &&
              (exeCnt >= 1u) &&
              (gotVcmd == mmioVcmdId) &&
              (gotVcd == mmioVcdId) &&
              (gotBuild == mmioBuildId) &&
              (gotS50 == mmioSynth50);
    if (ok) {
        gHwJobsCompleted++;
    }

    kprintf("[XRING_VCODEC] vdec %s dma=%s irq=0x%x st=0x%x cnt=%u cmd=0x%08x "
            "axi(ar=%u,r=%u,aw=%u,w=%u,b=%u) got(vcmd=0x%08x,vcd=0x%08x,s50=0x%08x,bld=0x%08x)\n",
            tag, ok ? "PASS" : "FAIL", irqStat, workSt, exeCnt, cmdExe,
            axiAr, axiR, axiAw, axiW, axiB, gotVcmd, gotVcd, gotS50, gotBuild);
    resetLiveVdecVcmd(hw);
    return ok;
}

static int runLiveMode4VdecProbeLocked(void)
{
    gLastFailStage = 0u;
    gLastFailRc = 0;

    auto *hw = reinterpret_cast<LiveVdecHwState *>(IOMallocZeroData(sizeof(LiveVdecHwState)));
    if (!hw) {
        gLastFailStage = 40u;
        gLastFailRc = -1;
        return -1;
    }
    if (!mapLiveVdecWindows(hw)) {
        gLastFailStage = 40u;
        gLastFailRc = -2;
        unmapLiveVdecWindows(hw);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return -2;
    }

    uint32_t preSw0  = liveVdecM1CrgRd32(hw, XRING_VCODEC_M1_CRG_CLKSW0);
    uint32_t preDiv2 = liveVdecM1CrgRd32(hw, XRING_VCODEC_M1_CRG_CLKDIV2);
    uint32_t preGt0  = liveVdecM1CrgRd32(hw, XRING_VCODEC_M1_CRG_CLKGT0_RO);
    uint32_t preGt2  = liveVdecM1CrgRd32(hw, XRING_VCODEC_M1_CRG_CLKGT2_RO);
    uint32_t preRst0 = liveVdecM1CrgRd32(hw, XRING_VCODEC_M1_CRG_RST0_RO);
    uint32_t preIntr = liveVdecM1CrgRd32(hw, XRING_VCODEC_M1_CRG_INTR_PU_VDEC);
    uint32_t preTcu  = 0xDEAD0000u;
    if (((preGt0 & XRING_VCODEC_M1_CLKGT0_TCU_MASK) == XRING_VCODEC_M1_CLKGT0_TCU_MASK) &&
        ((preRst0 & XRING_VCODEC_M1_RST0_TCU_BIT) != 0u)) {
        preTcu = liveVdecTcuRd32(hw, XRING_MSMMU_TCU_QCH_PD_STATE);
    }

    struct XringVcodecVdecPmOps pmOps;
    fillLiveVdecPmOps(&pmOps);
    int rc = xring_vcodec_vdec_pm_init(&hw->pmFsm, &pmOps, hw, true);
    if (rc == 0) {
        rc = xring_vcodec_vdec_pm_power_on(&hw->pmFsm);
    }
    if (rc != 0) {
        gLastFailStage = hw->pmFsm.fail_stage ? hw->pmFsm.fail_stage : 41u;
        gLastFailRc = rc;
        kprintf("[XRING_VCODEC] mode4(vdec) FAIL stg=%u rc=%d pre(sw0=0x%x div2=0x%x gt0=0x%x gt2=0x%x rst0=0x%x intr=0x%x tcu=0x%x)\n",
                gLastFailStage, rc, preSw0, preDiv2, preGt0, preGt2, preRst0, preIntr, preTcu);
        unmapLiveVdecWindows(hw);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return rc;
    }

    uint32_t idr0   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR0);
    uint32_t idr1   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR1);
    uint32_t idr3   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR3);
    uint32_t idr5   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR5);
    uint32_t cr0    = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_CR0);
    uint32_t gbpa   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_GBPA);
    uint32_t gerr   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_GERROR) ^
                      liveVdecSmmuRd32(hw, XRING_MSMMU_REG_GERRORN);
    uint32_t vcmdId = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_HW_ID);
    uint32_t vcmdDt = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_BUILDDATE);
    uint32_t vcmdSt = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_WORK_STATE);
    uint32_t axife0 = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VCODEC_AXIFE_REG_HWCFG);
    uint32_t vcdId  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_REG_HW_ID);
    uint32_t cfg23  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_CFG_STAT * 4u);
    uint32_t syn50  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_SYNTH_CFG * 4u);
    uint32_t syn54  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_SYNTH_CFG_2 * 4u);
    uint32_t syn56  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_SYNTH_CFG_3 * 4u);
    uint32_t pp60   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_PP_SYNTH_CFG * 4u);
    uint32_t pp260  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_PP_CFG_STAT * 4u);
    uint32_t bld309 = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_BUILD_ID * 4u);
    uint32_t postGt2 = liveVdecM1CrgRd32(hw, XRING_VCODEC_M1_CRG_CLKGT2_RO);
    uint32_t postRst0 = liveVdecM1CrgRd32(hw, XRING_VCODEC_M1_CRG_RST0_RO);

    struct XringMsmmuCaps caps;
    struct XringVcodecVcmdIdInfo vcmdInfo;
    struct XringVcodecVcdHwIdInfo vcdInfo;
    (void)xring_msmmu_decode_caps(idr0, idr1, idr3, idr5, &caps);
    (void)xring_vcodec_decode_vcmd_hw_id(vcmdId, &vcmdInfo);
    (void)xring_vcodec_decode_vcd_hw_id(vcdId, &vcdInfo);

    gLastIdr0 = idr0;
    gLastIdr5 = idr5;
    gLastVcmdId = vcmdId;
    gLastVcdId = vcdId;
    gLastVcdBuildId = bld309;
    gLastSmmuCr0 = cr0;
    gLastSmmuGerr = gerr;

    int offRc = xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
    unmapLiveVdecWindows(hw);
    IOFreeData(hw, sizeof(LiveVdecHwState));

    bool ok = (xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA1_VDEC) == XRING_MSMMU_OK) &&
              vcmdInfo.valid && vcdInfo.valid && (offRc == 0);
    if (!ok) {
        gLastFailStage = 48u;
        gLastFailRc = (offRc != 0) ? offRc : -7;
    }

    kprintf("[XRING_VCODEC] mode4(vdec) %s vcmd=0x%08x(dt=0x%08x,st=0x%x) vcd=0x%08x bld=0x%08x axife=0x%08x off=%d\n",
            ok ? "PASS" : "FAIL", vcmdId, vcmdDt, vcmdSt, vcdId, bld309, axife0, offRc);
    kprintf("[XRING_VCODEC] vdec fuses cfg23=0x%08x syn50=0x%08x syn54=0x%08x syn56=0x%08x pp60=0x%08x pp260=0x%08x\n",
            cfg23, syn50, syn54, syn56, pp60, pp260);
    kprintf("[XRING_VCODEC] m1smmu idr0=0x%08x idr5=0x%08x cr0=0x%x gbpa=0x%08x gerr=0x%x crg(sw0=0x%x div2=0x%x gt2=0x%x rst0=0x%x)\n",
            idr0, idr5, cr0, gbpa, gerr, preSw0, preDiv2, postGt2, postRst0);
    return ok ? 0 : -7;
}

static int runLiveMode5VdecVcmdDmaLocked(void)
{
    gLastFailStage = 0u;
    gLastFailRc = 0;
    gLastVdecDmaMode = 0u;
    gHwDmaLoopbackOk = false;

    auto *hw = reinterpret_cast<LiveVdecHwState *>(IOMallocZeroData(sizeof(LiveVdecHwState)));
    if (!hw) {
        gLastFailStage = 50u;
        gLastFailRc = -1;
        return -1;
    }
    if (!mapLiveVdecWindows(hw)) {
        gLastFailStage = 50u;
        gLastFailRc = -2;
        unmapLiveVdecWindows(hw);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return -2;
    }
    if (kernelDmaAlloc16k(&hw->dmaPool, &hw->metaVa, &hw->metaPa) != 0 ||
        kernelDmaAlloc16k(&hw->dmaPool, &hw->workVa, &hw->workPa) != 0) {
        gLastFailStage = 51u;
        gLastFailRc = -3;
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return -3;
    }

    struct XringVcodecVdecPmOps pmOps;
    fillLiveVdecPmOps(&pmOps);
    int rc = xring_vcodec_vdec_pm_init(&hw->pmFsm, &pmOps, hw, true);
    if (rc == 0) {
        rc = xring_vcodec_vdec_pm_power_on(&hw->pmFsm);
    }
    if (rc != 0) {
        gLastFailStage = hw->pmFsm.fail_stage ? hw->pmFsm.fail_stage : 52u;
        gLastFailRc = rc;
        kprintf("[XRING_VCODEC] mode5(vdec) FAIL stg=%u(pm_on) rc=%d\n", gLastFailStage, rc);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return rc;
    }

    uint32_t idr0 = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR0);
    uint32_t idr1 = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR1);
    uint32_t idr3 = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR3);
    uint32_t idr5 = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR5);
    struct XringMsmmuCaps caps;
    (void)xring_msmmu_decode_caps(idr0, idr1, idr3, idr5, &caps);

    uint32_t vcmdId  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_HW_ID);
    uint32_t vcdId   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_REG_HW_ID);
    uint32_t syn50   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_SYNTH_CFG * 4u);
    uint32_t bld309  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_BUILD_ID * 4u);
    struct XringVcodecVcmdIdInfo vcmdInfo;
    struct XringVcodecVcdHwIdInfo vcdInfo;
    (void)xring_vcodec_decode_vcmd_hw_id(vcmdId, &vcmdInfo);
    (void)xring_vcodec_decode_vcd_hw_id(vcdId, &vcdInfo);

    gLastIdr0 = idr0;
    gLastIdr5 = idr5;
    gLastVcmdId = vcmdId;
    gLastVcdId = vcdId;
    gLastVcdBuildId = bld309;

    if (xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA1_VDEC) != XRING_MSMMU_OK ||
        !vcmdInfo.valid || !vcdInfo.valid) {
        gLastFailStage = 53u;
        gLastFailRc = -4;
        kprintf("[XRING_VCODEC] mode5(vdec) FAIL stg=53(id) idr0=0x%08x vcmd=0x%08x vcd=0x%08x\n",
                idr0, vcmdId, vcdId);
        (void)xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return -4;
    }

    struct XringMsmmuHwOps hops = { liveVdecSmmuRd32, liveVdecSmmuWr32, liveVdecSmmuWr64 };
    bool dmaOk = false;

    /* Phase 5A: Try media1_smmu Stage-1 (SMMUEN=1, 16K LPAE, SID=2, SSID=3) first.
     * Unlink TBU0 BEFORE reprogramming media1_smmu, and relink TBU0 AFTER enable succeeds! */
    {
        auto *metaBase    = reinterpret_cast<uint8_t *>(hw->metaVa);
        auto *steTbl      = reinterpret_cast<struct XringMsmmuSte *>(metaBase + 0x0000u);
        auto *cdTbl       = reinterpret_cast<struct XringMsmmuCd *>(metaBase + 0x0400u);
        auto *cmdqEntries = reinterpret_cast<struct XringMsmmuCmd *>(metaBase + 0x1000u);
        auto *evtqEntries = reinterpret_cast<struct XringMsmmuEvtRaw *>(metaBase + 0x2000u);
        int smmuRc = -1;

        if (hw->pmFsm.tbu0_linked) {
            (void)liveVdecTbu0Ctrl(hw, false, 2u, 3u, 0u);
            hw->pmFsm.tbu0_linked = false;
        }

        for (uint32_t attempt = 0u; attempt < 2u; ++attempt) {
            memset(hw->metaVa, 0, XRING_MSMMU_PAGE_SIZE_16K);
            arm64CacheInvalPoC(nullptr, hw->metaVa, XRING_MSMMU_PAGE_SIZE_16K);

            struct XringMsmmuHwEnableCfg ecfg;
            memset(&ecfg, 0, sizeof(ecfg));
            ecfg.strtab_base_pa = hw->metaPa + 0x0000u;
            ecfg.strtab_log2size = 4u; /* 16 linear STEs (covers VDEC SID=2) */
            ecfg.cmdq_base_pa = hw->metaPa + 0x1000u;
            ecfg.cmdq_log2size = 5u;
            ecfg.cmdq_entries = cmdqEntries;
            ecfg.cache_clean = arm64CacheCleanPoC;
            ecfg.udelay = liveVdecUdelay;
            ecfg.udelay_ctx = hw;
            ecfg.evtq_base_pa = hw->metaPa + 0x2000u;
            ecfg.evtq_log2size = 5u;
            ecfg.cohacc = caps.cohacc;
            ecfg.poll_limit = 10000u;
            ecfg.cr1_override = (attempt == 0u) ? 0u : XRING_MSMMU_CR1_WB_ISH;

            smmuRc = xring_msmmu_hw_enable(&hops, hw, &ecfg);
            if (smmuRc == XRING_MSMMU_OK) {
                hw->smmuHwEnabled = true;

                struct XringVcodecBridgeInitParams bip;
                memset(&bip, 0, sizeof(bip));
                bip.engine = XRING_VCODEC_ENGINE_VDEC;
                bip.vcmd_slots = 16u;
                bip.smmu_params.inst = XRING_MSMMU_MEDIA1_VDEC;
                bip.smmu_params.asid = 2u;
                bip.smmu_params.cohacc = caps.cohacc;
                bip.smmu_params.ste_slot = &steTbl[2]; /* VDEC SID=2 */
                bip.smmu_params.cd_table = cdTbl;
                bip.smmu_params.cd_table_pa = hw->metaPa + 0x0400u;
                bip.smmu_params.cmdq_entries = cmdqEntries;
                bip.smmu_params.cmdq_base_pa = hw->metaPa + 0x1000u;
                bip.smmu_params.cmdq_log2_entries = 5u;
                bip.smmu_params.evtq_entries = evtqEntries;
                bip.smmu_params.evtq_base_pa = hw->metaPa + 0x2000u;
                bip.smmu_params.evtq_log2_entries = 5u;
                bip.smmu_params.pt_ops.alloc_table = kernelDmaAlloc16k;
                bip.smmu_params.pt_ops.free_table = kernelDmaFree16k;
                bip.smmu_params.pt_ops.pa_to_va = kernelDmaPaToVa;
                bip.smmu_params.pt_ops.cache_clean = arm64CacheCleanPoC;
                bip.smmu_params.pt_ctx = &hw->dmaPool;
                bip.smmu_params.q_ops.rd32 = liveVdecSmmuRd32;
                bip.smmu_params.q_ops.wr32 = liveVdecSmmuWr32;
                bip.smmu_params.q_ops.cache_clean = arm64CacheCleanPoC;
                bip.smmu_params.q_ops.cache_inval = arm64CacheInvalPoC;
                bip.smmu_params.q_ctx = hw;
                bip.smmu_params.cache_clean = arm64CacheCleanPoC;
                bip.smmu_params.cache_inval = arm64CacheInvalPoC;
                bip.smmu_params.cache_ctx = nullptr;

                smmuRc = xring_vcodec_bridge_init(&hw->bridge, &bip);
                if (smmuRc == 0) {
                    smmuRc = xring_msmmu_cmdq_wait_drained(&hw->bridge.smmu.cmdq, 5000u, liveVdecUdelay, hw);
                }
            }
            gLastSmmuCr0  = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_CR0);
            gLastSmmuCons = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_CMDQ_CONS);
            gLastSmmuGerr = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_GERROR) ^
                            liveVdecSmmuRd32(hw, XRING_MSMMU_REG_GERRORN);
            if (smmuRc == 0) break;
            kprintf("[XRING_VCODEC] mode5 m1smmu stage1 try=%u rc=%d cr0=0x%x cons=0x%08x cerr=%u gerr=0x%x pa=0x%llx\n",
                    attempt, smmuRc, gLastSmmuCr0, gLastSmmuCons,
                    xring_msmmu_cmdq_cerror(gLastSmmuCons), gLastSmmuGerr,
                    static_cast<unsigned long long>(hw->metaPa));
            /* Quiesce CR0 BEFORE zeroing metaVa on retry or transitioning to Phase 5B */
            (void)xring_msmmu_hw_disable(&hops, hw, 10000u);
            hw->smmuHwEnabled = false;
            if (smmuRc != XRING_MSMMU_ERR_CERROR) break;
        }

        if (smmuRc == 0) {
            int tbuRc = liveVdecTbu0Ctrl(hw, true, 2u, 3u, 1u);
            if (tbuRc == 0) {
                hw->pmFsm.tbu0_linked = true;
            } else {
                smmuRc = tbuRc;
                kprintf("[XRING_VCODEC] mode5 m1smmu stage1 tbu0 relink FAIL rc=%d\n", tbuRc);
            }
        }

        if (smmuRc == 0) {
            uint64_t workIova = 0ULL;
            int mrc = xring_msmmu_ctx_map_sg(&hw->bridge.smmu, &hw->workPa, 1u,
                                             XRING_MSMMU_MAP_READ | XRING_MSMMU_MAP_WRITE, &workIova);
            if (mrc == 0) {
                mrc = xring_msmmu_cmdq_wait_drained(&hw->bridge.smmu.cmdq, 5000u, liveVdecUdelay, hw);
            }
            if (mrc == 0) {
                dmaOk = executeLiveVdecVcmdProbe(hw, "stage1",
                                                 workIova, workIova + 0x1000ULL,
                                                 vcmdId, vcdId, bld309, syn50);
                if (dmaOk) {
                    gLastVdecDmaMode = 1u;
                }
                struct XringMsmmuEvtDecoded ev;
                for (uint32_t e = 0u; e < 4u; ++e) {
                    if (xring_msmmu_evtq_pop(&hw->bridge.smmu.evtq, &ev) != XRING_MSMMU_OK) break;
                    kprintf("[XRING_VCODEC] m1smmu evt=0x%02x sid=%u ssid=%u(v=%u) iova=0x%llx\n",
                            static_cast<unsigned>(ev.event_id), ev.sid, ev.ssid, ev.ssidv ? 1u : 0u,
                            static_cast<unsigned long long>(ev.iova));
                }
                (void)xring_msmmu_ctx_unmap(&hw->bridge.smmu, workIova);
                (void)xring_msmmu_cmdq_wait_drained(&hw->bridge.smmu.cmdq, 5000u, liveVdecUdelay, hw);
            }
        }
    }

    /* Phase 5B: If Stage-1 did not pass, transition media1_smmu cleanly to Global Bypass
     * (CR0.SMMUEN=0, GBPA.ABORT=0, matching xring_smmuv3.c bypass & pcie_smmu) and prove direct-PA VCMD DMA! */
    if (!dmaOk) {
        if (hw->pmFsm.tbu0_linked) {
            (void)liveVdecTbu0Ctrl(hw, false, 2u, 3u, 0u);
            hw->pmFsm.tbu0_linked = false;
        }
        int bpRc = xring_msmmu_hw_enable_bypass(&hops, hw, 10000u);
        if (bpRc == XRING_MSMMU_OK) {
            hw->smmuHwEnabled = false;
        }
        uint32_t bpCr0  = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_CR0);
        uint32_t bpGbpa = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_GBPA);
        int tbuRc = liveVdecTbu0Ctrl(hw, true, 2u, 3u, 1u);
        if (tbuRc == 0) {
            hw->pmFsm.tbu0_linked = true;
        }
        gLastSmmuCr0 = bpCr0;
        kprintf("[XRING_VCODEC] mode5 m1smmu bypass rc=%d tbu=%d cr0=0x%x gbpa=0x%08x workPa=0x%llx\n",
                bpRc, tbuRc, bpCr0, bpGbpa, static_cast<unsigned long long>(hw->workPa));
        if (bpRc == XRING_MSMMU_OK && tbuRc == 0) {
            dmaOk = executeLiveVdecVcmdProbe(hw, "bypass",
                                             hw->workPa, hw->workPa + 0x1000ULL,
                                             vcmdId, vcdId, bld309, syn50);
            if (dmaOk) {
                gLastVdecDmaMode = 2u;
            }
        }
    }

    /* vdec_pm_power_off() flushes AXIFE, powers off vdec_core, unlinks TBU0,
     * disables media1_smmu via smmu_hw_cfg(false), then unlinks TCU. */
    int offRc = xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
    kernelDmaReleaseAll(&hw->dmaPool);
    unmapLiveVdecWindows(hw);
    IOFreeData(hw, sizeof(LiveVdecHwState));

    gHwDmaLoopbackOk = dmaOk;
    if (!dmaOk) {
        gLastFailStage = 58u;
        gLastFailRc = -8;
    } else if (offRc != 0) {
        gLastFailStage = 59u;
        gLastFailRc = offRc;
    }
    kprintf("[XRING_VCODEC] mode5(vdec) %s dma_mode=%u vcmd=0x%08x vcd=0x%08x bld=0x%08x off=%d smcC00=%u\n",
            (dmaOk && offRc == 0) ? "PASS" : "FAIL",
            gLastVdecDmaMode, vcmdId, vcdId, bld309, offRc, gSmcC00Blocked);
    return (dmaOk && offRc == 0) ? 0 : -8;
}

/* ============================================================================
 * 10-Case Kernel & QEMU Safe Selftest (ZERO Physical MMIO!)
 * ============================================================================ */

struct VirtMmioSmmu {
    uint32_t cr0;
    uint32_t cr1;
    uint32_t cr2;
    uint64_t strtabBase;
    uint32_t strtabCfg;
    uint64_t cmdqBase;
    uint32_t cmdqProd;
    uint32_t cmdqCons;
    uint64_t evtqBase;
    uint32_t evtqProd;
    uint32_t evtqCons;
};

static uint32_t stSmmuRd32(void *ctx, uint32_t off)
{
    auto *m = reinterpret_cast<VirtMmioSmmu *>(ctx);
    switch (off) {
    case XRING_MSMMU_REG_IDR0: return XRING_MSMMU_IDR0_LIVE;
    case XRING_MSMMU_REG_IDR1: return XRING_MSMMU_IDR1_LIVE;
    case XRING_MSMMU_REG_IDR3: return XRING_MSMMU_IDR3_LIVE;
    case XRING_MSMMU_REG_IDR5: return XRING_MSMMU_IDR5_LIVE;
    case XRING_MSMMU_REG_CR0:
    case XRING_MSMMU_REG_CR0ACK: return m->cr0;
    case XRING_MSMMU_REG_CR1: return m->cr1;
    case XRING_MSMMU_REG_CR2: return m->cr2;
    case XRING_MSMMU_REG_CMDQ_PROD: return m->cmdqProd;
    case XRING_MSMMU_REG_CMDQ_CONS: return m->cmdqCons;
    case XRING_MSMMU_REG_EVTQ_PROD: return m->evtqProd;
    case XRING_MSMMU_REG_EVTQ_CONS: return m->evtqCons;
    default: return 0u;
    }
}

static void stSmmuWr32(void *ctx, uint32_t off, uint32_t val)
{
    auto *m = reinterpret_cast<VirtMmioSmmu *>(ctx);
    switch (off) {
    case XRING_MSMMU_REG_CR0: m->cr0 = val; break;
    case XRING_MSMMU_REG_CR1: m->cr1 = val; break;
    case XRING_MSMMU_REG_CR2: m->cr2 = val; break;
    case XRING_MSMMU_REG_STRTAB_CFG: m->strtabCfg = val; break;
    case XRING_MSMMU_REG_CMDQ_PROD: m->cmdqProd = val; m->cmdqCons = val; break;
    case XRING_MSMMU_REG_CMDQ_CONS: m->cmdqCons = val; break;
    case XRING_MSMMU_REG_EVTQ_PROD: m->evtqProd = val; break;
    case XRING_MSMMU_REG_EVTQ_CONS: m->evtqCons = val; break;
    default: break;
    }
}

static void stSmmuWr64(void *ctx, uint32_t off, uint64_t val)
{
    auto *m = reinterpret_cast<VirtMmioSmmu *>(ctx);
    if (off == XRING_MSMMU_REG_STRTAB_BASE) m->strtabBase = val;
    else if (off == XRING_MSMMU_REG_CMDQ_BASE) m->cmdqBase = val;
    else if (off == XRING_MSMMU_REG_EVTQ_BASE) m->evtqBase = val;
}

struct VirtCodecPlatform {
    bool media2On;
    uint32_t busMask;
    bool tcuOn;
    bool clk104Set;
    bool vencOn;
    bool tbu4On;
    bool failXspVenc;
    uint32_t voteMsg0;
    uint32_t voteMsg1;
    uint32_t voteMsg2;
    uint32_t voteMsg3;
    uint32_t protFaults;
    uint32_t rawSmcCalls;
    uint32_t smcC00Seen;
    uint32_t tcuRegs[8];
    uint32_t tbuRegs[8];
    uint32_t idRegs[64];
    /* Media1 / VDEC */
    bool vdecSubsysOn;
    bool vdecCoreOn;
    bool dpuBypassActive;
    bool media1OffVoted;
    bool tbu0On;
    uint32_t m1GpcIntr;
    uint32_t m1Tbu0Regs[8];
    uint32_t m1IdRegs[32];
};

static uint32_t stVoteRd(void *ctx, uint32_t off)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (off == XRING_VCODEC_VOTE_M1_EN_OFF || off == XRING_VCODEC_VOTE_M1_ACK_OFF)
        return XRING_VCODEC_VOTE_ARB2_BIT;
    if (off == XRING_VCODEC_VOTE_ARB2_MSG2_OFF && p)
        return p->voteMsg2;
    return 0u;
}
static void stVoteWr(void *ctx, uint32_t off, uint32_t val)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (off == XRING_VCODEC_VOTE_ARB2_MSG0_OFF) p->voteMsg0 = val;
    else if (off == XRING_VCODEC_VOTE_ARB2_MSG1_OFF) p->voteMsg1 = val;
    else if (off == XRING_VCODEC_VOTE_ARB2_MSG2_OFF) p->voteMsg2 = val;
    else if (off == XRING_VCODEC_VOTE_ARB2_MSG3_OFF) p->voteMsg3 = val;
    else if (off == XRING_VCODEC_VOTE_M1_EN_OFF && (val & XRING_VCODEC_VOTE_ARB2_BIT)) {
        if (p->voteMsg0 == XRING_VCODEC_REG_MEDIA2_SUBSYS) {
            p->media2On = (p->voteMsg1 == XRING_VCODEC_PWR_ON);
            if (p->voteMsg1 == XRING_VCODEC_PWR_ON &&
                p->voteMsg2 == XRING_VCODEC_VOTE_MSG_FILL &&
                p->voteMsg3 == XRING_VCODEC_VOTE_MSG_FILL) {
                p->voteMsg2 = 0u; /* LPcore return status OK */
            }
        }
        if (p->voteMsg0 == XRING_VCODEC_REG_MEDIA1_SUBSYS && p->voteMsg1 == XRING_VCODEC_PWR_OFF)
            p->media1OffVoted = true;
    }
}
static uint32_t stDvsRd(void *, uint32_t off)
{
    if (off == XRING_VCODEC_DVS_RECORD_OFF) return (1u << 6) | (2u << 2);
    return 0u;
}
static void stFfaSmc(uint64_t a0, uint64_t a1, uint64_t, uint64_t a3, uint64_t a4,
                     uint64_t, uint64_t, uint64_t, uint64_t out[8], void *ctx)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    p->rawSmcCalls++;
    memset(out, 0, sizeof(uint64_t) * 8u);
    if (a0 == XRING_VCODEC_SMC_FORBIDDEN_FLOWCTRL) { p->smcC00Seen++; out[0] = ~0ULL; return; }
    if (a0 == XRING_VCODEC_FFA_VERSION_32) { out[0] = XRING_VCODEC_FFA_VERSION_1_0; return; }
    if (a0 == XRING_VCODEC_FFA_ID_GET_32) { out[0] = XRING_VCODEC_FFA_SUCCESS_32; return; }
    if (a0 == XRING_VCODEC_FFA_DIRECT_REQ_64 && (a1 & 0xFFFFu) == XRING_VCODEC_FFA_XSP1_PART_ID) {
        out[0] = XRING_VCODEC_FFA_DIRECT_RESP_64;
        if (a3 == XRING_VCODEC_FFA_FID_REG_ON && a4 == XRING_VCODEC_REG_VENC_SUBSYS) {
            if (p->failXspVenc) { out[3] = static_cast<uint64_t>(-5); return; }
            p->vencOn = true; out[3] = 0ULL; return;
        }
        if (a3 == XRING_VCODEC_FFA_FID_REG_OFF && a4 == XRING_VCODEC_REG_VENC_SUBSYS) {
            p->vencOn = false; out[3] = 0ULL; return;
        }
        if (a3 == XRING_VCODEC_FFA_FID_CLK_DVFS) { out[3] = 0ULL; return; }
    }
    out[0] = XRING_VCODEC_FFA_ERROR_32;
}
static uint32_t stQchRd(void *ctx, uint32_t off) { return reinterpret_cast<uint32_t *>(ctx)[off >> 2]; }
static void stQchWr(void *ctx, uint32_t off, uint32_t val)
{
    auto *r = reinterpret_cast<uint32_t *>(ctx);
    r[off >> 2] = val;
    if (off == XRING_MSMMU_TCU_QCH_CG_CTRL || off == XRING_MSMMU_TBU_QCH_CG_CTRL)
        r[(off >> 2) + 1u] = (val & 0x100u) ? XRING_MSMMU_QACCEPTN_CG_ST : 0u;
    if (off == XRING_MSMMU_TCU_QCH_PD_CTRL || off == XRING_MSMMU_TBU_QCH_PD_CTRL)
        r[(off >> 2) + 1u] = (val & XRING_MSMMU_QREQN_PD) ? XRING_MSMMU_QACCEPTN_PD : 0u;
}
static void stIdWr(void *ctx, uint32_t off, uint32_t val)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if ((off >> 2) < 64u) p->idRegs[off >> 2] = val;
}
static void stM1IdWr(void *ctx, uint32_t off, uint32_t val)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if ((off >> 2) < 32u) p->m1IdRegs[off >> 2] = val;
}
static int stBusClk(void *ctx, uint32_t id, bool en, uint64_t)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (en && !p->media2On) return -1;
    uint32_t b = (id == XRING_VCODEC_CLK_ACLK_MEDIA2_BUS) ? 1u :
                 ((id == XRING_VCODEC_CLK_MEDIA2_NOC_DATA) ? 2u : 4u);
    if (en) p->busMask |= b; else p->busMask &= ~b;
    return 0;
}
static int stFlowNs(void *ctx, uint32_t) { return reinterpret_cast<VirtCodecPlatform *>(ctx)->media2On ? 0 : -1; }
static int stTcu(void *ctx, bool on)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    int rc = xring_msmmu_qch_power_ctrl(stQchRd, stQchWr, p->tcuRegs, false, on, 64u);
    if (rc == 0) p->tcuOn = on;
    return rc;
}
static int stVencClk(void *ctx, uint32_t, bool en, uint64_t hz)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (en && hz == XRING_VCODEC_VENC_RATE_104M5_HZ) p->clk104Set = true;
    if (!en) p->clk104Set = false;
    return 0;
}
static int stXspReg(void *ctx, uint16_t pid, uint32_t rid, bool en)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (pid != XRING_VCODEC_FFA_XSP1_PART_ID || (en && !p->clk104Set)) return -9;
    struct XringVcodecFfaClient ffa;
    if (xring_vcodec_ffa_init(&ffa, stFfaSmc, p) != 0) return -8;
    return xring_vcodec_ffa_regulator(&ffa, rid, en, nullptr);
}
static int stLowTemp(void *, bool *lt) { *lt = false; return 0; }
static int stDvsVote(void *ctx, uint32_t, uint32_t, uint64_t hz)
{
    struct XringVcodecFfaClient ffa;
    if (xring_vcodec_ffa_init(&ffa, stFfaSmc, ctx) != 0) return -1;
    return xring_vcodec_ffa_clk_dvfs(&ffa, XRING_VCODEC_DVS_CFG_VENC, hz > XRING_VCODEC_VENC_RATE_104M5_HZ);
}
static int stTbu4(void *ctx, bool en, uint32_t sid, uint32_t ssid, uint32_t ssidv)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    int rc = xring_msmmu_qch_power_ctrl(stQchRd, stQchWr, p->tbuRegs, true, en, 64u);
    if (rc == 0 && en) xring_msmmu_program_sid_ports(stIdWr, p, XRING_MSMMU_MEDIA2_VENC, sid, ssid, ssidv);
    if (rc == 0) p->tbu4On = en;
    return rc;
}
static int stAxife(void *ctx) { return reinterpret_cast<VirtCodecPlatform *>(ctx)->vencOn ? 0 : -1; }
static uint32_t stCrgRd(void *ctx, uint32_t off)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (!p->media2On || p->busMask != 7u) { p->protFaults++; return 0xFFFFFFFFu; }
    if (off == XRING_VCODEC_M2_CRG_CLKGT0_RO) return 0x0000920Du;
    return 0x0000022Fu;
}
static uint32_t stProbeSmmuRd(void *ctx, uint32_t off)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (!p->media2On || !p->tcuOn) { p->protFaults++; return 0xFFFFFFFFu; }
    if (off == XRING_MSMMU_REG_IDR0) return XRING_MSMMU_IDR0_LIVE;
    if (off == XRING_MSMMU_REG_IDR1) return XRING_MSMMU_IDR1_LIVE;
    if (off == XRING_MSMMU_REG_IDR3) return XRING_MSMMU_IDR3_LIVE;
    if (off == XRING_MSMMU_REG_IDR5) return XRING_MSMMU_IDR5_LIVE;
    return 0u;
}
static uint32_t stVencRoRd(void *ctx, uint32_t off)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (!p->media2On || !p->vencOn || !p->tbu4On) { p->protFaults++; return 0xFFFFFFFFu; }
    if (off == XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_HW_ID) return XRING_VCODEC_VCMD_HW_ID_1_5_9;
    if (off == XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_REG_HW_ID) return 0x90001234u;
    if (off == XRING_VCODEC_VENC_OFF_AXIFE0 + XRING_VCODEC_AXIFE_REG_HWCFG) return 0x80000011u;
    return 0x5A000000u | (off >> 2);
}

/* Media1/VDEC GPC callbacks */
static uint32_t stM1CrgRd(void *ctx, uint32_t off)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (off == XRING_VCODEC_M1_CRG_INTR_PU_VDEC) return p->m1GpcIntr;
    return 0u;
}
static void stM1CrgWr(void *ctx, uint32_t off, uint32_t val)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (off == XRING_VCODEC_M1_CRG_DPU_DVFS_BYPASS) {
        p->dpuBypassActive = (val == 0x00010001u);
    } else if (off == XRING_VCODEC_M1_CRG_GPC_PU_REQ_VDEC) {
        p->m1GpcIntr = (val == XRING_VCODEC_M1_GPC_HIMASK_ENABLE)
                           ? XRING_VCODEC_M1_GPC_PWR_ON_DONE_BIT
                           : XRING_VCODEC_M1_GPC_PWR_OFF_DONE_BIT;
    } else if (off == XRING_VCODEC_M1_CRG_INTR_CLR_VDEC) {
        p->m1GpcIntr = 0u;
    }
}
static int stM1XspReg(void *ctx, uint16_t pid, uint32_t rid, bool en)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (pid != XRING_VCODEC_FFA_XSP1_PART_ID) return -1;
    if (rid == XRING_VCODEC_REG_MEDIA1_SUBSYS && !en) { p->media1OffVoted = true; return -9; }
    if (rid == XRING_VCODEC_REG_VDEC_SUBSYS) { p->vdecSubsysOn = en; return 0; }
    if (rid == XRING_VCODEC_REG_VDEC_CORE && en) { p->vdecCoreOn = true; return 0; }
    return -2;
}
static int stTbu0(void *ctx, bool en, uint32_t sid, uint32_t ssid, uint32_t ssidv)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    int rc = xring_msmmu_qch_power_ctrl(stQchRd, stQchWr, p->m1Tbu0Regs, true, en, 64u);
    if (rc == 0 && en) xring_msmmu_program_sid_ports(stM1IdWr, p, XRING_MSMMU_MEDIA1_VDEC, sid, ssid, ssidv);
    if (rc == 0) p->tbu0On = en;
    return rc;
}

struct VcodecSelftestWork {
    KernelDma16kPool dmaPool;
    VirtMmioSmmu vsmmu;
    VirtCodecPlatform plat;
    VirtCodecPlatform platFail;
    struct XringVcodecVencProbeResult probeRes;
    struct XringVcodecVencProbeResult failRes;
    struct XringVcodecBridge bridge;
    struct XringVcodecVdecPmFsm vdecFsm;
    uint32_t vdecCmdBuf[64];
};

static __attribute__((noinline)) int runKernelVcodecSelftest(uint32_t *passedOut)
{
    uint32_t passed = 0u;
    auto *w = reinterpret_cast<VcodecSelftestWork *>(IOMallocZeroData(sizeof(VcodecSelftestWork)));
    if (!w) {
        if (passedOut) *passedOut = 0u;
        return -1;
    }

    /* 1. Policy default-off + QEMU bypass + clamp */
    {
        struct XringVcodecPolicy pol;
        xring_vcodec_policy_init(&pol);
        bool ok = (pol.hw_mode == 0u) && !xring_vcodec_policy_allows_live_hw(&pol);
        xring_vcodec_policy_apply(&pol, 3u, 1u, 0u);
        ok = ok && !xring_vcodec_policy_allows_live_hw(&pol);
        xring_vcodec_policy_apply(&pol, 99u, 0u, 0u);
        ok = ok && (pol.hw_mode == 0u) && !xring_vcodec_policy_allows_live_hw(&pol);
        xring_vcodec_policy_apply(&pol, 3u, 0u, 0u);
        ok = ok && xring_vcodec_policy_allows_live_hw(&pol);
        if (ok) passed++;
    }

    /* 2. Hard SMC 0xC3000C00 block */
    {
        struct XringVcodecFfaClient ffa;
        uint64_t out[8];
        int rcInit = xring_vcodec_ffa_init(&ffa, stFfaSmc, &w->plat);
        uint32_t before = w->plat.rawSmcCalls;
        int rcBlk = xring_vcodec_smc_guarded_call(&ffa, XRING_VCODEC_SMC_FORBIDDEN_FLOWCTRL,
                                                  0x0Fu, 0, 0, 0, 0, 0, 0, out);
        if (rcInit == 0 && rcBlk == XRING_VCODEC_ERR_FORBIDDEN_SMC &&
            w->plat.rawSmcCalls == before && w->plat.smcC00Seen == 0u &&
            ffa.forbidden_smc_blocked == 1u) {
            passed++;
        }
    }

    /* 3. Media2 (VENC) & Media1 (VDEC) SMMU profiles + live IDR caps */
    {
        struct XringMsmmuProfile p2 = xring_msmmu_get_profile(XRING_MSMMU_MEDIA2_VENC);
        struct XringMsmmuProfile p1 = xring_msmmu_get_profile(XRING_MSMMU_MEDIA1_VDEC);
        struct XringMsmmuCaps caps;
        bool ok = (p2.sid == 4u && p2.ssid == 8u && p2.id_port_count == 3u) &&
                  (p1.sid == 2u && p1.ssid == 3u && p1.id_port_count == 2u) &&
                  (xring_msmmu_decode_caps(XRING_MSMMU_IDR0_LIVE, XRING_MSMMU_IDR1_LIVE,
                                           XRING_MSMMU_IDR3_LIVE, XRING_MSMMU_IDR5_LIVE, &caps) == 0) &&
                  !caps.cohacc && caps.gran16k && caps.oas_bits == 40u &&
                  (xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA2_VENC) == 0) &&
                  (xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA1_VDEC) == 0);
        if (ok) passed++;
    }

    /* 4. SMMU Wrapper Q-channel & VENC/VDEC SID/SSID port programming */
    {
        int r1 = xring_msmmu_qch_power_ctrl(stQchRd, stQchWr, w->plat.tcuRegs, false, true, 32u);
        int r2 = xring_msmmu_qch_power_ctrl(stQchRd, stQchWr, w->plat.tbuRegs, true, true, 32u);
        xring_msmmu_program_sid_ports(stIdWr, &w->plat, XRING_MSMMU_MEDIA2_VENC, 4u, 8u, 1u);
        xring_msmmu_program_sid_ports(stM1IdWr, &w->plat, XRING_MSMMU_MEDIA1_VDEC, 2u, 3u, 1u);
        bool ok = (r1 == 0 && r2 == 0) &&
                  (w->plat.idRegs[0x80u >> 2] == 4u && w->plat.idRegs[0x84u >> 2] == 8u &&
                   w->plat.idRegs[0x88u >> 2] == 1u && w->plat.idRegs[0xA0u >> 2] == 1u) &&
                  (w->plat.m1IdRegs[0x00u >> 2] == 2u && w->plat.m1IdRegs[0x04u >> 2] == 3u &&
                   w->plat.m1IdRegs[0x14u >> 2] == 1u);
        if (ok) passed++;
    }

    /* 5. Real 16 KiB <40-bit OAS DMA allocation + real ARMv8 dc cvac/dc civac + 16K LPAE + AFBC bit 38 */
    uint64_t *metaVa = nullptr, *workVa = nullptr;
    uint64_t metaPa = 0ULL, workPa = 0ULL;
    bool realDmaOk = (kernelDmaAlloc16k(&w->dmaPool, &metaVa, &metaPa) == 0) &&
                     (kernelDmaAlloc16k(&w->dmaPool, &workVa, &workPa) == 0);
    if (realDmaOk) {
        struct XringMsmmuPt16k pt;
        struct XringMsmmuPtOps ptOps = {
            kernelDmaAlloc16k, kernelDmaFree16k, kernelDmaPaToVa, arm64CacheCleanPoC
        };
        uint32_t cleansBefore = __atomic_load_n(&gRealCacheCleanOps, __ATOMIC_RELAXED);
        uint64_t walkedPa = 0ULL, walkedPte = 0ULL;
        bool ok = (xring_msmmu_pt16k_init(&pt, &ptOps, &w->dmaPool,
                                          XRING_MSMMU_PT16K_T0SZ_DEFAULT, 40u, false) == 0) &&
                  (xring_msmmu_pt16k_map_page(&pt, 0x100000000ULL, workPa,
                                              XRING_MSMMU_MAP_READ | XRING_MSMMU_MAP_WRITE | XRING_MSMMU_MAP_AFBC_SIDEBAND) == 0) &&
                  (xring_msmmu_pt16k_walk(&pt, 0x100000000ULL + 0x123ULL, &walkedPa, &walkedPte) == 0) &&
                  (walkedPa == ((workPa | (1ULL << 38)) + 0x123ULL)) &&
                  ((walkedPte & (1ULL << 38)) != 0ULL) &&
                  (xring_msmmu_pt16k_map_page(&pt, 0x080000000ULL, workPa,
                                              XRING_MSMMU_MAP_READ | XRING_MSMMU_MAP_WRITE) ==
                   XRING_MSMMU_ERR_IOVA_FENCE) &&
                  (xring_msmmu_pt16k_unmap_page(&pt, 0x100000000ULL) == 0) &&
                  (__atomic_load_n(&gRealCacheCleanOps, __ATOMIC_RELAXED) > cleansBefore);
        if (ok) passed++;
    }

    /* 6. media2_smmu HW enable/disable + Context init + map_sg/unmap_sg + EVTQ fault decode */
    bool bridgeReady = false;
    if (realDmaOk) {
        auto *mb = reinterpret_cast<uint8_t *>(metaVa);
        auto *steTbl = reinterpret_cast<struct XringMsmmuSte *>(mb + 0x0000u);
        auto *cdTbl = reinterpret_cast<struct XringMsmmuCd *>(mb + 0x0400u);
        auto *cmdqBuf = reinterpret_cast<struct XringMsmmuCmd *>(mb + 0x1000u);
        auto *evtqBuf = reinterpret_cast<struct XringMsmmuEvtRaw *>(mb + 0x2000u);

        struct XringMsmmuHwOps hops = { stSmmuRd32, stSmmuWr32, stSmmuWr64 };
        struct XringMsmmuHwEnableCfg ecfg;
        memset(&ecfg, 0, sizeof(ecfg));
        ecfg.strtab_base_pa = metaPa + 0x0000u;
        ecfg.strtab_log2size = 4u;
        ecfg.cmdq_base_pa = metaPa + 0x1000u;
        ecfg.cmdq_log2size = 5u;
        ecfg.cmdq_entries = cmdqBuf;
        ecfg.cache_clean = arm64CacheCleanPoC;
        ecfg.evtq_base_pa = metaPa + 0x2000u;
        ecfg.evtq_log2size = 5u;
        ecfg.cohacc = false;
        ecfg.poll_limit = 64u;

        struct XringVcodecBridgeInitParams bip;
        memset(&bip, 0, sizeof(bip));
        bip.engine = XRING_VCODEC_ENGINE_VENC;
        bip.vcmd_slots = 16u;
        bip.smmu_params.inst = XRING_MSMMU_MEDIA2_VENC;
        bip.smmu_params.asid = 1u;
        bip.smmu_params.cohacc = false;
        bip.smmu_params.ste_slot = &steTbl[4];
        bip.smmu_params.cd_table = cdTbl;
        bip.smmu_params.cd_table_pa = metaPa + 0x0400u;
        bip.smmu_params.cmdq_entries = cmdqBuf;
        bip.smmu_params.cmdq_base_pa = metaPa + 0x1000u;
        bip.smmu_params.cmdq_log2_entries = 5u;
        bip.smmu_params.evtq_entries = evtqBuf;
        bip.smmu_params.evtq_base_pa = metaPa + 0x2000u;
        bip.smmu_params.evtq_log2_entries = 5u;
        bip.smmu_params.pt_ops.alloc_table = kernelDmaAlloc16k;
        bip.smmu_params.pt_ops.free_table = kernelDmaFree16k;
        bip.smmu_params.pt_ops.pa_to_va = kernelDmaPaToVa;
        bip.smmu_params.pt_ops.cache_clean = arm64CacheCleanPoC;
        bip.smmu_params.pt_ctx = &w->dmaPool;
        bip.smmu_params.q_ops.rd32 = stSmmuRd32;
        bip.smmu_params.q_ops.wr32 = stSmmuWr32;
        bip.smmu_params.q_ops.cache_clean = arm64CacheCleanPoC;
        bip.smmu_params.q_ops.cache_inval = arm64CacheInvalPoC;
        bip.smmu_params.q_ctx = &w->vsmmu;
        bip.smmu_params.cache_clean = arm64CacheCleanPoC;
        bip.smmu_params.cache_inval = arm64CacheInvalPoC;
        bip.smmu_params.cache_ctx = nullptr;

        uint64_t tmpIova = 0ULL;
        struct XringMsmmuEvtDecoded ev;
        memset(&ev, 0, sizeof(ev));

        /* Verify 128 KiB media2_smmu window covers Page 1 EVTQ_PROD (0x100A8) & EVTQ_CONS (0x100AC) */
        bool winBoundsOk = (kMedia2SmmuMapSize == 0x20000u) &&
                           (XRING_MSMMU_REG_EVTQ_PROD + 4u <= kMedia2SmmuMapSize) &&
                           (XRING_MSMMU_REG_EVTQ_CONS + 4u <= kMedia2SmmuMapSize);

        bool ok = winBoundsOk &&
                  (xring_msmmu_hw_enable(&hops, &w->vsmmu, &ecfg) == 0) &&
                  (xring_vcodec_bridge_init(&w->bridge, &bip) == 0) &&
                  (w->bridge.smmu.smmu_cmds_issued == 4u) &&
                  (xring_msmmu_ctx_map_sg(&w->bridge.smmu, &workPa, 1u,
                                          XRING_MSMMU_MAP_READ | XRING_MSMMU_MAP_WRITE, &tmpIova) == 0);
        if (ok) {
            /* Inject synthetic EVTQ fault AFTER hw_enable() resets EVTQ_PROD/CONS to 0 */
            memset(&evtqBuf[0], 0, sizeof(evtqBuf[0]));
            evtqBuf[0].dw[0] = (uint64_t)XRING_MSMMU_EVT_F_TRANSLATION |
                               XRING_MSMMU_EVTQ_0_SSV | (8ULL << 12) | (4ULL << 32);
            evtqBuf[0].dw[2] = 0x100040000ULL;
            arm64CacheCleanPoC(nullptr, &evtqBuf[0], sizeof(evtqBuf[0]));
            w->vsmmu.evtqProd = 1u;

            ok = (xring_msmmu_evtq_pop(&w->bridge.smmu.evtq, &ev) == 0) &&
                 (w->vsmmu.evtqCons == 1u) &&
                 (ev.event_id == XRING_MSMMU_EVT_F_TRANSLATION && ev.sid == 4u && ev.ssid == 8u && ev.ssidv) &&
                 (xring_msmmu_ctx_unmap(&w->bridge.smmu, tmpIova) == 0) &&
                 (xring_msmmu_hw_disable(&hops, &w->vsmmu, 64u) == 0);
        }
        if (ok) {
            passed++;
            bridgeReady = true;
        }
    }

    /* 7. Virtual Media2/VENC Probe 2 + Rollback (0 SMC 0xC3000C00, 0 unpowered faults) */
    {
        memset(&w->plat, 0, sizeof(w->plat));
        struct XringVcodecVencProbeOps pops;
        memset(&pops, 0, sizeof(pops));
        pops.preflight.vote_mng_rd32 = stVoteRd;
        pops.preflight.dvs_media_rd32 = stDvsRd;
        pops.preflight.smc = stFfaSmc;
        pops.preflight.smc_ctx = &w->plat;
        pops.preflight.ctx = &w->plat;
        pops.pm_ops.vote_mng_rd32 = stVoteRd;
        pops.pm_ops.vote_mng_wr32 = stVoteWr;
        pops.pm_ops.media2_bus_clk_ctrl = stBusClk;
        pops.pm_ops.ns_flowctrl_cfg = stFlowNs;
        pops.pm_ops.smmu_tcu_ctrl = stTcu;
        pops.pm_ops.venc_clk_ctrl = stVencClk;
        pops.pm_ops.venc_xsp_regulator = stXspReg;
        pops.pm_ops.dvs_read_lowtemp = stLowTemp;
        pops.pm_ops.dvs_vote_rate = stDvsVote;
        pops.pm_ops.smmu_tbu4_ctrl = stTbu4;
        pops.pm_ops.axife_flush = stAxife;
        pops.pm_ctx = &w->plat;
        pops.media2_crg_rd32 = stCrgRd;
        pops.smmu_rd32 = stProbeSmmuRd;
        pops.venc_rd32 = stVencRoRd;
        pops.ro_ctx = &w->plat;

        int rcOk = xring_vcodec_run_venc_probe(&pops, &w->probeRes);
        w->platFail.failXspVenc = true;
        pops.preflight.smc_ctx = &w->platFail; pops.preflight.ctx = &w->platFail;
        pops.pm_ctx = &w->platFail; pops.ro_ctx = &w->platFail;
        int rcFail = xring_vcodec_run_venc_probe(&pops, &w->failRes);

        bool ok = (rcOk == 0 && w->probeRes.powered_off_clean &&
                   w->probeRes.smmu_idr_exact_match && w->probeRes.vcmd_id.valid &&
                   w->probeRes.vce_id.valid && w->plat.protFaults == 0u && w->plat.smcC00Seen == 0u &&
                   !w->plat.media2On && !w->plat.vencOn) &&
                  (rcFail == -12 && w->failRes.powered_off_clean &&
                   !w->platFail.media2On && w->platFail.protFaults == 0u);
        if (ok) passed++;
    }

    /* 8. Virtual Media1/VDEC GPC FSM + preserve_media1_display=true + VC9000D + RREG probe checks */
    {
        struct XringVcodecVdecPmOps vops;
        memset(&vops, 0, sizeof(vops));
        vops.media1_crg_rd32 = stM1CrgRd;
        vops.media1_crg_wr32 = stM1CrgWr;
        vops.xsp_regulator = stM1XspReg;
        vops.smmu_tbu0_ctrl = stTbu0;
        uint32_t buildOff = 0u, rregBytes = 0u;
        struct XringVcodecVcdHwIdInfo vcdId;
        bool ok = (xring_vcodec_vdec_pm_init(&w->vdecFsm, &vops, &w->plat, true) == 0) &&
                  (xring_vcodec_vdec_pm_power_on(&w->vdecFsm) == 0) &&
                  xring_vcodec_vdec_mmio_allowed(&w->vdecFsm) &&
                  w->plat.dpuBypassActive && w->plat.tbu0On &&
                  (xring_vcodec_vdec_pm_power_off(&w->vdecFsm) == 0) &&
                  !w->plat.dpuBypassActive && !w->plat.tbu0On && !w->plat.media1OffVoted &&
                  (xring_vcodec_validate_submod_offset(XRING_VCODEC_ENGINE_VDEC, XRING_VCODEC_SUBMOD_MAIN,
                                                       XRING_VCODEC_VCD_SWREG_BUILD_ID * 4u, &buildOff) == 0) &&
                  (buildOff == 0x0CD4u) &&
                  (xring_vcodec_decode_vcd_hw_id(0x90012010u, &vcdId) == 0 && vcdId.valid) &&
                  (xring_vcodec_build_vdec_rreg_probe_cmdbuf(w->vdecCmdBuf, sizeof(w->vdecCmdBuf),
                                                             0x104001000ULL, &rregBytes) == 0) &&
                  (rregBytes == 56u);
        if (ok) passed++;
    }

    /* 9. Dual VCMD builder/verifier + VENC chained submit/complete + VDEC cmdbuf */
    if (bridgeReady) {
        auto *wb = reinterpret_cast<uint8_t *>(workVa);
        auto *cb0 = reinterpret_cast<uint32_t *>(wb + 0x0000u);
        auto *cb1 = reinterpret_cast<uint32_t *>(wb + 0x0800u);
        auto *st0 = wb + 0x2000u;
        uint64_t workIova = 0ULL;
        uint16_t id0 = 0u, id1 = 0u;
        uint32_t b0 = 0u, b1 = 0u, done = 0u, vdecBytes = 0u;
        uint32_t invalsBefore = __atomic_load_n(&gRealCacheInvalOps, __ATOMIC_RELAXED);

        bool ok = (xring_msmmu_ctx_map_sg(&w->bridge.smmu, &workPa, 1u,
                                          XRING_MSMMU_MAP_READ | XRING_MSMMU_MAP_WRITE, &workIova) == 0);
        if (ok) {
            struct XringVcodecVencJob j0 = {
                workIova, 16384ULL, workIova, 8192ULL, workIova + 0x1000u, 4096ULL,
                workIova + 0x2000u, cb0, workIova, 2048u
            };
            struct XringVcodecVencJob j1 = {
                workIova, 16384ULL, workIova, 8192ULL, workIova + 0x1000u, 4096ULL,
                workIova + 0x2800u, cb1, workIova + 0x0800u, 2048u
            };
            struct XringVcodecVdecJob jd = {
                workIova, 4096ULL, workIova + 0x1000u, 4096ULL, workIova + 0x2000u,
                w->vdecCmdBuf, workIova + 0x3000u, sizeof(w->vdecCmdBuf)
            };
            ok = (xring_vcodec_bridge_submit_venc(&w->bridge, &j0, &id0, &b0) == 0) &&
                 (xring_vcodec_bridge_submit_venc(&w->bridge, &j1, &id1, &b1) == 0) &&
                 ((cb0[w->bridge.vcmd_ring.slots[id0].jmp_word_off] & XRING_VCODEC_VCMD_JMP_RDY_BIT) != 0u) &&
                 (xring_vcodec_bridge_complete(&w->bridge, XRING_VCODEC_VCMD_IRQ_END, 2u,
                                               st0, 256u, wb + 0x1000u, 256u, &done) == 0) &&
                 (done == 2u) &&
                 (__atomic_load_n(&gRealCacheInvalOps, __ATOMIC_RELAXED) > invalsBefore) &&
                 (xring_vcodec_build_vdec_cmdbuf(&jd, &vdecBytes) == 0) &&
                 (vdecBytes > 0u);
            (void)xring_msmmu_ctx_unmap(&w->bridge.smmu, workIova);
        }
        if (ok) passed++;
    }

    /* 10. Freestanding single-line diag.vcodec formatter */
    {
        struct XringVcodecDiagSnap snap;
        memset(&snap, 0, sizeof(snap));
        snap.hw_mode = 0u;
        snap.is_qemu = (gIsQemu != 0u);
        snap.selftest_ok = true;
        snap.vdec_display_preserved = true;
        char line[320];
        size_t n = xring_vcodec_format_diag_line(&snap, line, sizeof(line));
        bool noCrLf = (n > 20u && n < sizeof(line) && line[n] == '\0');
        for (size_t i = 0u; i < n && noCrLf; ++i) {
            if (line[i] == '\r' || line[i] == '\n') noCrLf = false;
        }
        auto hasSubstr = [](const char *hay, const char *ndl) -> bool {
            if (!hay || !ndl) return false;
            size_t nl = strlen(ndl);
            if (nl == 0u) return true;
            for (const char *p = hay; *p != '\0'; ++p) {
                if (strncmp(p, ndl, nl) == 0) return true;
            }
            return false;
        };
        if (noCrLf && hasSubstr(line, "vcodec.hw=0") && hasSubstr(line, "m1disp=1") &&
            hasSubstr(line, "smcC00=0")) {
            passed++;
        }
    }

    kernelDmaReleaseAll(&w->dmaPool);
    IOFreeData(w, sizeof(VcodecSelftestWork));

    if (passedOut) *passedOut = passed;
    return (passed == 10u) ? 0 : -2;
}

} // namespace

/* ============================================================================
 * Public extern "C" Entrypoints (violin-driver-plugin-v1 + VTPV Hook)
 * ============================================================================ */

extern "C" {

int xring_vcodec_selftest(uint32_t *passed_out)
{
    IOLock *lk = ensureVcodecLock();
    if (lk) IOLockLock(lk);
    ensureBootArgsParsedLocked();
    if (lk) IOLockUnlock(lk);

    uint32_t passed = 0u;
    int rc = runKernelVcodecSelftest(&passed);
    uint32_t ok = (rc == 0 && passed == 10u) ? 1u : 0u;
    __atomic_store_n(&xring_vcodec_selftest_ok, ok, __ATOMIC_RELEASE);
    if (passed_out) {
        *passed_out = passed;
    }
    return rc;
}

int xring_vcodec_boot_init(void)
{
    IOLock *lk = ensureVcodecLock();
    if (lk) IOLockLock(lk);

    xring_vcodec_policy_init(&gPolicy);
    uint32_t argHw = 0u, argQemu = 0u;
    (void)PE_parse_boot_argn("vcodec-hw", &argHw, sizeof(argHw));
    (void)PE_parse_boot_argn("violin_qemu", &argQemu, sizeof(argQemu));
    gIsQemu = (argQemu != 0u) ? 1u : 0u;
    gBootArgsParsed = true;
    xring_vcodec_policy_apply(&gPolicy, argHw, argQemu, 0u);
    __atomic_store_n(&violin_knob_vcodec_hw, gPolicy.hw_mode, __ATOMIC_RELEASE);
    gActiveMode = 0u;

    if (xring_vcodec_policy_allows_live_hw(&gPolicy)) {
        if (gPolicy.hw_mode == XRING_VCODEC_HW_RO_PREFLIGHT) {
            (void)runLiveMode1PreflightLocked();
            gActiveMode = XRING_VCODEC_HW_RO_PREFLIGHT;
        } else if (gPolicy.hw_mode == XRING_VCODEC_HW_PROBE_CYCLE) {
            (void)runLiveMode2ProbeLocked();
            gActiveMode = XRING_VCODEC_HW_PROBE_CYCLE;
        } else if (gPolicy.hw_mode == XRING_VCODEC_HW_BRIDGE_ACTIVE) {
            if (bringUpLiveMode3BridgeLocked() == 0) {
                gActiveMode = XRING_VCODEC_HW_BRIDGE_ACTIVE;
            }
        } else if (gPolicy.hw_mode == XRING_VCODEC_HW_VDEC_RO_PROBE) {
            if (runLiveMode4VdecProbeLocked() == 0) {
                gActiveMode = XRING_VCODEC_HW_VDEC_RO_PROBE;
            }
        } else if (gPolicy.hw_mode == XRING_VCODEC_HW_VDEC_VCMD_DMA) {
            if (runLiveMode5VdecVcmdDmaLocked() == 0) {
                gActiveMode = XRING_VCODEC_HW_VDEC_VCMD_DMA;
            }
        }
    }

    uint32_t mode = gActiveMode;
    uint32_t qemu = gIsQemu;
    uint32_t smcBlk = __atomic_load_n(&gSmcC00Blocked, __ATOMIC_RELAXED);
    uint32_t mmio = __atomic_load_n(&gHwMmioTouches, __ATOMIC_RELAXED);
    if (lk) IOLockUnlock(lk);

    kprintf("[XRING_VCODEC] init mode=%u qemu=%u m1disp=1 smcC00=%u mmio=%u\n",
            mode, qemu, smcBlk, mmio);
    return 0;
}

int xring_vcodec_apply_runtime_knob(void)
{
    IOLock *lk = ensureVcodecLock();
    if (lk) IOLockLock(lk);
    ensureBootArgsParsedLocked();

    uint32_t req = __atomic_load_n(&violin_knob_vcodec_hw, __ATOMIC_ACQUIRE);
    if (req > static_cast<uint32_t>(XRING_VCODEC_HW_VDEC_VCMD_DMA)) {
        req = 0u;
        __atomic_store_n(&violin_knob_vcodec_hw, 0u, __ATOMIC_RELEASE);
    }

    if (gIsQemu != 0u) {
        gActiveMode = 0u;
        if (lk) IOLockUnlock(lk);
        kprintf("[XRING_VCODEC] knob vcodec.hw=%u skipped (qemu=1, mmio=0)\n", req);
        return 0;
    }

    int rc = 0;
    if (req == static_cast<uint32_t>(XRING_VCODEC_HW_OFF)) {
        teardownLiveBridgeLocked();
        gActiveMode = 0u;
    } else if (req == static_cast<uint32_t>(XRING_VCODEC_HW_RO_PREFLIGHT)) {
        teardownLiveBridgeLocked();
        rc = runLiveMode1PreflightLocked();
        gActiveMode = (rc == 0) ? 1u : 0u;
    } else if (req == static_cast<uint32_t>(XRING_VCODEC_HW_PROBE_CYCLE)) {
        teardownLiveBridgeLocked();
        rc = runLiveMode2ProbeLocked();
        gActiveMode = (rc == 0) ? 2u : 0u;
    } else if (req == static_cast<uint32_t>(XRING_VCODEC_HW_BRIDGE_ACTIVE)) {
        rc = bringUpLiveMode3BridgeLocked();
        gActiveMode = (rc == 0) ? 3u : 0u;
    } else if (req == static_cast<uint32_t>(XRING_VCODEC_HW_VDEC_RO_PROBE)) {
        teardownLiveBridgeLocked();
        rc = runLiveMode4VdecProbeLocked();
        gActiveMode = (rc == 0) ? 4u : 0u;
    } else if (req == static_cast<uint32_t>(XRING_VCODEC_HW_VDEC_VCMD_DMA)) {
        teardownLiveBridgeLocked();
        rc = runLiveMode5VdecVcmdDmaLocked();
        gActiveMode = (rc == 0) ? 5u : 0u;
    }

    if (lk) IOLockUnlock(lk);

    /* Keep vtpv.enable strictly independent (default OFF) so hardware vcodec.hw
     * probing never silently publishes AppleVideoToolboxParavirtualizationDriver
     * to Safari/Bilibili decode daemons. */
    return rc;
}

size_t xring_vcodec_format_diag(char *out, size_t cap)
{
    struct XringVcodecDiagSnap snap;
    memset(&snap, 0, sizeof(snap));

    IOLock *lk = ensureVcodecLock();
    if (lk) IOLockLock(lk);
    ensureBootArgsParsedLocked();
    snap.hw_mode = gActiveMode;
    snap.is_qemu = (gIsQemu != 0u);
    snap.selftest_ok = (__atomic_load_n(&xring_vcodec_selftest_ok, __ATOMIC_ACQUIRE) != 0u);
    snap.preflight_ok = gPreflightOk;
    snap.venc_probe_ok = gVencProbeOk;
    snap.hw_bridge_ready = gHwBridgeReady;
    snap.vdec_display_preserved = true;
    snap.smc_c00_blocked = __atomic_load_n(&gSmcC00Blocked, __ATOMIC_RELAXED);
    snap.hw_mmio_touches = __atomic_load_n(&gHwMmioTouches, __ATOMIC_RELAXED);
    snap.smmu_idr0 = gLastIdr0;
    snap.smmu_idr5 = gLastIdr5;
    snap.vcmd_hw_id = gLastVcmdId;
    snap.vce_hw_id = gLastVceId;
    snap.jobs_submitted = gHwJobsSubmitted;
    snap.jobs_completed = gHwJobsCompleted;
    snap.cache_clean_ops = __atomic_load_n(&gRealCacheCleanOps, __ATOMIC_RELAXED);
    snap.cache_inval_ops = __atomic_load_n(&gRealCacheInvalOps, __ATOMIC_RELAXED);
    snap.dma_loopback_ok = gHwDmaLoopbackOk;
    snap.last_fail_stage = gLastFailStage;
    snap.last_fail_rc = gLastFailRc;
    snap.last_smmu_cr0 = gLastSmmuCr0;
    snap.last_smmu_cons = gLastSmmuCons;
    snap.last_smmu_gerr = gLastSmmuGerr;
    snap.last_vote_ack = gLastVoteAck;
    snap.last_vote_msg2 = gLastVoteMsg2;
    snap.vcd_hw_id = gLastVcdId;
    snap.vcd_build_id = gLastVcdBuildId;
    snap.vdec_dma_mode = gLastVdecDmaMode;
    if (lk) IOLockUnlock(lk);

    return xring_vcodec_format_diag_line(&snap, out, cap);
}

int xring_vcodec_vt_hw_ready(void)
{
    IOLock *lk = ensureVcodecLock();
    if (lk) IOLockLock(lk);
    ensureBootArgsParsedLocked();
    int ready = (gIsQemu == 0u &&
                 gActiveMode == static_cast<uint32_t>(XRING_VCODEC_HW_BRIDGE_ACTIVE) &&
                 gHwBridgeReady && gLiveHw != nullptr) ? 1 : 0;
    if (lk) IOLockUnlock(lk);
    return ready;
}

int xring_vcodec_vt_submit_surface_frame(uint64_t y_pa,
                                         uint64_t uv_pa,
                                         uint32_t width,
                                         uint32_t height,
                                         uint32_t codec_fourcc,
                                         uint32_t *out_cmdbuf_id)
{
    (void)codec_fourcc;
    if (y_pa == 0ULL || uv_pa == 0ULL || width < 16u || height < 16u) {
        return -1;
    }
    if (y_pa >= (1ULL << 40) || uv_pa >= (1ULL << 40)) {
        return -2;
    }
    IOLock *lk = ensureVcodecLock();
    if (lk) IOLockLock(lk);
    ensureBootArgsParsedLocked();

    if (gIsQemu != 0u || !gHwBridgeReady || !gLiveHw ||
        gActiveMode != static_cast<uint32_t>(XRING_VCODEC_HW_BRIDGE_ACTIVE)) {
        if (lk) IOLockUnlock(lk);
        return -3;
    }

    uint64_t yPage = y_pa & ~XRING_MSMMU_PAGE_MASK_16K;
    uint64_t uvPage = uv_pa & ~XRING_MSMMU_PAGE_MASK_16K;
    uint64_t yIova = 0ULL, uvIova = 0ULL;
    int rc = xring_msmmu_ctx_map_sg(&gLiveHw->bridge.smmu, &yPage, 1u, XRING_MSMMU_MAP_READ, &yIova);
    if (rc == 0) {
        rc = xring_msmmu_ctx_map_sg(&gLiveHw->bridge.smmu, &uvPage, 1u, XRING_MSMMU_MAP_READ, &uvIova);
        if (rc == 0) {
            rc = xring_msmmu_cmdq_wait_drained(&gLiveHw->bridge.smmu.cmdq, 5000u, liveUdelay, gLiveHw);
            if (rc != 0) {
                (void)xring_msmmu_ctx_unmap(&gLiveHw->bridge.smmu, uvIova);
            }
        }
        if (rc != 0) {
            (void)xring_msmmu_ctx_unmap(&gLiveHw->bridge.smmu, yIova);
        }
    }
    if (rc != 0) {
        if (lk) IOLockUnlock(lk);
        return -4;
    }

    auto *workBase = reinterpret_cast<uint8_t *>(gLiveHw->workVa);
    struct XringVcodecVencJob job;
    job.in_y_iova = yIova + (y_pa & XRING_MSMMU_PAGE_MASK_16K);
    job.in_y_size = XRING_MSMMU_PAGE_SIZE_16K - (y_pa & XRING_MSMMU_PAGE_MASK_16K);
    job.in_uv_iova = uvIova + (uv_pa & XRING_MSMMU_PAGE_MASK_16K);
    job.in_uv_size = XRING_MSMMU_PAGE_SIZE_16K - (uv_pa & XRING_MSMMU_PAGE_MASK_16K);
    job.out_bs_iova = gLiveHw->outBsIova;
    job.out_bs_size = 4u * XRING_MSMMU_PAGE_SIZE_16K;
    job.status_iova = gLiveHw->statusBufIova;
    job.cmdbuf_va = reinterpret_cast<uint32_t *>(workBase);
    job.cmdbuf_iova = gLiveHw->cmdBufIova;
    job.cmdbuf_cap_bytes = 2048u;

    uint16_t cmdId = 0u;
    uint32_t cmdBytes = 0u;
    rc = xring_vcodec_vcmd_ring_reserve(&gLiveHw->bridge.vcmd_ring, &cmdId);
    if (rc == 0) {
        rc = xring_vcodec_build_venc_dma_roundtrip_cmdbuf(&job, &cmdBytes);
        if (rc != 0) {
            gLiveHw->bridge.vcmd_ring.slots[cmdId].state = 0u;
        }
    }
    if (rc == 0) {
        /* Clean CMDBUF to PoC (COHACC=0) and record in VCMD ring */
        arm64CacheCleanPoC(nullptr, job.cmdbuf_va, cmdBytes);
        rc = xring_vcodec_vcmd_ring_submit(&gLiveHw->bridge.vcmd_ring, cmdId,
                                           job.cmdbuf_va, job.cmdbuf_iova,
                                           cmdBytes, UINT32_MAX, nullptr);
        if (rc != 0) {
            gLiveHw->bridge.vcmd_ring.slots[cmdId].state = 0u;
        }
    }
    if (rc == 0) {
        gLiveHw->bridge.jobs_submitted++;
        gHwJobsSubmitted++;
        gLiveHw->rdyCmdbufCount++;
        /* Exact vcmdregistertable.h offsets: +0x50 LSB, +0x54 MSB, +0x58 LEN, +0x68 ID, +0x60 RDY, +0x40 START */
        winWr32(&gLiveHw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ADDR_LSB,
                static_cast<uint32_t>(gLiveHw->cmdBufIova & 0xFFFFFFFFULL));
        winWr32(&gLiveHw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ADDR_MSB,
                static_cast<uint32_t>(gLiveHw->cmdBufIova >> 32));
        winWr32(&gLiveHw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_LENGTH, cmdBytes / 8u);
        winWr32(&gLiveHw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ID, static_cast<uint32_t>(cmdId));
        winWr32(&gLiveHw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_RDY_CNT, gLiveHw->rdyCmdbufCount);
        winWr32(&gLiveHw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 1u);

        uint32_t irqStat = 0u;
        for (uint32_t poll = 0u; poll < 500u; ++poll) {
            irqStat = winRd32(&gLiveHw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS);
            if ((irqStat & 0x1Fu) != 0u) {
                winWr32(&gLiveHw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS, irqStat & 0x1Fu);
                break;
            }
            IODelay(20u);
        }
        uint32_t hwCnt = winRd32(&gLiveHw->venc0, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_CNT);
        uint32_t done = 0u;
        (void)xring_vcodec_bridge_complete(&gLiveHw->bridge, irqStat, hwCnt,
                                           workBase + 0x2000u, 256u,
                                           gLiveHw->outBsVas[0], 4096u, &done);
        gHwJobsCompleted += done;
        /* Drain any media2_smmu EVTQ faults for diagnostic visibility */
        struct XringMsmmuEvtDecoded ev;
        for (uint32_t e = 0u; e < 4u; ++e) {
            if (xring_msmmu_evtq_pop(&gLiveHw->bridge.smmu.evtq, &ev) != XRING_MSMMU_OK) {
                break;
            }
            kprintf("[XRING_VCODEC] media2_smmu evt=0x%02x sid=%u ssid=%u(v=%u) iova=0x%llx\n",
                    static_cast<unsigned>(ev.event_id), ev.sid, ev.ssid, ev.ssidv ? 1u : 0u,
                    static_cast<unsigned long long>(ev.iova));
        }
        if (out_cmdbuf_id) *out_cmdbuf_id = static_cast<uint32_t>(cmdId);
    }

    (void)xring_msmmu_ctx_unmap(&gLiveHw->bridge.smmu, uvIova);
    (void)xring_msmmu_ctx_unmap(&gLiveHw->bridge.smmu, yIova);

    if (lk) IOLockUnlock(lk);
    return rc;
}

void xring_vcodec_get_hw_stats(uint32_t *out_mode,
                               uint32_t *out_hw_ready,
                               uint32_t *out_jobs_submitted,
                               uint32_t *out_jobs_done,
                               uint32_t *out_smc_blocked)
{
    IOLock *lk = ensureVcodecLock();
    if (lk) IOLockLock(lk);
    ensureBootArgsParsedLocked();
    if (out_mode) *out_mode = gActiveMode;
    if (out_hw_ready) *out_hw_ready = gHwBridgeReady ? 1u : 0u;
    if (out_jobs_submitted) *out_jobs_submitted = gHwJobsSubmitted;
    if (out_jobs_done) *out_jobs_done = gHwJobsCompleted;
    if (out_smc_blocked) *out_smc_blocked = __atomic_load_n(&gSmcC00Blocked, __ATOMIC_RELAXED);
    if (lk) IOLockUnlock(lk);
}

} // extern "C"
