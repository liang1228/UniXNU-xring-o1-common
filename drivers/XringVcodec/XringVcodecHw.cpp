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
#include "XringVdecH264IdrCore.h"
#include "XringD5500AbiCore.h"
#include "XringVdecH264Core.h"
#include "XringVdecHevcCore.h"
#include "XringHevcTestVectors.h"

extern "C" {
void kprintf(const char *fmt, ...);
int snprintf(char *buf, size_t size, const char *fmt, ...);
extern void __attribute__((weak)) xring_vcodec_d5500_boot_hook(uint32_t arg_enable, uint32_t is_qemu);
extern void __attribute__((weak)) xring_vcodec_d5500_get_stats(
    uint32_t *out_enabled, uint32_t *out_published,
    uint32_t *out_sessions, uint32_t *out_frames_ok,
    uint32_t *out_frames_err, int32_t *out_last_err);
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
int xring_vcodec_d5500_hw_acquire(uint32_t *out_vcd_id, uint32_t *out_vcd_bld);
int xring_vcodec_d5500_hw_exec_vcmd(uint64_t cmd_pa, uint32_t cmd_bytes,
                                    uint64_t status_pa, uint32_t *status_va,
                                    uint32_t *out_sw1, uint32_t *out_irq,
                                    uint32_t *out_cycles, uint32_t *out_dt_us);
int xring_vcodec_d5500_hw_release(void);
uint32_t xring_vcodec_is_qemu(void);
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
static bool gS2a1Ran = false;
static bool gS2a1Pass = false;
static bool gS2a1CrcMatch = false;
static uint32_t gS2a1DecSwreg1 = 0u;
static uint32_t gS2a1YCrc32 = 0u;
static uint32_t gS2a1UvCrc32 = 0u;
static uint32_t gS2a1Nv12Crc32 = 0u;
static uint32_t gS2a1DtUs = 0u;
static int32_t gS2a1Err = 0;
static bool gS2bRan = false;
static uint8_t gS2bMode = 0u;
static bool gS2bPass = false;
static bool gS2bCrcMatch = false;
static uint32_t gS2bDecSwreg1 = 0u;
static uint32_t gS2bYCrc32 = 0u;
static uint32_t gS2bUvCrc32 = 0u;
static uint32_t gS2bFullCrc32 = 0u;
static uint32_t gS2bDtUs = 0u;
static int32_t gS2bErr = 0;

static inline uint64_t arm64ReadCntpct(void)
{
    uint64_t v = 0ULL;
    __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v));
    return v;
}

static inline uint64_t arm64ReadCntfrq(void)
{
    uint64_t v = 0ULL;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}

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
    /* Allocate directly within <40-bit SMMU OAS to avoid vm_page_find_contiguous / zone_gc
     * stalls on fragmented low physical memory (all XRING O1 VDEC/VENC/SMMU DMA is 40-bit). */
    IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        opts,
        XRING_MSMMU_PAGE_SIZE_16K,
        ((1ULL << 40) - 1ULL) & ~0x3FFFULL);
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
    uint32_t lastTbu0Cg;
    uint32_t lastTbu0Pd;
    uint32_t lastTcuCg;
    uint32_t lastTcuPd;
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
        return xring_msmmu_qch_power_ctrl_ex(liveVdecTcuRd32, liveVdecTcuWr32, ctx, false, true,
                                             1000u, liveVdecUdelay, ctx,
                                             &hw->lastTcuCg, &hw->lastTcuPd);
    }
    if (hw->tcuWasAlreadyOn) return 0;
    return xring_msmmu_qch_power_ctrl_ex(liveVdecTcuRd32, liveVdecTcuWr32, ctx, false, false,
                                         1000u, liveVdecUdelay, ctx,
                                         &hw->lastTcuCg, &hw->lastTcuPd);
}

static int liveVdecTbu0Ctrl(void *ctx, bool enable, uint32_t sid, uint32_t ssid, uint32_t ssidv)
{
    auto *hw = reinterpret_cast<LiveVdecHwState *>(ctx);
    uint32_t *cgOut = hw ? &hw->lastTbu0Cg : nullptr;
    uint32_t *pdOut = hw ? &hw->lastTbu0Pd : nullptr;
    int rc = xring_msmmu_qch_power_ctrl_ex(liveVdecTbu0Rd32, liveVdecTbu0Wr32, ctx, true, enable,
                                           1000u, liveVdecUdelay, ctx, cgOut, pdOut);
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
    /* Exact Android xring_vdec.ko vcmd_reset_asic@0x4e98 sequence:
     * INT_CTL=0, CONTROL=RESET_CORE(0x4) + poll self-clear, W1C INT_STATUS,
     * EXE_CNT=0, EXT_INT_GATE=0x0000FFFF. NEVER zero 0x70..0x74 (VCARB regs)! */
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_CTL, 0x0u);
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
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXT_INT_GATE, 0x0000FFFFu);
}

static int abortLiveVdecVcmd(LiveVdecHwState *hw)
{
    /* Exact Android xring_vdec.ko watchdog_stop_vcmd@0x1a6cc + wait@0xf1a8:
     * if WORK_STATE[2:0] != 0, write CONTROL=0x8 (ABORT_MODE=1, START_TRIGGER=0)
     * and poll WORK_STATE[2:0] == 0 up to 10 ms. NEVER write RESET_ALL (0x2)! */
    if (!hw || !hw->vdec0.va) return -1;
    uint32_t ws = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_WORK_STATE);
    if ((ws & 0x7u) == 0u) {
        return 0;
    }
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 0x8u);
    for (uint32_t i = 0u; i < 1000u; ++i) {
        if ((winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_WORK_STATE) & 0x7u) == 0u) {
            return 0;
        }
        IODelay(10u);
    }
    return -1;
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
    uint32_t offStage = hw->pmFsm.fail_stage;
    uint32_t tbu0Cg = hw->lastTbu0Cg, tbu0Pd = hw->lastTbu0Pd;
    uint32_t tcuCg  = hw->lastTcuCg,  tcuPd  = hw->lastTcuPd;
    unmapLiveVdecWindows(hw);
    IOFreeData(hw, sizeof(LiveVdecHwState));

    bool ok = (xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA1_VDEC) == XRING_MSMMU_OK) &&
              vcmdInfo.valid && vcdInfo.valid && (offRc == 0);
    if (!ok) {
        gLastFailStage = (offRc != 0 && offStage != 0u) ? offStage : 48u;
        gLastFailRc = (offRc != 0) ? offRc : -7;
    }

    kprintf("[XRING_VCODEC] mode4(vdec) %s vcmd=0x%08x(dt=0x%08x,st=0x%x) vcd=0x%08x bld=0x%08x axife=0x%08x off=%d(stg=%u tbu0=0x%x/0x%x tcu=0x%x/0x%x)\n",
            ok ? "PASS" : "FAIL", vcmdId, vcmdDt, vcmdSt, vcdId, bld309, axife0,
            offRc, offStage, tbu0Cg, tbu0Pd, tcuCg, tcuPd);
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
     * disables media1_smmu via smmu_hw_cfg(false), unlinks TCU, then gates clocks. */
    int offRc = xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
    uint32_t offStage = hw->pmFsm.fail_stage;
    uint32_t tbu0Cg = hw->lastTbu0Cg, tbu0Pd = hw->lastTbu0Pd;
    uint32_t tcuCg  = hw->lastTcuCg,  tcuPd  = hw->lastTcuPd;
    kernelDmaReleaseAll(&hw->dmaPool);
    unmapLiveVdecWindows(hw);
    IOFreeData(hw, sizeof(LiveVdecHwState));

    gHwDmaLoopbackOk = dmaOk;
    if (!dmaOk) {
        gLastFailStage = 58u;
        gLastFailRc = -8;
    } else if (offRc != 0) {
        gLastFailStage = (offStage != 0u) ? offStage : 59u;
        gLastFailRc = offRc;
    }
    kprintf("[XRING_VCODEC] mode5(vdec) %s dma_mode=%u vcmd=0x%08x vcd=0x%08x bld=0x%08x off=%d(stg=%u tbu0=0x%x/0x%x tcu=0x%x/0x%x) smcC00=%u\n",
            (dmaOk && offRc == 0) ? "PASS" : "FAIL",
            gLastVdecDmaMode, vcmdId, vcdId, bld309, offRc, offStage,
            tbu0Cg, tbu0Pd, tcuCg, tcuPd, gSmcC00Blocked);
    return (dmaOk && offRc == 0) ? 0 : -8;
}

/* ============================================================================
 * Live-Silicon Mode 6 (Slice 2A-1): First Real VC9000D H.264 IDR Hardware Decode
 * Decodes deterministic 64x64 Baseline CAVLC IDR frame via H264HIGH10 (0x0F) +
 * PPU0 raster NV12 (420v) over media1_smmu Global Bypass + coherent DMA, then
 * verifies VC9000D swreg[1] DEC_RDY_INT and golden Y/UV/NV12 IEEE CRC-32.
 * ============================================================================ */

static int runLiveMode6VdecH264IdrLocked(void)
{
    gLastFailStage = 0u;
    gLastFailRc = 0;
    gLastVdecDmaMode = 0u;
    gHwDmaLoopbackOk = false;
    gS2a1Ran = true;
    gS2a1Pass = false;
    gS2a1CrcMatch = false;
    gS2a1DecSwreg1 = 0u;
    gS2a1YCrc32 = 0u;
    gS2a1UvCrc32 = 0u;
    gS2a1Nv12Crc32 = 0u;
    gS2a1DtUs = 0u;
    gS2a1Err = 0;

    auto *hw = reinterpret_cast<LiveVdecHwState *>(IOMallocZeroData(sizeof(LiveVdecHwState)));
    auto *swregs = reinterpret_cast<uint32_t *>(IOMallocZeroData(sizeof(uint32_t) * XRING_VC9000D_SWREG_COUNT));
    if (!hw || !swregs) {
        gLastFailStage = 70u;
        gLastFailRc = -1;
        gS2a1Err = -1;
        if (swregs) IOFreeData(swregs, sizeof(uint32_t) * XRING_VC9000D_SWREG_COUNT);
        if (hw) IOFreeData(hw, sizeof(LiveVdecHwState));
        return -1;
    }
    if (!mapLiveVdecWindows(hw)) {
        gLastFailStage = 70u;
        gLastFailRc = -2;
        gS2a1Err = -2;
        unmapLiveVdecWindows(hw);
        IOFreeData(swregs, sizeof(uint32_t) * XRING_VC9000D_SWREG_COUNT);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return -2;
    }

    uint64_t *cmdPageVa = nullptr, *dpbPageVa = nullptr, *ppuPageVa = nullptr;
    uint64_t cmdPagePa = 0ULL, dpbPagePa = 0ULL, ppuPagePa = 0ULL;
    if (kernelDmaAlloc16k(&hw->dmaPool, &cmdPageVa, &cmdPagePa) != 0 ||
        kernelDmaAlloc16k(&hw->dmaPool, &dpbPageVa, &dpbPagePa) != 0 ||
        kernelDmaAlloc16k(&hw->dmaPool, &ppuPageVa, &ppuPagePa) != 0) {
        gLastFailStage = 71u;
        gLastFailRc = -3;
        gS2a1Err = -3;
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(swregs, sizeof(uint32_t) * XRING_VC9000D_SWREG_COUNT);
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
        gLastFailStage = hw->pmFsm.fail_stage ? hw->pmFsm.fail_stage : 72u;
        gLastFailRc = rc;
        gS2a1Err = rc;
        kprintf("[XRING_VCODEC] mode6(s2a1) FAIL stg=%u(pm_on) rc=%d\n", gLastFailStage, rc);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(swregs, sizeof(uint32_t) * XRING_VC9000D_SWREG_COUNT);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return rc;
    }

    uint32_t idr0   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR0);
    uint32_t idr1   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR1);
    uint32_t idr3   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR3);
    uint32_t idr5   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR5);
    uint32_t vcmdId = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_HW_ID);
    uint32_t vcdId  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_REG_HW_ID);
    uint32_t syn50  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_SYNTH_CFG * 4u);
    uint32_t bld309 = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_BUILD_ID * 4u);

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

    if (xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA1_VDEC) != XRING_MSMMU_OK ||
        !vcmdInfo.valid || !vcdInfo.valid || ((syn50 & (1u << 20)) == 0u)) {
        gLastFailStage = 73u;
        gLastFailRc = -4;
        gS2a1Err = -4;
        kprintf("[XRING_VCODEC] mode6(s2a1) FAIL stg=73(id/syn50) vcmd=0x%08x vcd=0x%08x syn50=0x%08x bld=0x%08x\n",
                vcmdId, vcdId, syn50, bld309);
        (void)xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(swregs, sizeof(uint32_t) * XRING_VC9000D_SWREG_COUNT);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return -4;
    }

    /* Configure media1_smmu in Global Bypass (CR0.SMMUEN=0, GBPA.ABORT=0):
     * unlink TBU0 before reprogramming SMMU, then relink TBU0. */
    struct XringMsmmuHwOps hops = { liveVdecSmmuRd32, liveVdecSmmuWr32, liveVdecSmmuWr64 };
    if (hw->pmFsm.tbu0_linked) {
        (void)liveVdecTbu0Ctrl(hw, false, 2u, 3u, 0u);
        hw->pmFsm.tbu0_linked = false;
    }
    int bpRc = xring_msmmu_hw_enable_bypass(&hops, hw, 10000u);
    int tbuRc = (bpRc == XRING_MSMMU_OK) ? liveVdecTbu0Ctrl(hw, true, 2u, 3u, 1u) : -1;
    if (tbuRc == 0) {
        hw->pmFsm.tbu0_linked = true;
    }
    gLastSmmuCr0 = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_CR0);
    if (bpRc != XRING_MSMMU_OK || tbuRc != 0) {
        gLastFailStage = 74u;
        gLastFailRc = (bpRc != XRING_MSMMU_OK) ? bpRc : tbuRc;
        gS2a1Err = gLastFailRc;
        kprintf("[XRING_VCODEC] mode6(s2a1) FAIL stg=74(bypass) bp=%d tbu=%d cr0=0x%x\n",
                bpRc, tbuRc, gLastSmmuCr0);
        (void)xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(swregs, sizeof(uint32_t) * XRING_VC9000D_SWREG_COUNT);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return gLastFailRc;
    }
    gLastVdecDmaMode = 2u;

    /* Stage DMA page layout (3x 16 KiB physically contiguous <8 GiB / <40-bit pages):
     *   cmdPage: +0x0000 cmdbuf (4K), +0x1000 status (4K), +0x2000 H.264 IDR (4K), +0x3000 qtable (4K)
     *   dpbPage: +0x0000 dpbY (4K),   +0x1000 dpbUV (4K),  +0x2000 dpbDMV (8K)
     *   ppuPage: +0x0000 ppuY (4K),   +0x1000 ppuUV (4K),  +0x2000 guard (8K) */
    auto *cmdBase  = reinterpret_cast<uint8_t *>(cmdPageVa);
    auto *cmdVa    = reinterpret_cast<uint32_t *>(cmdBase + 0x0000u);
    auto *statusVa = reinterpret_cast<uint32_t *>(cmdBase + 0x1000u);
    auto *streamVa = cmdBase + 0x2000u;
    auto *qtableVa = cmdBase + 0x3000u;
    auto *dpbBase  = reinterpret_cast<uint8_t *>(dpbPageVa);
    auto *ppuBase  = reinterpret_cast<uint8_t *>(ppuPageVa);
    auto *ppuYVa   = ppuBase + 0x0000u;
    auto *ppuUvVa  = ppuBase + 0x1000u;

    for (uint32_t i = 0u; i < 16u; ++i) statusVa[i] = 0xDEADBEEFu;
    memset(streamVa, 0, 4096u);
    memcpy(streamVa, kXringVdecS2a1IdrSliceAnnexB, XRING_VDEC_S2A1_IDR_SLICE_LEN);
    memset(qtableVa, 0, 4096u);
    memset(dpbBase, 0x33, XRING_MSMMU_PAGE_SIZE_16K);
    memset(ppuYVa, 0xA5, 4096u);
    memset(ppuUvVa, 0x5A, 4096u);

    arm64CacheInvalPoC(nullptr, statusVa, 256u);
    arm64CacheCleanPoC(nullptr, streamVa, 4096u);
    arm64CacheCleanPoC(nullptr, qtableVa, 4096u);
    arm64CacheInvalPoC(nullptr, dpbBase, XRING_MSMMU_PAGE_SIZE_16K);
    arm64CacheInvalPoC(nullptr, ppuBase, XRING_MSMMU_PAGE_SIZE_16K);

    struct XringVdecH264IdrParams params = xring_vdec_s2a1_default_params();
    struct XringVdecH264IdrBuffers bufs;
    bufs.stream_pa  = cmdPagePa + 0x2000ULL;
    bufs.qtable_pa  = cmdPagePa + 0x3000ULL;
    bufs.dpb_y_pa   = dpbPagePa + 0x0000ULL;
    bufs.dpb_uv_pa  = dpbPagePa + 0x1000ULL;
    bufs.dpb_dmv_pa = dpbPagePa + 0x2000ULL;
    bufs.ppu_y_pa   = ppuPagePa + 0x0000ULL;
    bufs.ppu_uv_pa  = ppuPagePa + 0x1000ULL;
    bufs.status_pa  = cmdPagePa + 0x1000ULL;

    uint32_t cmdBytes = 0u;
    int buildRc = xring_vdec_h264_idr_build_regs(&params, &bufs, swregs);
    if (buildRc == 0) {
        buildRc = xring_vdec_h264_idr_build_vcmd(swregs, bufs.status_pa, cmdVa, 4096u, &cmdBytes);
    }
    if (buildRc != 0) {
        gLastFailStage = 75u;
        gLastFailRc = buildRc;
        gS2a1Err = buildRc;
        kprintf("[XRING_VCODEC] mode6(s2a1) FAIL stg=75(build) rc=%d\n", buildRc);
        (void)xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(swregs, sizeof(uint32_t) * XRING_VC9000D_SWREG_COUNT);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return buildRc;
    }
    arm64CacheCleanPoC(nullptr, cmdVa, cmdBytes);

    /* Kick VCMD + bounded wait (max 100 ms: 2000 * 50 us) */
    resetLiveVdecVcmd(hw);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 0x0u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_CTL, 0x5Fu);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_TIMEOUT, 0x80000000u | 50000000u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_CFG, 0x00100000u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ADDR_LSB,
            static_cast<uint32_t>(cmdPagePa & 0xFFFFFFFFULL));
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ADDR_MSB,
            static_cast<uint32_t>(cmdPagePa >> 32));
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_LENGTH, cmdBytes / 8u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ID, 0u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_RDY_CNT, 1u);

    uint64_t t0 = arm64ReadCntpct();
    uint64_t frq = arm64ReadCntfrq();
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 0x1u);
    gHwJobsSubmitted++;

    uint32_t irqStat = 0u;
    uint32_t polls = 0u;
    for (polls = 0u; polls < 2000u; ++polls) {
        irqStat = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS);
        if ((irqStat & 0x1Fu) != 0u) {
            winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS, irqStat & 0x1Fu);
            break;
        }
        IODelay(50u);
    }
    uint64_t t1 = arm64ReadCntpct();
    uint32_t dtUs = xring_vcodec_safe_dt_us(t0, t1, frq, polls * 50u);

    uint32_t workSt = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_WORK_STATE);
    uint32_t exeCnt = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_CNT);
    uint32_t cmdExe = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CMD_EXE);
    uint32_t axiAr  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALAR);
    uint32_t axiR   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALR);
    uint32_t axiAw  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALAW);
    uint32_t axiW   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALW);
    uint32_t axiB   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALB);
    uint32_t liveSw1 = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_REG_INTERRUPT);
    resetLiveVdecVcmd(hw);

    /* Coherent readback: dc civac + dsb sy on status, PPU0 NV12 Y/UV, and DPB diag bytes */
    arm64CacheInvalPoC(nullptr, statusVa, 256u);
    arm64CacheInvalPoC(nullptr, ppuYVa, 4096u);
    arm64CacheInvalPoC(nullptr, ppuUvVa, 2048u);
    arm64CacheInvalPoC(nullptr, dpbBase, 256u);

    uint32_t rregSw0   = statusVa[0];
    uint32_t rregSw1   = statusVa[1];
    uint32_t strmEndHi = statusVa[4];
    uint32_t strmEndLo = statusVa[5];
    uint32_t perfCyc   = statusVa[7];

    struct XringVdecS2a1VerifyResult ver;
    (void)xring_vdec_s2a1_verify_output(rregSw1, irqStat, ppuYVa, ppuUvVa, &ver);

    uint32_t ppuYHead  = (static_cast<uint32_t>(ppuYVa[0]) << 24) | (static_cast<uint32_t>(ppuYVa[1]) << 16) |
                         (static_cast<uint32_t>(ppuYVa[2]) << 8) | static_cast<uint32_t>(ppuYVa[3]);
    uint32_t ppuUvHead = (static_cast<uint32_t>(ppuUvVa[0]) << 24) | (static_cast<uint32_t>(ppuUvVa[1]) << 16) |
                         (static_cast<uint32_t>(ppuUvVa[2]) << 8) | static_cast<uint32_t>(ppuUvVa[3]);
    uint32_t dpbYHead  = (static_cast<uint32_t>(dpbBase[0]) << 24) | (static_cast<uint32_t>(dpbBase[1]) << 16) |
                         (static_cast<uint32_t>(dpbBase[2]) << 8) | static_cast<uint32_t>(dpbBase[3]);

    int offRc = xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
    uint32_t offStage = hw->pmFsm.fail_stage;
    uint32_t tbu0Cg = hw->lastTbu0Cg, tbu0Pd = hw->lastTbu0Pd;
    uint32_t tcuCg  = hw->lastTcuCg,  tcuPd  = hw->lastTcuPd;

    kernelDmaReleaseAll(&hw->dmaPool);
    unmapLiveVdecWindows(hw);
    IOFreeData(swregs, sizeof(uint32_t) * XRING_VC9000D_SWREG_COUNT);
    IOFreeData(hw, sizeof(LiveVdecHwState));

    bool allOk = ver.all_pass && (offRc == 0);
    if (ver.status_ok) {
        gHwJobsCompleted++;
    }
    gHwDmaLoopbackOk = allOk;
    gS2a1Pass = allOk;
    gS2a1CrcMatch = (ver.y_crc_match && ver.uv_crc_match && ver.nv12_crc_match);
    gS2a1DecSwreg1 = rregSw1;
    gS2a1YCrc32 = ver.y_crc32;
    gS2a1UvCrc32 = ver.uv_crc32;
    gS2a1Nv12Crc32 = ver.nv12_crc32;
    gS2a1DtUs = dtUs;
    gS2a1Err = (ver.err_code != 0) ? ver.err_code : offRc;

    if (!ver.all_pass) {
        gLastFailStage = ver.status_ok ? 77u : 76u;
        gLastFailRc = ver.err_code;
    } else if (offRc != 0) {
        gLastFailStage = (offStage != 0u) ? offStage : 78u;
        gLastFailRc = offRc;
    }

    kprintf("[XRING_VCODEC] mode6(s2a1) %s irq=0x%x st=0x%x cnt=%u sw0=0x%08x sw1=0x%08x(live=0x%08x) "
            "dt_us=%u cyc=%u off=%d(stg=%u tbu0=0x%x/0x%x tcu=0x%x/0x%x)\n",
            allOk ? "PASS" : "FAIL", irqStat, workSt, exeCnt, rregSw0, rregSw1, liveSw1,
            dtUs, perfCyc, offRc, offStage, tbu0Cg, tbu0Pd, tcuCg, tcuPd);
    kprintf("[XRING_VCODEC] mode6(s2a1) crc y=0x%08x(exp=0x%08x) uv=0x%08x(exp=0x%08x) nv12=0x%08x(exp=0x%08x) "
            "match=%u head(y=0x%08x,uv=0x%08x,dpb=0x%08x) axi(ar=%u,r=%u,aw=%u,w=%u,b=%u) cmd=0x%08x end=0x%08x_%08x\n",
            ver.y_crc32, XRING_VDEC_S2A1_EXPECTED_Y_CRC32,
            ver.uv_crc32, XRING_VDEC_S2A1_EXPECTED_UV_CRC32,
            ver.nv12_crc32, XRING_VDEC_S2A1_EXPECTED_NV12_CRC32,
            gS2a1CrcMatch ? 1u : 0u, ppuYHead, ppuUvHead, dpbYHead,
            axiAr, axiR, axiAw, axiW, axiB, cmdExe, strmEndHi, strmEndLo);
    return allOk ? 0 : gS2a1Err;
}

/* ============================================================================
 * Live-Silicon Mode 7 (HEVC Main 8-bit NV12) & Mode 8 (HEVC Main10 10-bit P010LE)
 * Hardware Self-Tests on XRING O1 VC9000D (vcodec@2.1 Slice 2B).
 * Strictly preserves 3.2K 120 Hz DPU display (preserve_media1_display = true).
 * ============================================================================ */

struct HevcModeWork {
    struct XringHevcVps vps[XRING_HEVC_MAX_VPS];
    struct XringHevcSps sps[XRING_HEVC_MAX_SPS];
    struct XringHevcPps pps[XRING_HEVC_MAX_PPS];
    struct XringHevcDpb dpb;
    struct XringHevcSliceHeader sh;
    struct XringVdecHevcFrameBuffers fb;
    struct XringHevcScanScratch scratch;
    uint32_t swregs[XRING_VC9000D_SWREG_COUNT];
};

static int runLiveModeHevcIdrLocked(bool main10)
{
    const uint8_t modeNum = main10 ? static_cast<uint8_t>(XRING_VCODEC_HW_VDEC_HEVC10_IDR)
                                   : static_cast<uint8_t>(XRING_VCODEC_HW_VDEC_HEVC8_IDR);
    const char *tag = main10 ? "mode8(hevc10)" : "mode7(hevc8)";
    const uint8_t *bsData = main10 ? kXringHevc10IdrAnnexB : kXringHevc8IdrAnnexB;
    const size_t bsLen = main10 ? XRING_HEVC10_IDR_ANNEXB_LEN : XRING_HEVC8_IDR_ANNEXB_LEN;
    const size_t yBytes = main10 ? XRING_HEVC_S2B_P010_Y_BYTES : XRING_HEVC_S2B_NV12_Y_BYTES;
    const size_t uvBytes = main10 ? XRING_HEVC_S2B_P010_UV_BYTES : XRING_HEVC_S2B_NV12_UV_BYTES;
    const uint32_t expY = main10 ? XRING_HEVC10_IDR_P010_Y_CRC32 : XRING_HEVC8_IDR_Y_CRC32;
    const uint32_t expUv = main10 ? XRING_HEVC10_IDR_P010_UV_CRC32 : XRING_HEVC8_IDR_UV_CRC32;
    const uint32_t expFull = main10 ? XRING_HEVC10_IDR_P010_CRC32 : XRING_HEVC8_IDR_NV12_CRC32;

    gLastFailStage = 0u;
    gLastFailRc = 0;
    gLastVdecDmaMode = 0u;
    gHwDmaLoopbackOk = false;
    gS2bRan = true;
    gS2bMode = modeNum;
    gS2bPass = false;
    gS2bCrcMatch = false;
    gS2bDecSwreg1 = 0u;
    gS2bYCrc32 = 0u;
    gS2bUvCrc32 = 0u;
    gS2bFullCrc32 = 0u;
    gS2bDtUs = 0u;
    gS2bErr = 0;

    auto *hw = reinterpret_cast<LiveVdecHwState *>(IOMallocZeroData(sizeof(LiveVdecHwState)));
    auto *wk = reinterpret_cast<HevcModeWork *>(IOMallocZeroData(sizeof(HevcModeWork)));
    if (!hw || !wk) {
        gLastFailStage = 80u;
        gLastFailRc = -1;
        gS2bErr = -1;
        if (wk) IOFreeData(wk, sizeof(HevcModeWork));
        if (hw) IOFreeData(hw, sizeof(LiveVdecHwState));
        return -1;
    }
    if (!mapLiveVdecWindows(hw)) {
        gLastFailStage = 80u;
        gLastFailRc = -2;
        gS2bErr = -2;
        unmapLiveVdecWindows(hw);
        IOFreeData(wk, sizeof(HevcModeWork));
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return -2;
    }

    uint64_t *cmdPageVa = nullptr, *aux0Va = nullptr, *aux1Va = nullptr, *aux2Va = nullptr;
    uint64_t *dpbPageVa = nullptr, *ppuPageVa = nullptr;
    uint64_t cmdPagePa = 0ULL, aux0Pa = 0ULL, aux1Pa = 0ULL, aux2Pa = 0ULL;
    uint64_t dpbPagePa = 0ULL, ppuPagePa = 0ULL;
    if (kernelDmaAlloc16k(&hw->dmaPool, &cmdPageVa, &cmdPagePa) != 0 ||
        kernelDmaAlloc16k(&hw->dmaPool, &aux0Va, &aux0Pa) != 0 ||
        kernelDmaAlloc16k(&hw->dmaPool, &aux1Va, &aux1Pa) != 0 ||
        kernelDmaAlloc16k(&hw->dmaPool, &aux2Va, &aux2Pa) != 0 ||
        kernelDmaAlloc16k(&hw->dmaPool, &dpbPageVa, &dpbPagePa) != 0 ||
        kernelDmaAlloc16k(&hw->dmaPool, &ppuPageVa, &ppuPagePa) != 0) {
        gLastFailStage = 81u;
        gLastFailRc = -3;
        gS2bErr = -3;
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(wk, sizeof(HevcModeWork));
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
        gLastFailStage = hw->pmFsm.fail_stage ? hw->pmFsm.fail_stage : 82u;
        gLastFailRc = rc;
        gS2bErr = rc;
        kprintf("[XRING_VCODEC] %s FAIL stg=%u(pm_on) rc=%d\n", tag, gLastFailStage, rc);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(wk, sizeof(HevcModeWork));
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return rc;
    }

    uint32_t idr0   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR0);
    uint32_t idr1   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR1);
    uint32_t idr3   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR3);
    uint32_t idr5   = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_IDR5);
    uint32_t vcmdId = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_HW_ID);
    uint32_t vcdId  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_REG_HW_ID);
    uint32_t syn50  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_SYNTH_CFG * 4u);
    uint32_t syn54  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_SYNTH_CFG_2 * 4u);
    uint32_t bld309 = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_BUILD_ID * 4u);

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

    if (xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA1_VDEC) != XRING_MSMMU_OK ||
        !vcmdInfo.valid || !vcdInfo.valid) {
        gLastFailStage = 83u;
        gLastFailRc = -4;
        gS2bErr = -4;
        kprintf("[XRING_VCODEC] %s FAIL stg=83(id) vcmd=0x%08x vcd=0x%08x syn50=0x%08x syn54=0x%08x\n",
                tag, vcmdId, vcdId, syn50, syn54);
        (void)xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(wk, sizeof(HevcModeWork));
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return -4;
    }

    struct XringMsmmuHwOps hops = { liveVdecSmmuRd32, liveVdecSmmuWr32, liveVdecSmmuWr64 };
    if (hw->pmFsm.tbu0_linked) {
        (void)liveVdecTbu0Ctrl(hw, false, 2u, 3u, 0u);
        hw->pmFsm.tbu0_linked = false;
    }
    int bpRc = xring_msmmu_hw_enable_bypass(&hops, hw, 10000u);
    int tbuRc = (bpRc == XRING_MSMMU_OK) ? liveVdecTbu0Ctrl(hw, true, 2u, 3u, 1u) : -1;
    if (tbuRc == 0) {
        hw->pmFsm.tbu0_linked = true;
    }
    gLastSmmuCr0 = liveVdecSmmuRd32(hw, XRING_MSMMU_REG_CR0);
    if (bpRc != XRING_MSMMU_OK || tbuRc != 0) {
        gLastFailStage = 84u;
        gLastFailRc = (bpRc != XRING_MSMMU_OK) ? bpRc : tbuRc;
        gS2bErr = gLastFailRc;
        kprintf("[XRING_VCODEC] %s FAIL stg=84(bypass) bp=%d tbu=%d cr0=0x%x\n", tag, bpRc, tbuRc, gLastSmmuCr0);
        (void)xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(wk, sizeof(HevcModeWork));
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return gLastFailRc;
    }
    gLastVdecDmaMode = 2u;

    /* Parse golden HEVC Annex-B bitstream */
    struct XringHevcAuScanResult scan;
    int parseRc = xring_hevc_scan_annexb_au(bsData, bsLen, wk->vps, wk->sps, wk->pps, &wk->scratch, &scan);
    if (parseRc == 0) {
        parseRc = xring_hevc_parse_slice_header(scan.slice_nal_hdr0, scan.slice_nal_hdr1,
                                                bsData + scan.slice_payload_offset,
                                                scan.slice_payload_len, wk->sps, wk->pps,
                                                wk->scratch.rbsp, sizeof(wk->scratch.rbsp), &wk->sh);
    }
    if (parseRc != 0) {
        gLastFailStage = 85u;
        gLastFailRc = parseRc;
        gS2bErr = parseRc;
        kprintf("[XRING_VCODEC] %s FAIL stg=85(parse) rc=%d\n", tag, parseRc);
        (void)xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(wk, sizeof(HevcModeWork));
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return parseRc;
    }

    const struct XringHevcPps *hpps = &wk->pps[wk->sh.pps_id];
    const struct XringHevcSps *hsps = &wk->sps[hpps->sps_id];
    xring_hevc_dpb_reset(&wk->dpb, 2u);
    int32_t curPoc = xring_hevc_compute_poc(&wk->dpb, hsps, &wk->sh);
    xring_hevc_dpb_prepare_refs(&wk->dpb, hsps, &wk->sh, curPoc);

    /* Stage 6x 16 KiB physically contiguous <40-bit DMA pages:
     *   cmdPage: +0x0000 VCMD(4K), +0x1000 status(4K), +0x2000 stream(4K), +0x3000 tile(2K), +0x3800 scale(2K)
     *   aux0:    vert_filt(16K)
     *   aux1:    sao_filt(16K)
     *   aux2:    +0x0000 bsd_ctrl(4K), +0x1000 vert_mv(4K), +0x2000 aux_edge(8K)
     *   dpbPage: +0x0000 dpb_y(8K), +0x2000 dpb_uv(4K), +0x3000 dpb_dmv(4K)
     *   ppuPage: +0x0000 ppu_y(8K), +0x2000 ppu_uv(4K), +0x3000 guard(4K) */
    auto *cmdBase  = reinterpret_cast<uint8_t *>(cmdPageVa);
    auto *cmdVa    = reinterpret_cast<uint32_t *>(cmdBase + 0x0000u);
    auto *statusVa = reinterpret_cast<uint32_t *>(cmdBase + 0x1000u);
    auto *streamVa = cmdBase + 0x2000u;
    auto *tileVa   = reinterpret_cast<uint16_t *>(cmdBase + 0x3000u);
    auto *scaleVa  = cmdBase + 0x3800u;
    auto *dpbBase  = reinterpret_cast<uint8_t *>(dpbPageVa);
    auto *ppuBase  = reinterpret_cast<uint8_t *>(ppuPageVa);
    auto *ppuYVa   = ppuBase + 0x0000u;
    auto *ppuUvVa  = ppuBase + 0x2000u;

    for (uint32_t i = 0u; i < 16u; ++i) statusVa[i] = 0xDEADBEEFu;
    memset(streamVa, 0, 4096u);
    memcpy(streamVa, bsData + scan.slice_sc_offset, scan.vcl_stream_len);
    memset(tileVa, 0, 2048u);
    (void)xring_vdec_hevc_build_tile_info(hsps, hpps, tileVa, 2048u);
    xring_hevc_pack_scaling_list_dma(
        hpps->pps_scaling_list_data_present ? &hpps->scaling : &hsps->scaling,
        scaleVa, 2048u);
    memset(aux0Va, 0, XRING_MSMMU_PAGE_SIZE_16K);
    memset(aux1Va, 0, XRING_MSMMU_PAGE_SIZE_16K);
    memset(aux2Va, 0, XRING_MSMMU_PAGE_SIZE_16K);
    memset(dpbBase, 0x33, XRING_MSMMU_PAGE_SIZE_16K);
    memset(ppuYVa, 0xA5, 8192u);
    memset(ppuUvVa, 0x5A, 4096u);

    wk->fb.stream_pa     = cmdPagePa + 0x2000ULL;
    wk->fb.stream_len    = static_cast<uint32_t>(scan.vcl_stream_len);
    wk->fb.stream_buf_len = 4096u;
    wk->fb.tile_info_pa  = cmdPagePa + 0x3000ULL;
    wk->fb.scale_list_pa = cmdPagePa + 0x3800ULL;
    wk->fb.vert_filt_pa  = aux0Pa;
    wk->fb.sao_filt_pa   = aux1Pa;
    wk->fb.bsd_ctrl_pa   = aux2Pa + 0x0000ULL;
    wk->fb.vert_mv_pa    = aux2Pa + 0x1000ULL;
    wk->fb.aux_edge_pa   = aux2Pa + 0x2000ULL;
    wk->fb.cur_dpb_y_pa  = dpbPagePa + 0x0000ULL;
    wk->fb.cur_dpb_uv_pa = dpbPagePa + 0x2000ULL;
    wk->fb.cur_dpb_dmv_pa = dpbPagePa + 0x3000ULL;
    wk->fb.ppu_y_pa      = ppuPagePa + 0x0000ULL;
    wk->fb.ppu_uv_pa     = ppuPagePa + 0x2000ULL;
    wk->fb.ppu_out_mode  = main10 ? XRING_HEVC_PPU0_OUT_P010_10BIT : XRING_HEVC_PPU0_OUT_NV12_8BIT;
    wk->fb.status_pa     = cmdPagePa + 0x1000ULL;

    uint32_t cmdBytes = 0u;
    int buildRc = xring_vdec_hevc_build_regs(hsps, hpps, &wk->sh, &wk->dpb, &wk->fb, 1u, wk->swregs);
    if (buildRc == 0) {
        buildRc = xring_vdec_hevc_build_vcmd(wk->swregs, wk->fb.status_pa, cmdVa, 4096u, &cmdBytes);
    }
    if (buildRc != 0) {
        gLastFailStage = 86u;
        gLastFailRc = buildRc;
        gS2bErr = buildRc;
        kprintf("[XRING_VCODEC] %s FAIL stg=86(build) rc=%d\n", tag, buildRc);
        (void)xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
        kernelDmaReleaseAll(&hw->dmaPool);
        unmapLiveVdecWindows(hw);
        IOFreeData(wk, sizeof(HevcModeWork));
        IOFreeData(hw, sizeof(LiveVdecHwState));
        return buildRc;
    }

    arm64CacheCleanPoC(nullptr, cmdVa, cmdBytes);
    arm64CacheCleanPoC(nullptr, streamVa, 4096u);
    arm64CacheCleanPoC(nullptr, tileVa, 4096u);
    arm64CacheCleanPoC(nullptr, aux0Va, XRING_MSMMU_PAGE_SIZE_16K);
    arm64CacheCleanPoC(nullptr, aux1Va, XRING_MSMMU_PAGE_SIZE_16K);
    arm64CacheCleanPoC(nullptr, aux2Va, XRING_MSMMU_PAGE_SIZE_16K);
    arm64CacheInvalPoC(nullptr, statusVa, 256u);
    arm64CacheInvalPoC(nullptr, dpbBase, XRING_MSMMU_PAGE_SIZE_16K);
    arm64CacheInvalPoC(nullptr, ppuBase, XRING_MSMMU_PAGE_SIZE_16K);

    resetLiveVdecVcmd(hw);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 0x0u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_CTL, 0x5Fu);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_TIMEOUT, 0x80000000u | 50000000u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_CFG, 0x00100000u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ADDR_LSB,
            static_cast<uint32_t>(cmdPagePa & 0xFFFFFFFFULL));
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ADDR_MSB,
            static_cast<uint32_t>(cmdPagePa >> 32));
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_LENGTH, cmdBytes / 8u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ID, 0u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_RDY_CNT, 1u);

    uint64_t t0 = arm64ReadCntpct();
    uint64_t frq = arm64ReadCntfrq();
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 0x1u);
    gHwJobsSubmitted++;

    uint32_t irqStat = 0u, polls = 0u;
    for (polls = 0u; polls < 2000u; ++polls) {
        irqStat = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS);
        if ((irqStat & 0x1Fu) != 0u) {
            winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS, irqStat & 0x1Fu);
            break;
        }
        IODelay(50u);
    }
    uint64_t t1 = arm64ReadCntpct();
    uint32_t dtUs = xring_vcodec_safe_dt_us(t0, t1, frq, polls * 50u);
    uint32_t workSt  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_WORK_STATE);
    uint32_t exeCnt  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_CNT);
    uint32_t cmdExe  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CMD_EXE);
    uint32_t axiAr   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALAR);
    uint32_t axiR    = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALR);
    uint32_t axiAw   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALAW);
    uint32_t axiW    = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALW);
    uint32_t axiB    = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALB);
    uint32_t liveSw1 = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_REG_INTERRUPT);
    resetLiveVdecVcmd(hw);

    arm64CacheInvalPoC(nullptr, statusVa, 256u);
    arm64CacheInvalPoC(nullptr, ppuYVa, yBytes);
    arm64CacheInvalPoC(nullptr, ppuUvVa, uvBytes);
    arm64CacheInvalPoC(nullptr, dpbBase, 256u);

    uint32_t rregSw0   = statusVa[0];
    uint32_t rregSw1   = statusVa[1];
    uint32_t strmEndHi = statusVa[4];
    uint32_t strmEndLo = statusVa[5];
    uint32_t perfCyc   = statusVa[7];

    struct XringVdecS2bVerifyResult ver;
    (void)xring_vdec_hevc_verify_s2b_output(rregSw1, irqStat, ppuYVa, yBytes, ppuUvVa, uvBytes,
                                            expY, expUv, expFull, &ver);

    uint32_t ppuYHead  = (static_cast<uint32_t>(ppuYVa[0]) << 24) | (static_cast<uint32_t>(ppuYVa[1]) << 16) |
                         (static_cast<uint32_t>(ppuYVa[2]) << 8) | static_cast<uint32_t>(ppuYVa[3]);
    uint32_t ppuUvHead = (static_cast<uint32_t>(ppuUvVa[0]) << 24) | (static_cast<uint32_t>(ppuUvVa[1]) << 16) |
                         (static_cast<uint32_t>(ppuUvVa[2]) << 8) | static_cast<uint32_t>(ppuUvVa[3]);
    uint32_t dpbYHead  = (static_cast<uint32_t>(dpbBase[0]) << 24) | (static_cast<uint32_t>(dpbBase[1]) << 16) |
                         (static_cast<uint32_t>(dpbBase[2]) << 8) | static_cast<uint32_t>(dpbBase[3]);

    int offRc = xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
    uint32_t offStage = hw->pmFsm.fail_stage;
    uint32_t tbu0Cg = hw->lastTbu0Cg, tbu0Pd = hw->lastTbu0Pd;
    uint32_t tcuCg  = hw->lastTcuCg,  tcuPd  = hw->lastTcuPd;
    kernelDmaReleaseAll(&hw->dmaPool);
    unmapLiveVdecWindows(hw);
    IOFreeData(wk, sizeof(HevcModeWork));
    IOFreeData(hw, sizeof(LiveVdecHwState));

    bool allOk = ver.all_pass && (offRc == 0);
    if (ver.status_ok) gHwJobsCompleted++;
    gHwDmaLoopbackOk = allOk;
    gS2bPass = allOk;
    gS2bCrcMatch = (ver.y_crc_match && ver.uv_crc_match && ver.full_crc_match);
    gS2bDecSwreg1 = rregSw1;
    gS2bYCrc32 = ver.y_crc32;
    gS2bUvCrc32 = ver.uv_crc32;
    gS2bFullCrc32 = ver.full_crc32;
    gS2bDtUs = dtUs;
    gS2bErr = (ver.err_code != 0) ? ver.err_code : offRc;

    if (!ver.all_pass) {
        gLastFailStage = ver.status_ok ? 88u : 87u;
        gLastFailRc = ver.err_code;
    } else if (offRc != 0) {
        gLastFailStage = (offStage != 0u) ? offStage : 89u;
        gLastFailRc = offRc;
    }

    kprintf("[XRING_VCODEC] %s %s irq=0x%x st=0x%x cnt=%u sw0=0x%08x sw1=0x%08x(live=0x%08x) "
            "dt_us=%u cyc=%u off=%d(stg=%u tbu0=0x%x/0x%x tcu=0x%x/0x%x)\n",
            tag, allOk ? "PASS" : "FAIL", irqStat, workSt, exeCnt, rregSw0, rregSw1, liveSw1,
            dtUs, perfCyc, offRc, offStage, tbu0Cg, tbu0Pd, tcuCg, tcuPd);
    kprintf("[XRING_VCODEC] %s crc y=0x%08x(exp=0x%08x) uv=0x%08x(exp=0x%08x) full=0x%08x(exp=0x%08x) "
            "match=%u head(y=0x%08x,uv=0x%08x,dpb=0x%08x) axi(ar=%u,r=%u,aw=%u,w=%u,b=%u) cmd=0x%08x end=0x%08x_%08x\n",
            tag, ver.y_crc32, expY, ver.uv_crc32, expUv, ver.full_crc32, expFull,
            gS2bCrcMatch ? 1u : 0u, ppuYHead, ppuUvHead, dpbYHead,
            axiAr, axiR, axiAw, axiW, axiB, cmdExe, strmEndHi, strmEndLo);
    return allOk ? 0 : gS2bErr;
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
    bool m1VdecClksOn;
    bool gate0TrapViolated;
    bool m1AxifeOn;
    uint32_t m1Rst0WhileTbu0Linked;
    uint32_t m1DpuMaskTouched;
    uint32_t m1VcdSw1;
    uint32_t m1VcmdResets;
    uint32_t m1SmmuBypassCalls;
    uint32_t m1UdelayCalls;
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
    } else if (off == XRING_VCODEC_M1_CRG_CLKGT2_W1S) {
        if ((val & XRING_VCODEC_M1_CLKGT2_VDEC_NON_AO_MASK) != 0u) p->m1VdecClksOn = true;
    } else if (off == XRING_VCODEC_M1_CRG_CLKGT2_W1C) {
        if ((val & XRING_VCODEC_M1_CLKGT2_VDEC_NON_AO_MASK) != 0u) p->m1VdecClksOn = false;
    } else if (off == XRING_VCODEC_M1_CRG_GPC_PU_REQ_VDEC) {
        p->m1GpcIntr = (val == XRING_VCODEC_M1_GPC_HIMASK_ENABLE)
                           ? XRING_VCODEC_M1_GPC_PWR_ON_DONE_BIT
                           : XRING_VCODEC_M1_GPC_PWR_OFF_DONE_BIT;
    } else if (off == XRING_VCODEC_M1_CRG_INTR_CLR_VDEC) {
        p->m1GpcIntr = 0u;
    } else if (off == XRING_VCODEC_M1_CRG_RST0_W1C || off == XRING_VCODEC_M1_CRG_RST0_W1S) {
        if ((val & (0x1FFFFu << 6)) != 0u) p->m1DpuMaskTouched++;
        if (off == XRING_VCODEC_M1_CRG_RST0_W1C && p->tbu0On) p->m1Rst0WhileTbu0Linked++;
    }
}
static int stM1Axife(void *ctx, bool en)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (!p) return -1;
    p->m1AxifeOn = en;
    return 0;
}
static int stM1VcmdAbort(void *ctx)
{
    (void)ctx;
    return 0;
}
static void stM1VcmdReset(void *ctx)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (p) p->m1VcmdResets++;
}
static uint32_t stM1VcdRd32(void *ctx, uint32_t off)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (!p || off != XRING_VCODEC_VCD_REG_INTERRUPT) return 0u;
    return p->m1VcdSw1;
}
static void stM1VcdWr32(void *ctx, uint32_t off, uint32_t val)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (!p || off != XRING_VCODEC_VCD_REG_INTERRUPT) return;
    if ((val & XRING_VCODEC_VCD_SW1_DEC_ABORT_E) != 0u) {
        p->m1VcdSw1 &= ~XRING_VCODEC_VCD_SW1_DEC_E;
        p->m1VcdSw1 |= XRING_VCODEC_VCD_SW1_DEC_ABORT_INT;
    } else if (val == 0u) {
        p->m1VcdSw1 = 0u;
    } else {
        p->m1VcdSw1 &= ~(val & XRING_VCODEC_VCD_SW1_CLRINT_MASK);
    }
}
static int stM1SmmuBypass(void *ctx)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (!p || p->tbu0On) return -1; /* SMMU reprogramming strictly with TBU0 unlinked */
    p->m1SmmuBypassCalls++;
    return XRING_MSMMU_OK;
}
static void stM1Udelay(void *ctx, uint32_t)
{
    auto *p = reinterpret_cast<VirtCodecPlatform *>(ctx);
    if (p) p->m1UdelayCalls++;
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
    /* Gate 0 hardware invariant: during power-off, aclk_vdec_axi/pclk_vdec_cfg MUST still be ON! */
    if (!en && !p->m1VdecClksOn) {
        p->gate0TrapViolated = true;
        return XRING_MSMMU_ERR_TIMEOUT;
    }
    int rc = xring_msmmu_qch_power_ctrl_ex(stQchRd, stQchWr, p->m1Tbu0Regs, true, en, 64u,
                                           stM1Udelay, p, nullptr, nullptr);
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
    uint32_t s2a1Regs[XRING_VC9000D_SWREG_COUNT];
    uint32_t s2a1CmdBuf[1024];
    uint8_t s2a1DummyY[XRING_VDEC_S2A1_Y_SIZE];
    uint8_t s2a1DummyUv[XRING_VDEC_S2A1_UV_SIZE];
    /* vcodec@2.0 Slice 2A-2 selftest scratch (heap-allocated) */
    struct XringH264Sps stSps[XRING_H264_MAX_SPS];
    struct XringH264Pps stPps[XRING_H264_MAX_PPS];
    struct XringH264Dpb stDpb;
    struct XringH264SliceHeader stSh;
    struct XringVdecH264FrameBuffers stFb;
    uint8_t stRbsp[XRING_H264_RBSP_SCRATCH_BYTES];
    uint8_t stQtable[4096];
    uint8_t stAuIn[4096];
    uint8_t stAuOut[4096];
    /* vcodec@2.1 Slice 2B HEVC selftest scratch (heap-allocated) */
    struct XringHevcVps stHVps[XRING_HEVC_MAX_VPS];
    struct XringHevcSps stHSps[XRING_HEVC_MAX_SPS];
    struct XringHevcPps stHPps[XRING_HEVC_MAX_PPS];
    struct XringHevcDpb stHDpb;
    struct XringHevcSliceHeader stHSh;
    struct XringVdecHevcFrameBuffers stHFb;
    struct XringHevcScanScratch stHScratch;
    uint16_t stHTile[64];
    uint8_t stHScale[XRING_HEVC_SCALING_LIST_DMA_BYTES];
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

    /* 11. Gate 0 teardown ordering trap (TBU0 unlink strictly BEFORE CLKGT2_W1C) + granular fail stages */
    {
        w->plat.gate0TrapViolated = false;
        w->plat.m1VdecClksOn = false;
        struct XringVcodecVdecPmOps vops;
        memset(&vops, 0, sizeof(vops));
        vops.media1_crg_rd32 = stM1CrgRd;
        vops.media1_crg_wr32 = stM1CrgWr;
        vops.xsp_regulator = stM1XspReg;
        vops.smmu_tbu0_ctrl = stTbu0;
        vops.udelay_fn = stM1Udelay;
        bool ok = (xring_vcodec_vdec_pm_init(&w->vdecFsm, &vops, &w->plat, true) == 0) &&
                  (xring_vcodec_vdec_pm_power_on(&w->vdecFsm) == 0) &&
                  w->plat.m1VdecClksOn &&
                  (xring_vcodec_vdec_pm_power_off(&w->vdecFsm) == 0) &&
                  !w->plat.gate0TrapViolated &&
                  !w->plat.m1VdecClksOn &&
                  !w->plat.tbu0On &&
                  (w->vdecFsm.fail_stage == 0u);
        if (ok) passed++;
    }

    /* 12. Slice 2A-1 H.264 IDR SWREG/VCMD/CRC-32 + vcodec.hw=6 QEMU bypass + s2a1 diag */
    {
        struct XringVcodecPolicy pol6;
        xring_vcodec_policy_init(&pol6);
        xring_vcodec_policy_apply(&pol6, 6u, 1u, 0u);
        bool polOk = (pol6.hw_mode == 6u) && !xring_vcodec_policy_allows_live_hw(&pol6);
        xring_vcodec_policy_apply(&pol6, 6u, 0u, 0u);
        polOk = polOk && xring_vcodec_policy_allows_live_hw(&pol6);

        struct XringVdecH264IdrParams p = xring_vdec_s2a1_default_params();
        struct XringVdecH264IdrBuffers b = {
            0x100002000ULL, 0x100003000ULL, 0x100004000ULL, 0x100005000ULL,
            0x100006000ULL, 0x100008000ULL, 0x100009000ULL, 0x100001000ULL
        };
        uint32_t cmdBytes = 0u;
        const uint8_t crcVec[9] = { '1','2','3','4','5','6','7','8','9' };
        uint32_t stdCrc = xring_vdec_crc32(crcVec, sizeof(crcVec));

        memset(w->s2a1DummyY, 0xA5, sizeof(w->s2a1DummyY));
        memset(w->s2a1DummyUv, 0x5A, sizeof(w->s2a1DummyUv));
        struct XringVdecS2a1VerifyResult vres;
        int vrc = xring_vdec_s2a1_verify_output(XRING_VC9000D_SW1_DEC_RDY_INT | XRING_VC9000D_SW1_DEC_IRQ,
                                                XRING_VCODEC_VCMD_IRQ_END,
                                                w->s2a1DummyY, w->s2a1DummyUv, &vres);

        struct XringVcodecDiagSnap s6;
        memset(&s6, 0, sizeof(s6));
        s6.hw_mode = 6u;
        s6.vdec_display_preserved = true;
        s6.s2a1_ran = true;
        s6.s2a1_pass = true;
        s6.s2a1_crc_match = true;
        s6.s2a1_dec_swreg1 = 0x00001100u;
        s6.s2a1_y_crc32 = XRING_VDEC_S2A1_EXPECTED_Y_CRC32;
        s6.s2a1_uv_crc32 = XRING_VDEC_S2A1_EXPECTED_UV_CRC32;
        s6.s2a1_dt_us = 250u;
        char line6[384];
        size_t n6 = xring_vcodec_format_diag_line(&s6, line6, sizeof(line6));

        bool ok = polOk &&
                  (xring_vdec_h264_idr_build_regs(&p, &b, w->s2a1Regs) == 0) &&
                  ((w->s2a1Regs[3] >> 27) == XRING_VC9000D_DEC_MODE_H264_HIGH10) &&
                  (w->s2a1Regs[353] == 0x08000001u) &&
                  (w->s2a1Regs[384] == 0x08000004u) &&
                  (w->s2a1Regs[393] == 0x00200020u) &&
                  (w->s2a1Regs[395] == 0x00400040u) &&
                  (xring_vdec_h264_idr_build_vcmd(w->s2a1Regs, b.status_pa, w->s2a1CmdBuf,
                                                  sizeof(w->s2a1CmdBuf), &cmdBytes) == 0) &&
                  (cmdBytes == XRING_VDEC_S2A1_VCMD_BYTES) &&
                  (stdCrc == 0xCBF43926u) &&
                  (vrc == -11 && vres.status_ok && !vres.all_pass) &&
                  (n6 > 40u && xring_vcodec_str_contains(line6, "s2a1=PASS") &&
                   xring_vcodec_str_contains(line6, "match=1"));
        if (ok) passed++;
    }

    /* 13. Slice 2A-2: AppleD5500 ABI structs, avcC, Annex-B/AVCC normalizer, ring wrap & result rec */
    {
        static const uint8_t kSampleAvcc[] = {
            0x01u, 0x42u, 0xC0u, 0x1Eu, 0xFFu, 0xE1u, 0x00u, 0x04u,
            0x67u, 0x42u, 0xC0u, 0x1Eu, 0x01u, 0x00u, 0x04u,
            0x68u, 0xCEu, 0x3Cu, 0x80u
        };
        struct XringD5500AvccInfo ainfo;
        uint8_t avccOut[64];
        int arc = xring_d5500_parse_avcc(kSampleAvcc, sizeof(kSampleAvcc), avccOut, sizeof(avccOut), &ainfo);

        /* Ring wrap copy test */
        uint8_t ringBuf[32];
        for (uint32_t i = 0u; i < 32u; ++i) ringBuf[i] = static_cast<uint8_t>(0xA0u + i);
        uint8_t linBuf[12];
        int rrc = xring_d5500_ring_copy(ringBuf, 32u, 26u, 12u, linBuf, sizeof(linBuf));

        /* AVCC 4-byte length-prefixed -> Annex-B normalizer test */
        static const uint8_t kAvccFrame[] = {
            0x00u, 0x00u, 0x00u, 0x03u, 0x65u, 0x88u, 0x84u
        };
        size_t normLen = 0u;
        int nrc = xring_d5500_normalize_au_to_annexb(kAvccFrame, sizeof(kAvccFrame),
                                                     nullptr, nullptr, 0u, 4u,
                                                     w->stAuOut, sizeof(w->stAuOut), &normLen);

        struct XringD5500ResultRec rrec;
        xring_d5500_fill_result_rec(&rrec, 42u, 3u, 0x200u, 0x340u, 0u, 0u);
        size_t slotOff = 0u;
        int src = xring_d5500_result_slot_offset(0x4000u, 3u, 0x20000u, &slotOff);

        bool ok = (arc == 0 && ainfo.nal_length_size == 4u && ainfo.sps_count == 1u &&
                   ainfo.pps_count == 1u && ainfo.annexb_len == 16u) &&
                  (rrc == 0 && linBuf[0] == 0xBAu && linBuf[5] == 0xBFu && linBuf[6] == 0xA0u && linBuf[11] == 0xA5u) &&
                  (nrc == 0 && normLen == 7u && w->stAuOut[3] == 1u && w->stAuOut[4] == 0x65u) &&
                  (rrec.decode_err == 0u && rrec.decrypt_err == 0u && rrec.display_buf_index == 3u &&
                   rrec.ring_release_offset == 0x200u && rrec.ring_release_size == 0x340u) &&
                  (src == 0 && slotOff == 0x4000u + 3u * XRING_D5500_RESULT_REC_SIZE);
        if (ok) passed++;
    }

    /* 14. Slice 2A-2: H.264 generalized parser + DPB + CABAC QTABLE + SWREG builder */
    {
        /* Parse golden 64x64 Baseline IDR slice + validate QTABLE CABAC CRC32 & SWREGs */
        struct XringH264AuScanResult scan;
        int scRc = xring_h264_scan_annexb_au(kXringVdecS2a1IdrSliceAnnexB, XRING_VDEC_S2A1_IDR_SLICE_LEN,
                                             w->stSps, w->stPps, w->stRbsp, &scan);
        /* Note: kXringVdecS2a1IdrSliceAnnexB is the raw IDR slice NALU; synthesize matching SPS/PPS params */
        struct XringH264Sps &s0 = w->stSps[0];
        struct XringH264Pps &p0 = w->stPps[0];
        memset(&s0, 0, sizeof(s0));
        memset(&p0, 0, sizeof(p0));
        s0.valid = true; s0.profile_idc = 66u; s0.chroma_format_idc = 1u;
        s0.log2_max_frame_num_minus4 = 0u; s0.pic_order_cnt_type = 2u; s0.max_num_ref_frames = 2u;
        s0.pic_width_in_mbs = 4u; s0.pic_height_in_mbs = 4u; s0.coded_width = 64u; s0.coded_height = 64u;
        s0.frame_mbs_only_flag = 1u; s0.direct_8x8_inference_flag = 1u;
        s0.display_width = 64u; s0.display_height = 64u;
        xring_h264_fill_flat_scaling(&s0.scaling);
        p0.valid = true; p0.pps_id = 0u; p0.sps_id = 0u;
        p0.chroma_qp_index_offset = -2; p0.second_chroma_qp_index_offset = -2;
        p0.deblocking_filter_control_present_flag = 1u;
        xring_h264_fill_flat_scaling(&p0.scaling);

        int shRc = (scRc == 0)
                       ? xring_h264_parse_slice_header(scan.slice_nal_hdr,
                                                       kXringVdecS2a1IdrSliceAnnexB + scan.slice_payload_offset,
                                                       scan.slice_payload_len,
                                                       w->stSps, w->stPps, w->stRbsp, sizeof(w->stRbsp), &w->stSh)
                       : -99;
        xring_h264_dpb_reset(&w->stDpb, 2u, 3u);
        int32_t poc0 = xring_h264_compute_poc(&w->stDpb, &s0, &w->stSh);
        int qtRc = xring_vdec_h264_build_qtable(&w->stDpb, &s0, &p0, poc0, w->stQtable, sizeof(w->stQtable));
        uint32_t cabacCrc = xring_vdec_crc32(w->stQtable, XRING_H264_CABAC_TABLE_BYTES);

        memset(&w->stFb, 0, sizeof(w->stFb));
        w->stFb.stream_pa = 0x100002000ULL;
        w->stFb.stream_len = static_cast<uint32_t>(scan.vcl_stream_len);
        w->stFb.stream_buf_len = 4096u;
        w->stFb.qtable_pa = 0x100003000ULL;
        w->stFb.vert_mv_pa = 0x100004000ULL;
        w->stFb.aux_edge_pa = 0x100005000ULL;
        w->stFb.vert_filt_pa = 0x100006000ULL;
        for (uint32_t k = 0u; k < 3u; ++k) {
            w->stFb.pool_y_pa[k] = 0x101000000ULL + static_cast<uint64_t>(k) * 0x10000ULL;
            w->stFb.pool_uv_pa[k] = 0x101004000ULL + static_cast<uint64_t>(k) * 0x10000ULL;
            w->stFb.pool_dmv_pa[k] = 0x101008000ULL + static_cast<uint64_t>(k) * 0x10000ULL;
        }
        w->stFb.cur_dpb_y_pa = w->stFb.pool_y_pa[0];
        w->stFb.cur_dpb_uv_pa = w->stFb.pool_uv_pa[0];
        w->stFb.cur_dpb_dmv_pa = w->stFb.pool_dmv_pa[0];
        w->stFb.ppu_y_pa = 0x102000000ULL;
        w->stFb.ppu_uv_pa = 0x102004000ULL;
        w->stFb.ppu_y_stride = 64u;
        w->stFb.ppu_uv_stride = 64u;
        w->stFb.status_pa = 0x100001000ULL;

        int brRc = xring_vdec_h264_build_regs(&s0, &p0, &w->stSh, &w->stDpb, &w->stFb, 1u, w->s2a1Regs);
        xring_h264_dpb_mark_after_decode(&w->stDpb, &s0, &w->stSh, 0u, poc0);
        uint8_t nextIdx = xring_h264_dpb_pick_free_pool_idx(&w->stDpb);

        bool ok = (scRc == 0 && shRc == 0 && w->stSh.is_idr && w->stSh.refpic_mk_len == 2u &&
                   w->stSh.poc_length_hw == 0u && qtRc == 0 && cabacCrc == XRING_H264_CABAC_TABLE_CRC32 &&
                   XRING_H264_QTABLE_SCALE_OFFSET == 0xEF0u &&
                   brRc == 0 && (w->s2a1Regs[3] >> 27) == XRING_VC9000D_DEC_MODE_H264_HIGH10 &&
                   (w->s2a1Regs[3] & 0xE0u) == 0u && (w->s2a1Regs[3] & 0x0Cu) == 0x0Cu &&
                   (w->s2a1Regs[8] & 0xFFFFu) == 0u &&
                   (w->s2a1Regs[12] & 0xFFFFu) == ((3u << 13) | (4u << 10)) &&
                   w->s2a1Regs[170] == 0u && w->s2a1Regs[171] == 0u &&
                   w->s2a1Regs[172] == 0u && w->s2a1Regs[173] == 0u &&
                   w->s2a1Regs[174] == static_cast<uint32_t>(w->stFb.qtable_pa >> 32) &&
                   w->s2a1Regs[175] == static_cast<uint32_t>(w->stFb.qtable_pa & 0xFFFFFFFFULL) &&
                   w->s2a1Regs[176] == 0u && w->s2a1Regs[177] == 0u &&
                   w->s2a1Regs[297] == 0x00406000u &&
                   w->s2a1Regs[393] == 0x00200020u && w->stDpb.refs[0].in_use && nextIdx == 1u);
        if (ok) passed++;
    }

    /* 15. Mode 6 monotonic dt_us counter wrap guard */
    {
        uint32_t dOk = xring_vcodec_safe_dt_us(1000ULL, 1000ULL + 24000ULL, 24000000ULL, 555u);
        uint32_t dRev = xring_vcodec_safe_dt_us(5000ULL, 4000ULL, 24000000ULL, 350u);
        uint32_t dHuge = xring_vcodec_safe_dt_us(0ULL, 24000000ULL * 120ULL, 24000000ULL, 450u);
        uint32_t dZeroF = xring_vcodec_safe_dt_us(0ULL, 100ULL, 0ULL, 250u);
        if (dOk == 1000u && dRev == 350u && dHuge == 450u && dZeroF == 250u) passed++;
    }

    /* 16. AppleD5500 default-OFF gate check */
    {
        uint32_t en = 1u, pub = 1u, sess = 0u, fok = 0u, ferr = 0u;
        int32_t lerr = 0;
        if (&xring_vcodec_d5500_get_stats != nullptr) {
            xring_vcodec_d5500_get_stats(&en, &pub, &sess, &fok, &ferr, &lerr);
        } else {
            en = 0u;
            pub = 0u;
        }
        if (en == 0u && pub == 0u) passed++;
    }

    /* 17. Slice 2B: HEVC Main 8-bit hvcC, Annex-B VPS/SPS/PPS/Slice, SWREGs, VCMD v1.5.0 & Mode 7 QEMU bypass */
    {
        struct XringVcodecPolicy pol7;
        xring_vcodec_policy_init(&pol7);
        xring_vcodec_policy_apply(&pol7, XRING_VCODEC_HW_VDEC_HEVC8_IDR, 1u, 0u);
        bool polOk = (pol7.hw_mode == 7u) && !xring_vcodec_policy_allows_live_hw(&pol7);
        xring_vcodec_policy_apply(&pol7, XRING_VCODEC_HW_VDEC_HEVC8_IDR, 0u, 0u);
        polOk = polOk && xring_vcodec_policy_allows_live_hw(&pol7);

        struct XringD5500HvccInfo hi;
        int hrc = xring_d5500_parse_hvcc(kXringHevc8IdrHvcc, XRING_HEVC8_IDR_HVCC_LEN,
                                         w->stAuOut, sizeof(w->stAuOut), &hi);
        struct XringHevcAuScanResult hscan;
        int scRc = xring_hevc_scan_annexb_au(kXringHevc8IdrAnnexB, XRING_HEVC8_IDR_ANNEXB_LEN,
                                             w->stHVps, w->stHSps, w->stHPps, &w->stHScratch, &hscan);
        int shRc = (scRc == 0)
                       ? xring_hevc_parse_slice_header(hscan.slice_nal_hdr0, hscan.slice_nal_hdr1,
                                                       kXringHevc8IdrAnnexB + hscan.slice_payload_offset,
                                                       hscan.slice_payload_len, w->stHSps, w->stHPps,
                                                       w->stHScratch.rbsp, sizeof(w->stHScratch.rbsp), &w->stHSh)
                       : -99;
        const struct XringHevcPps *hp = (shRc == 0) ? &w->stHPps[w->stHSh.pps_id] : nullptr;
        const struct XringHevcSps *hs = (hp != nullptr) ? &w->stHSps[hp->sps_id] : nullptr;
        bool ok = polOk && (hrc == 0 && hi.vps_count == 1u && hi.sps_count == 1u && hi.pps_count == 1u &&
                            hi.bit_depth_luma == 8u) &&
                  (scRc == 0 && shRc == 0 && hs != nullptr && hs->pic_width == 64u && hs->pic_height == 64u &&
                   hs->bit_depth_luma == 8u && w->stHSh.is_idr && w->stHSh.hw_skip_bits == 0u);
        if (ok) {
            xring_hevc_dpb_reset(&w->stHDpb, 4u);
            xring_hevc_dpb_prepare_refs(&w->stHDpb, hs, &w->stHSh, 0);
            int trc = xring_vdec_hevc_build_tile_info(hs, hp, w->stHTile, sizeof(w->stHTile));
            xring_hevc_pack_scaling_list_dma(&hs->scaling, w->stHScale, sizeof(w->stHScale));
            memset(&w->stHFb, 0, sizeof(w->stHFb));
            w->stHFb.stream_pa = 0x100002000ULL; w->stHFb.stream_len = static_cast<uint32_t>(hscan.vcl_stream_len);
            w->stHFb.stream_buf_len = 4096u; w->stHFb.tile_info_pa = 0x100003000ULL;
            w->stHFb.scale_list_pa = 0x100004000ULL; w->stHFb.vert_filt_pa = 0x100005000ULL;
            w->stHFb.sao_filt_pa = 0x100006000ULL; w->stHFb.bsd_ctrl_pa = 0x100007000ULL;
            w->stHFb.vert_mv_pa = 0x100008000ULL; w->stHFb.aux_edge_pa = 0x100009000ULL;
            w->stHFb.cur_dpb_y_pa = 0x100010000ULL; w->stHFb.cur_dpb_uv_pa = 0x100014000ULL;
            w->stHFb.cur_dpb_dmv_pa = 0x100018000ULL; w->stHFb.ppu_y_pa = 0x100020000ULL;
            w->stHFb.ppu_uv_pa = 0x100024000ULL; w->stHFb.ppu_out_mode = XRING_HEVC_PPU0_OUT_NV12_8BIT;
            w->stHFb.status_pa = 0x100001000ULL;
            uint32_t cbytes = 0u;
            int rrc = xring_vdec_hevc_build_regs(hs, hp, &w->stHSh, &w->stHDpb, &w->stHFb, 1u, w->s2a1Regs);
            int vrc = (rrc == 0) ? xring_vdec_hevc_build_vcmd(w->s2a1Regs, w->stHFb.status_pa, w->s2a1CmdBuf,
                                                              sizeof(w->s2a1CmdBuf), &cbytes) : -1;
            ok = (trc == 0 && w->stHTile[0] == 1u && w->stHTile[1] == 1u &&
                  rrc == 0 && vrc == 0 && cbytes == XRING_HEVC_VCMD_EXPECTED_BYTES &&
                  w->s2a1Regs[3] == 0x6000110Cu &&
                  w->s2a1Regs[58] == 0x00006210u &&
                  w->s2a1Regs[176] == 0u && w->s2a1Regs[177] == 0u &&
                  w->s2a1Regs[268] == 0u && w->s2a1Regs[269] == 0u &&
                  w->s2a1Regs[317] == 0x00001812u &&
                  w->s2a1Regs[384] == XRING_HEVC_PPU0_SW384_NV12_8BIT);
        }
        if (ok) passed++;
    }

    /* 18. Slice 2B: HEVC Main10 10-bit P010LE SWREGs, P010->NV12 copy, Mode 8 QEMU bypass & diag */
    {
        struct XringVcodecPolicy pol8;
        xring_vcodec_policy_init(&pol8);
        xring_vcodec_policy_apply(&pol8, XRING_VCODEC_HW_VDEC_HEVC10_IDR, 1u, 0u);
        bool polOk = (pol8.hw_mode == 8u) && !xring_vcodec_policy_allows_live_hw(&pol8);
        xring_vcodec_policy_apply(&pol8, 9u, 0u, 0u);
        polOk = polOk && (pol8.hw_mode == 0u);

        struct XringHevcAuScanResult hscan;
        int scRc = xring_hevc_scan_annexb_au(kXringHevc10IdrAnnexB, XRING_HEVC10_IDR_ANNEXB_LEN,
                                             w->stHVps, w->stHSps, w->stHPps, &w->stHScratch, &hscan);
        int shRc = (scRc == 0)
                       ? xring_hevc_parse_slice_header(hscan.slice_nal_hdr0, hscan.slice_nal_hdr1,
                                                       kXringHevc10IdrAnnexB + hscan.slice_payload_offset,
                                                       hscan.slice_payload_len, w->stHSps, w->stHPps,
                                                       w->stHScratch.rbsp, sizeof(w->stHScratch.rbsp), &w->stHSh)
                       : -99;
        const struct XringHevcPps *hp = (shRc == 0) ? &w->stHPps[w->stHSh.pps_id] : nullptr;
        const struct XringHevcSps *hs = (hp != nullptr) ? &w->stHSps[hp->sps_id] : nullptr;
        bool ok = polOk && (scRc == 0 && shRc == 0 && hs != nullptr &&
                            hs->bit_depth_luma == 10u && hs->bit_depth_chroma == 10u);
        if (ok) {
            xring_hevc_dpb_reset(&w->stHDpb, 4u);
            xring_hevc_dpb_prepare_refs(&w->stHDpb, hs, &w->stHSh, 0);
            w->stHFb.ppu_out_mode = XRING_HEVC_PPU0_OUT_P010_10BIT;
            int rrc = xring_vdec_hevc_build_regs(hs, hp, &w->stHSh, &w->stHDpb, &w->stHFb, 1u, w->s2a1Regs);
            struct XringVcodecDiagSnap s8;
            memset(&s8, 0, sizeof(s8));
            s8.hw_mode = 8u; s8.vdec_display_preserved = true;
            s8.s2b_ran = true; s8.s2b_mode = 8u; s8.s2b_pass = true; s8.s2b_crc_match = true;
            s8.s2b_full_crc32 = XRING_HEVC10_IDR_P010_CRC32;
            char line8[384];
            size_t n8 = xring_vcodec_format_diag_line(&s8, line8, sizeof(line8));
            ok = (rrc == 0 &&
                  w->s2a1Regs[3] == 0x6000110Cu &&
                  w->s2a1Regs[58] == 0x00006210u &&
                  w->s2a1Regs[176] == 0u && w->s2a1Regs[177] == 0u &&
                  w->s2a1Regs[268] == 0u && w->s2a1Regs[269] == 0u &&
                  w->s2a1Regs[317] == 0x00001812u &&
                  ((w->s2a1Regs[8] >> 4) & 0xFu) == 0xAu &&
                  w->s2a1Regs[314] == ((320u << 16) | 320u) &&
                  w->s2a1Regs[384] == 0x08040004u &&
                  w->s2a1Regs[384] == XRING_HEVC_PPU0_SW384_P010_10BIT &&
                  w->s2a1Regs[391] == ((128u << 16) | 128u) &&
                  xring_d5500_fourcc_is_10bit_p010(XRING_D5500_FOURCC_X420) &&
                  n8 > 40u && xring_vcodec_str_contains(line8, "s2b8=PASS"));
        }
        if (ok) passed++;
    }

    /* 19. v2.4 Two-Tier VC9000D/VCMD Fault Recovery (Case A soft reset + Case B hard power cycle) */
    {
        w->plat.gate0TrapViolated = false;
        w->plat.media1OffVoted = false;
        w->plat.m1VdecClksOn = false;
        w->plat.m1AxifeOn = false;
        w->plat.m1Rst0WhileTbu0Linked = 0u;
        w->plat.m1DpuMaskTouched = 0u;
        w->plat.m1VcdSw1 = 0u;
        w->plat.m1VcmdResets = 0u;
        w->plat.m1SmmuBypassCalls = 0u;

        struct XringVcodecVdecPmOps vops;
        memset(&vops, 0, sizeof(vops));
        vops.media1_crg_rd32 = stM1CrgRd;
        vops.media1_crg_wr32 = stM1CrgWr;
        vops.xsp_regulator   = stM1XspReg;
        vops.smmu_tbu0_ctrl  = stTbu0;
        vops.axife_ctrl      = stM1Axife;
        vops.udelay_fn       = stM1Udelay;

        struct XringVcodecVdecRecoverOps rops;
        memset(&rops, 0, sizeof(rops));
        rops.vcmd_abort         = stM1VcmdAbort;
        rops.vcmd_reset         = stM1VcmdReset;
        rops.vcd_rd32           = stM1VcdRd32;
        rops.vcd_wr32           = stM1VcdWr32;
        rops.smmu_enable_bypass = stM1SmmuBypass;
        rops.udelay_fn          = stM1Udelay;
        rops.abort_poll_limit   = 32u;

        struct XringVcodecVdecRecoverResult resSoft;
        struct XringVcodecVdecRecoverResult resAbort;
        struct XringVcodecVdecRecoverResult resHard;

        bool ok = (xring_vcodec_vdec_pm_init(&w->vdecFsm, &vops, &w->plat, true) == 0) &&
                  (xring_vcodec_vdec_pm_power_on(&w->vdecFsm) == 0) &&
                  w->plat.tbu0On && w->plat.m1AxifeOn;

        /* Case 1: Clean VCMD END + VC9000D DEC_ERROR_INT (sw1=0x00010100, DEC_E=0) -> VCMD reset ONLY */
        if (ok) {
            w->plat.m1VcdSw1 = 0u;
            int rA = xring_vcodec_vdec_recover_fault(&w->vdecFsm, &rops, &w->plat,
                                                     XRING_VCODEC_VCMD_IRQ_END,
                                                     XRING_VCODEC_VCD_SW1_DEC_ERROR_INT | XRING_VCODEC_VCD_SW1_DEC_IRQ,
                                                     0u, &resSoft);
            ok = (rA == 0 &&
                  resSoft.action == XRING_VCODEC_FAULT_SOFT_VCMD_RESET &&
                  !resSoft.vcmd_aborted && !resSoft.vcd_aborted &&
                  !resSoft.axife_flushed && !resSoft.power_cycled &&
                  resSoft.vcmd_reset_count == 1u &&
                  w->plat.tbu0On && w->plat.m1AxifeOn &&
                  w->plat.m1Rst0WhileTbu0Linked == 0u &&
                  w->plat.m1DpuMaskTouched == 0u &&
                  !w->plat.media1OffVoted);
        }

        /* Case 2A: Timeout (irq=0) with clean VCMD/VCD abort & AXIFEFlush -> soft VCMD reset + AXIFEEnable */
        if (ok) {
            w->plat.m1VcdSw1 = XRING_VCODEC_VCD_SW1_DEC_E;
            int r2a = xring_vcodec_vdec_recover_fault(&w->vdecFsm, &rops, &w->plat,
                                                      0u, 0xDEADBEEFu,
                                                      XRING_VCODEC_VCD_SW1_DEC_E, &resAbort);
            ok = (r2a == 0 &&
                  resAbort.action == XRING_VCODEC_FAULT_HARD_POWER_CYCLE &&
                  resAbort.vcmd_aborted && resAbort.vcmd_abort_idle &&
                  resAbort.vcd_aborted && resAbort.vcd_abort_cleared &&
                  resAbort.axife_flushed && resAbort.axife_flush_rc == 0 &&
                  !resAbort.power_cycled && resAbort.axife_enable_rc == 0 &&
                  resAbort.vcmd_reset_count == 1u &&
                  w->plat.tbu0On && w->plat.m1AxifeOn &&
                  w->plat.m1SmmuBypassCalls == 0u &&
                  w->plat.m1Rst0WhileTbu0Linked == 0u &&
                  w->plat.m1DpuMaskTouched == 0u &&
                  !w->plat.media1OffVoted);
        }

        /* Case 2B: VCMD BUS_ERR -> full xring_vdec_reset ordered power-domain cycle */
        if (ok) {
            w->plat.m1VcdSw1 = XRING_VCODEC_VCD_SW1_DEC_E;
            int rB = xring_vcodec_vdec_recover_fault(&w->vdecFsm, &rops, &w->plat,
                                                     XRING_VCODEC_VCMD_IRQ_BUS_ERR, 0xDEADBEEFu,
                                                     XRING_VCODEC_VCD_SW1_DEC_E, &resHard);
            ok = (rB == 0 &&
                  resHard.action == XRING_VCODEC_FAULT_HARD_POWER_CYCLE &&
                  resHard.vcmd_aborted && resHard.vcd_aborted && resHard.vcd_abort_cleared &&
                  resHard.axife_flushed && resHard.power_cycled &&
                  resHard.power_off_rc == 0 && resHard.power_on_rc == 0 &&
                  resHard.smmu_bypass_rc == XRING_MSMMU_OK && resHard.tbu0_relink_rc == 0 &&
                  resHard.axife_enable_rc == 0 && resHard.vcmd_reset_count == 1u &&
                  w->plat.tbu0On && w->plat.m1AxifeOn &&
                  w->plat.m1SmmuBypassCalls == 1u &&
                  w->plat.m1Rst0WhileTbu0Linked == 0u &&
                  w->plat.m1DpuMaskTouched == 0u &&
                  !w->plat.gate0TrapViolated &&
                  !w->plat.media1OffVoted);
        }

        (void)xring_vcodec_vdec_pm_power_off(&w->vdecFsm);
        if (ok) passed++;
    }

    /* 20. v2.5 AVCC/HVCC 00 00 01 XX (256..511 B) Normalizer Clash Fix & Annex-B Preservation */
    {
        size_t olen = 0u;
        bool ok = true;

        /* 20a. 349 B (00 00 01 5D) H.264 CABAC P-slice AVCC frame -> exact 00 00 00 01 41 ... */
        w->stAuIn[0] = 0u; w->stAuIn[1] = 0u; w->stAuIn[2] = 1u; w->stAuIn[3] = 0x5Du;
        w->stAuIn[4] = 0x41u; w->stAuIn[5] = 0x9Au;
        for (uint32_t k = 2u; k < 349u; ++k) w->stAuIn[4u + k] = static_cast<uint8_t>(0x30u + (k & 0x3Fu));
        ok = ok && (xring_d5500_normalize_au_to_annexb(w->stAuIn, 353u, nullptr, nullptr, 0u, 4u,
                                                       w->stAuOut, sizeof(w->stAuOut), &olen) == 0) &&
             (olen == 353u) &&
             (w->stAuOut[0] == 0u && w->stAuOut[1] == 0u && w->stAuOut[2] == 0u && w->stAuOut[3] == 1u) &&
             (w->stAuOut[4] == 0x41u && w->stAuOut[5] == 0x9Au);
        if (ok) {
            struct XringH264AuScanResult h264Scan;
            ok = (xring_h264_scan_annexb_au(w->stAuOut, olen, w->stSps, w->stPps, w->stRbsp, &h264Scan) == 0) &&
                 h264Scan.has_vcl_slice && (h264Scan.slice_nal_hdr == 0x41u);
        }

        /* 20b. 483 B (00 00 01 E3) HEVC Crop P-slice HVCC frame -> exact 00 00 00 01 02 01 ... */
        if (ok) {
            w->stAuIn[0] = 0u; w->stAuIn[1] = 0u; w->stAuIn[2] = 1u; w->stAuIn[3] = 0xE3u;
            w->stAuIn[4] = 0x02u; w->stAuIn[5] = 0x01u;
            for (uint32_t k = 2u; k < 483u; ++k) w->stAuIn[4u + k] = static_cast<uint8_t>(0x10u + (k & 0x3Fu));
            olen = 0u;
            ok = (xring_d5500_normalize_au_to_annexb(w->stAuIn, 487u, nullptr, nullptr, 0u, 4u,
                                                     w->stAuOut, sizeof(w->stAuOut), &olen) == 0) &&
                 (olen == 487u) &&
                 (w->stAuOut[0] == 0u && w->stAuOut[1] == 0u && w->stAuOut[2] == 0u && w->stAuOut[3] == 1u) &&
                 (w->stAuOut[4] == 0x02u && w->stAuOut[5] == 0x01u);
            if (ok) {
                struct XringHevcAuScanResult hevcScan;
                ok = (xring_hevc_scan_annexb_au(w->stAuOut, olen, w->stHVps, w->stHSps, w->stHPps,
                                                &w->stHScratch, &hevcScan) == 0) &&
                     hevcScan.has_vcl && (hevcScan.slice_nal_hdr0 == 0x02u) && (hevcScan.slice_nal_hdr1 == 0x01u);
            }
        }

        /* 20c. Genuine 3-byte Annex-B at clash length 361 B (00 00 01 65 88 ...) preserved verbatim */
        if (ok) {
            w->stAuIn[0] = 0u; w->stAuIn[1] = 0u; w->stAuIn[2] = 1u; w->stAuIn[3] = 0x65u; w->stAuIn[4] = 0x88u;
            for (uint32_t k = 5u; k < 361u; ++k) w->stAuIn[k] = static_cast<uint8_t>(k & 0xFFu);
            olen = 0u;
            ok = (xring_d5500_normalize_au_to_annexb(w->stAuIn, 361u, nullptr, nullptr, 0u, 4u,
                                                     w->stAuOut, sizeof(w->stAuOut), &olen) == 0) &&
                 (olen == 361u) &&
                 (w->stAuOut[2] == 1u && w->stAuOut[3] == 0x65u && w->stAuOut[4] == 0x88u);
        }

        if (ok) passed++;
    }

    /* 21. v2.6 H.264/HEVC B-Frame Reflist (L0/L1 + Swap), HEVC StFoll NumPocTotalCurr & Boot-Default Policy */
    {
        bool ok = true;

        /* 21a. H.264 B-slice POC-ordered L0/L1 (past+future AND all-past 8.2.4.2.4 L1 swap) + mirror regs */
        uint8_t bl0[XRING_H264_MAX_DPB_REFS];
        uint8_t bl1[XRING_H264_MAX_DPB_REFS];
        xring_h264_dpb_reset(&w->stDpb, 4u, 6u);
        w->stDpb.refs[0].in_use = true; w->stDpb.refs[0].poc = 0; w->stDpb.refs[0].pool_idx = 0u;
        w->stDpb.refs[1].in_use = true; w->stDpb.refs[1].poc = 8; w->stDpb.refs[1].pool_idx = 1u;
        xring_h264_build_b_init_reflists(&w->stDpb, 4, bl0, bl1);
        xring_h264_set_binit_rlist(w->s2a1Regs, bl0, bl1);
        ok = ok && (bl0[0] == 0u && bl0[1] == 1u) && (bl1[0] == 1u && bl1[1] == 0u) &&
             ((w->s2a1Regs[14] & 0x3FFu) == (0u | (1u << 5))) &&
             (w->s2a1Regs[14] == w->s2a1Regs[42]);
        /* All-past refs -> L1[0]/L1[1] swap */
        xring_h264_build_b_init_reflists(&w->stDpb, 12, bl0, bl1);
        ok = ok && (bl0[0] == 1u && bl0[1] == 0u) && (bl1[0] == 0u && bl1[1] == 1u);

        /* 21b. HEVC StFoll > 0 -> swreg[4][4:0] == max(NumPocTotalCurr,1) == 2 (NOT ref_count=3!) */
        if (ok) {
            memset(&w->stHSps[0], 0, sizeof(w->stHSps[0]));
            memset(&w->stHPps[0], 0, sizeof(w->stHPps[0]));
            memset(&w->stHSh, 0, sizeof(w->stHSh));
            w->stHSps[0].valid = true; w->stHSps[0].pic_width = 128u; w->stHSps[0].pic_height = 96u;
            w->stHSps[0].display_width = 128u; w->stHSps[0].display_height = 96u;
            w->stHSps[0].chroma_format_idc = 1u; w->stHSps[0].bit_depth_luma = 8u; w->stHSps[0].bit_depth_chroma = 8u;
            w->stHSps[0].log2_max_poc_lsb = 8u; w->stHSps[0].log2_min_cb_size = 3u; w->stHSps[0].log2_max_cb_size = 6u;
            w->stHSps[0].log2_min_tb_size = 2u; w->stHSps[0].log2_max_tb_size = 5u;
            w->stHPps[0].valid = true; w->stHPps[0].sps_id = 0u; w->stHPps[0].init_qp = 26u;
            w->stHPps[0].num_ref_idx_l0_default_active = 1u; w->stHPps[0].num_ref_idx_l1_default_active = 1u;
            xring_hevc_dpb_reset(&w->stHDpb, 6u);
            w->stHDpb.slots[0].in_use = true; w->stHDpb.slots[0].poc = 0; w->stHDpb.slots[0].pool_idx = 0u;
            w->stHDpb.slots[1].in_use = true; w->stHDpb.slots[1].poc = 4; w->stHDpb.slots[1].pool_idx = 1u;
            w->stHDpb.slots[2].in_use = true; w->stHDpb.slots[2].poc = 2; w->stHDpb.slots[2].pool_idx = 2u;
            w->stHSh.nal_unit_type = 0u;
            w->stHSh.slice_type = XRING_HEVC_SLICE_B;
            w->stHSh.active_st_rps.num_neg_pics = 1u;
            w->stHSh.active_st_rps.delta_poc_s0[0] = -1; w->stHSh.active_st_rps.used_s0[0] = 1u;
            w->stHSh.active_st_rps.num_pos_pics = 2u;
            w->stHSh.active_st_rps.delta_poc_s1[0] = +1; w->stHSh.active_st_rps.used_s1[0] = 1u;
            w->stHSh.active_st_rps.delta_poc_s1[1] = +3; w->stHSh.active_st_rps.used_s1[1] = 0u;
            xring_hevc_dpb_prepare_refs(&w->stHDpb, &w->stHSps[0], &w->stHSh, 1);
            w->stHFb.ppu_out_mode = XRING_HEVC_PPU0_OUT_NV12_8BIT;
            int rrc = xring_vdec_hevc_build_regs(&w->stHSps[0], &w->stHPps[0], &w->stHSh,
                                                 &w->stHDpb, &w->stHFb, 1u, w->s2a1Regs);
            ok = (rrc == 0 && w->stHDpb.ref_count == 3u && w->stHDpb.num_poc_total_curr == 2u &&
                  (w->s2a1Regs[4] & 0x1Fu) == 2u &&
                  w->stHDpb.ref_pic_list0[0] == 0u && w->stHDpb.ref_pic_list1[0] == 2u);
        }

        /* 21c. Boot-default vcodec.d5500=1 (!isQemu) truth table */
        ok = ok &&
             (xring_d5500_boot_default_enable(false, 0u, 0u) == 1u) &&
             (xring_d5500_boot_default_enable(true,  0u, 0u) == 0u) &&
             (xring_d5500_boot_default_enable(true,  1u, 0u) == 1u) &&
             (xring_d5500_boot_default_enable(false, 0u, 1u) == 0u) &&
             (xring_d5500_boot_default_enable(true,  1u, 1u) == 0u);

        if (ok) passed++;
    }

    kernelDmaReleaseAll(&w->dmaPool);
    IOFreeData(w, sizeof(VcodecSelftestWork));

    if (passedOut) *passedOut = passed;
    return (passed == 21u) ? 0 : -2;
}

/* ============================================================================
 * Persistent Refcounted VC9000D Hardware Session Bridge for AppleD5500
 * ============================================================================ */

static LiveVdecHwState *gD5500VdecHw = nullptr;
static uint32_t gD5500VdecRefCount = 0u;
static uint32_t gD5500VcdId = 0u;
static uint32_t gD5500VcdBld = 0u;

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
    uint32_t ok = (rc == 0 && passed == 21u) ? 1u : 0u;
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
    uint32_t argHw = 0u, argQemu = 0u, argD5500Val = 0u;
    (void)PE_parse_boot_argn("vcodec-hw", &argHw, sizeof(argHw));
    bool hasD5500Arg = PE_parse_boot_argn("vcodec-d5500", &argD5500Val, sizeof(argD5500Val));
    (void)PE_parse_boot_argn("violin_qemu", &argQemu, sizeof(argQemu));
    gIsQemu = (argQemu != 0u) ? 1u : 0u;
    uint32_t effD5500 = xring_d5500_boot_default_enable(hasD5500Arg, argD5500Val, gIsQemu);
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
        } else if (gPolicy.hw_mode == XRING_VCODEC_HW_VDEC_H264_IDR) {
            if (runLiveMode6VdecH264IdrLocked() == 0) {
                gActiveMode = XRING_VCODEC_HW_VDEC_H264_IDR;
            }
        } else if (gPolicy.hw_mode == XRING_VCODEC_HW_VDEC_HEVC8_IDR) {
            if (runLiveModeHevcIdrLocked(false) == 0) {
                gActiveMode = XRING_VCODEC_HW_VDEC_HEVC8_IDR;
            }
        } else if (gPolicy.hw_mode == XRING_VCODEC_HW_VDEC_HEVC10_IDR) {
            if (runLiveModeHevcIdrLocked(true) == 0) {
                gActiveMode = XRING_VCODEC_HW_VDEC_HEVC10_IDR;
            }
        }
    }

    uint32_t mode = gActiveMode;
    uint32_t qemu = gIsQemu;
    uint32_t smcBlk = __atomic_load_n(&gSmcC00Blocked, __ATOMIC_RELAXED);
    uint32_t mmio = __atomic_load_n(&gHwMmioTouches, __ATOMIC_RELAXED);
    if (lk) IOLockUnlock(lk);

    if (&xring_vcodec_d5500_boot_hook != nullptr) {
        xring_vcodec_d5500_boot_hook(effD5500, qemu);
    }

    kprintf("[XRING_VCODEC] init mode=%u qemu=%u d5500=%u m1disp=1 smcC00=%u mmio=%u\n",
            mode, qemu, effD5500, smcBlk, mmio);
    return 0;
}

int xring_vcodec_apply_runtime_knob(void)
{
    IOLock *lk = ensureVcodecLock();
    if (lk) IOLockLock(lk);
    ensureBootArgsParsedLocked();

    uint32_t req = __atomic_load_n(&violin_knob_vcodec_hw, __ATOMIC_ACQUIRE);
    if (req > static_cast<uint32_t>(XRING_VCODEC_HW_VDEC_HEVC10_IDR)) {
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
    } else if (req == static_cast<uint32_t>(XRING_VCODEC_HW_VDEC_H264_IDR)) {
        teardownLiveBridgeLocked();
        rc = runLiveMode6VdecH264IdrLocked();
        gActiveMode = (rc == 0) ? 6u : 0u;
    } else if (req == static_cast<uint32_t>(XRING_VCODEC_HW_VDEC_HEVC8_IDR)) {
        teardownLiveBridgeLocked();
        rc = runLiveModeHevcIdrLocked(false);
        gActiveMode = (rc == 0) ? 7u : 0u;
    } else if (req == static_cast<uint32_t>(XRING_VCODEC_HW_VDEC_HEVC10_IDR)) {
        teardownLiveBridgeLocked();
        rc = runLiveModeHevcIdrLocked(true);
        gActiveMode = (rc == 0) ? 8u : 0u;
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
    snap.s2a1_ran = gS2a1Ran;
    snap.s2a1_pass = gS2a1Pass;
    snap.s2a1_crc_match = gS2a1CrcMatch;
    snap.s2a1_dec_swreg1 = gS2a1DecSwreg1;
    snap.s2a1_y_crc32 = gS2a1YCrc32;
    snap.s2a1_uv_crc32 = gS2a1UvCrc32;
    snap.s2a1_nv12_crc32 = gS2a1Nv12Crc32;
    snap.s2a1_dt_us = gS2a1DtUs;
    snap.s2a1_err = gS2a1Err;
    snap.s2b_ran = gS2bRan;
    snap.s2b_mode = gS2bMode;
    snap.s2b_pass = gS2bPass;
    snap.s2b_crc_match = gS2bCrcMatch;
    snap.s2b_dec_swreg1 = gS2bDecSwreg1;
    snap.s2b_y_crc32 = gS2bYCrc32;
    snap.s2b_uv_crc32 = gS2bUvCrc32;
    snap.s2b_full_crc32 = gS2bFullCrc32;
    snap.s2b_dt_us = gS2bDtUs;
    snap.s2b_err = gS2bErr;
    if (lk) IOLockUnlock(lk);

    size_t n = xring_vcodec_format_diag_line(&snap, out, cap);
    if (out && cap > 0u && n + 64u < cap && &xring_vcodec_d5500_get_stats != nullptr) {
        uint32_t en = 0u, pub = 0u, sess = 0u, fok = 0u, ferr = 0u;
        int32_t lerr = 0;
        xring_vcodec_d5500_get_stats(&en, &pub, &sess, &fok, &ferr, &lerr);
        int extra = snprintf(out + n, cap - n, " d5500=en:%u,pub:%u,sess:%u,ok:%u,err:%u,lerr:%d",
                             en, pub, sess, fok, ferr, lerr);
        if (extra > 0 && static_cast<size_t>(extra) < (cap - n)) {
            n += static_cast<size_t>(extra);
        }
    }
    return n;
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

uint32_t xring_vcodec_is_qemu(void)
{
    IOLock *lk = ensureVcodecLock();
    if (lk) IOLockLock(lk);
    ensureBootArgsParsedLocked();
    uint32_t q = gIsQemu;
    if (lk) IOLockUnlock(lk);
    return q;
}

int xring_vcodec_d5500_hw_acquire(uint32_t *out_vcd_id, uint32_t *out_vcd_bld)
{
    IOLock *lk = ensureVcodecLock();
    if (lk) IOLockLock(lk);
    ensureBootArgsParsedLocked();
    if (gIsQemu != 0u) {
        if (lk) IOLockUnlock(lk);
        return -100;
    }
    if (gD5500VdecHw != nullptr && gD5500VdecRefCount > 0u) {
        gD5500VdecRefCount++;
        if (out_vcd_id)  *out_vcd_id  = gD5500VcdId;
        if (out_vcd_bld) *out_vcd_bld = gD5500VcdBld;
        if (lk) IOLockUnlock(lk);
        return 0;
    }

    auto *hw = reinterpret_cast<LiveVdecHwState *>(IOMallocZeroData(sizeof(LiveVdecHwState)));
    if (!hw) {
        if (lk) IOLockUnlock(lk);
        return -1;
    }
    if (!mapLiveVdecWindows(hw)) {
        unmapLiveVdecWindows(hw);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        if (lk) IOLockUnlock(lk);
        return -2;
    }

    struct XringVcodecVdecPmOps pmOps;
    fillLiveVdecPmOps(&pmOps);
    int rc = xring_vcodec_vdec_pm_init(&hw->pmFsm, &pmOps, hw, true);
    if (rc == 0) {
        rc = xring_vcodec_vdec_pm_power_on(&hw->pmFsm);
    }
    if (rc != 0) {
        unmapLiveVdecWindows(hw);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        if (lk) IOLockUnlock(lk);
        return rc;
    }

    uint32_t vcmdId = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_HW_ID);
    uint32_t vcdId  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_REG_HW_ID);
    uint32_t syn50  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_SYNTH_CFG * 4u);
    uint32_t bld309 = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_BUILD_ID * 4u);
    struct XringVcodecVcmdIdInfo vcmdInfo;
    struct XringVcodecVcdHwIdInfo vcdInfo;
    (void)xring_vcodec_decode_vcmd_hw_id(vcmdId, &vcmdInfo);
    (void)xring_vcodec_decode_vcd_hw_id(vcdId, &vcdInfo);
    if (!vcmdInfo.valid || !vcdInfo.valid || ((syn50 & (1u << 20)) == 0u)) {
        (void)xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
        unmapLiveVdecWindows(hw);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        if (lk) IOLockUnlock(lk);
        return -4;
    }

    struct XringMsmmuHwOps hops = { liveVdecSmmuRd32, liveVdecSmmuWr32, liveVdecSmmuWr64 };
    if (hw->pmFsm.tbu0_linked) {
        (void)liveVdecTbu0Ctrl(hw, false, 2u, 3u, 0u);
        hw->pmFsm.tbu0_linked = false;
    }
    int bpRc = xring_msmmu_hw_enable_bypass(&hops, hw, 10000u);
    int tbuRc = (bpRc == XRING_MSMMU_OK) ? liveVdecTbu0Ctrl(hw, true, 2u, 3u, 1u) : -1;
    if (tbuRc == 0) {
        hw->pmFsm.tbu0_linked = true;
    }
    if (bpRc != XRING_MSMMU_OK || tbuRc != 0) {
        (void)xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
        unmapLiveVdecWindows(hw);
        IOFreeData(hw, sizeof(LiveVdecHwState));
        if (lk) IOLockUnlock(lk);
        return -5;
    }

    gD5500VdecHw = hw;
    gD5500VdecRefCount = 1u;
    gD5500VcdId = vcdId;
    gD5500VcdBld = bld309;
    gLastVcmdId = vcmdId;
    gLastVcdId = vcdId;
    gLastVcdBuildId = bld309;
    if (out_vcd_id)  *out_vcd_id  = vcdId;
    if (out_vcd_bld) *out_vcd_bld = bld309;
    if (lk) IOLockUnlock(lk);
    kprintf("[XRING_D5500] HW acquired vcmd=0x%08x vcd=0x%08x bld=0x%08x syn50=0x%08x\n",
            vcmdId, vcdId, bld309, syn50);
    return 0;
}

static int liveVdecVcmdAbortCb(void *ctx)
{
    auto *hw = reinterpret_cast<LiveVdecHwState *>(ctx);
    return abortLiveVdecVcmd(hw);
}

static void liveVdecVcmdResetCb(void *ctx)
{
    auto *hw = reinterpret_cast<LiveVdecHwState *>(ctx);
    if (hw) resetLiveVdecVcmd(hw);
}

static uint32_t liveVdecVcdRd32Cb(void *ctx, uint32_t regOff)
{
    auto *hw = reinterpret_cast<LiveVdecHwState *>(ctx);
    if (!hw || !hw->vdec0.va) return 0u;
    return winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + regOff);
}

static void liveVdecVcdWr32Cb(void *ctx, uint32_t regOff, uint32_t val)
{
    auto *hw = reinterpret_cast<LiveVdecHwState *>(ctx);
    if (!hw || !hw->vdec0.va) return;
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + regOff, val);
}

static int liveVdecSmmuBypassCb(void *ctx)
{
    auto *hw = reinterpret_cast<LiveVdecHwState *>(ctx);
    if (!hw) return -1;
    struct XringMsmmuHwOps hops = { liveVdecSmmuRd32, liveVdecSmmuWr32, liveVdecSmmuWr64 };
    return xring_msmmu_hw_enable_bypass(&hops, hw, 10000u);
}

int xring_vcodec_d5500_hw_exec_vcmd(uint64_t cmd_pa, uint32_t cmd_bytes,
                                    uint64_t status_pa, uint32_t *status_va,
                                    uint32_t *out_sw1, uint32_t *out_irq,
                                    uint32_t *out_cycles, uint32_t *out_dt_us)
{
    (void)status_pa;
    if (cmd_pa == 0ULL || cmd_bytes < 8u || (cmd_bytes & 7u) != 0u || !status_va) {
        return -1;
    }
    IOLock *lk = ensureVcodecLock();
    if (lk) IOLockLock(lk);
    if (gIsQemu != 0u || !gD5500VdecHw || gD5500VdecRefCount == 0u) {
        if (lk) IOLockUnlock(lk);
        return -2;
    }

    LiveVdecHwState *hw = gD5500VdecHw;
    resetLiveVdecVcmd(hw);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 0x0u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_CTL, 0x5Fu);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_TIMEOUT, 0x80000000u | 50000000u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_CFG, 0x00100000u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ADDR_LSB,
            static_cast<uint32_t>(cmd_pa & 0xFFFFFFFFULL));
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ADDR_MSB,
            static_cast<uint32_t>(cmd_pa >> 32));
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_LENGTH, cmd_bytes / 8u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_EXE_ID, 0u);
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_RDY_CNT, 1u);

    uint64_t t0 = arm64ReadCntpct();
    uint64_t frq = arm64ReadCntfrq();
    winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CONTROL, 0x1u);
    gHwJobsSubmitted++;

    uint32_t irqStat = 0u;
    uint32_t polls = 0u;
    for (polls = 0u; polls < 2000u; ++polls) {
        irqStat = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS);
        if ((irqStat & 0x1Fu) != 0u) {
            winWr32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_INT_STATUS, irqStat & 0x1Fu);
            break;
        }
        IODelay(50u);
    }
    uint64_t t1 = arm64ReadCntpct();
    uint32_t dtUs = xring_vcodec_safe_dt_us(t0, t1, frq, polls * 50u);

    uint32_t liveSw1 = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_REG_INTERRUPT);
    arm64CacheInvalPoC(nullptr, status_va, 256u);
    uint32_t sw1 = status_va[1];
    uint32_t cyc = status_va[7];

    enum XringVcodecVdecFaultAction preAct = xring_vcodec_vdec_classify_fault(irqStat, sw1, liveSw1);
    if (preAct == XRING_VCODEC_FAULT_HARD_POWER_CYCLE) {
        uint32_t wst = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_WORK_STATE);
        uint32_t cmd = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_CMD_EXE);
        uint32_t ar  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALAR);
        uint32_t r   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALR);
        uint32_t aw  = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALAW);
        uint32_t b   = winRd32(&hw->vdec0, XRING_VCODEC_VDEC_OFF_VCMD + XRING_VCODEC_VCMD_REG_AXI_TOTALB);
        kprintf("[XRING_D5500] VDEC hard-fault snap irq=0x%x st=0x%08x cmd=0x%08x live=0x%08x axi(ar=%u,r=%u,aw=%u,b=%u)\n",
                irqStat, wst, cmd, liveSw1, ar, r, aw, b);
    }

    struct XringVcodecVdecRecoverOps rops;
    memset(&rops, 0, sizeof(rops));
    rops.vcmd_abort         = liveVdecVcmdAbortCb;
    rops.vcmd_reset         = liveVdecVcmdResetCb;
    rops.vcd_rd32           = liveVdecVcdRd32Cb;
    rops.vcd_wr32           = liveVdecVcdWr32Cb;
    rops.smmu_enable_bypass = liveVdecSmmuBypassCb;
    rops.udelay_fn          = liveVdecUdelay;
    rops.abort_poll_limit   = 2000u;

    struct XringVcodecVdecRecoverResult recRes;
    int recRc = xring_vcodec_vdec_recover_fault(&hw->pmFsm, &rops, hw, irqStat, sw1, liveSw1, &recRes);

    int rc = 0;
    if (recRes.action == XRING_VCODEC_FAULT_NONE) {
        gHwJobsCompleted++;
    } else {
        kprintf("[XRING_D5500] VDEC fault recover act=%u rc=%d irq=0x%x sw1=0x%08x live=0x%08x vcmd=%u/%u vcd=%u/%u fl=%u(%d) pwr=%u(off=%d,on=%d,bp=%d,tbu=%d,axi=%d)\n",
                static_cast<unsigned>(recRes.action), recRc, irqStat, sw1, liveSw1,
                recRes.vcmd_aborted ? 1u : 0u, recRes.vcmd_abort_idle ? 1u : 0u,
                recRes.vcd_aborted ? 1u : 0u, recRes.vcd_abort_cleared ? 1u : 0u,
                recRes.axife_flushed ? 1u : 0u, recRes.axife_flush_rc,
                recRes.power_cycled ? 1u : 0u, recRes.power_off_rc, recRes.power_on_rc,
                recRes.smmu_bypass_rc, recRes.tbu0_relink_rc, recRes.axife_enable_rc);
        rc = -3;
    }

    if (out_sw1)    *out_sw1 = sw1;
    if (out_irq)    *out_irq = irqStat;
    if (out_cycles) *out_cycles = cyc;
    if (out_dt_us)  *out_dt_us = dtUs;
    if (lk) IOLockUnlock(lk);
    return rc;
}

int xring_vcodec_d5500_hw_release(void)
{
    IOLock *lk = ensureVcodecLock();
    if (lk) IOLockLock(lk);
    if (!gD5500VdecHw || gD5500VdecRefCount == 0u) {
        if (lk) IOLockUnlock(lk);
        return 0;
    }
    gD5500VdecRefCount--;
    if (gD5500VdecRefCount > 0u) {
        if (lk) IOLockUnlock(lk);
        return 0;
    }
    LiveVdecHwState *hw = gD5500VdecHw;
    gD5500VdecHw = nullptr;
    int offRc = xring_vcodec_vdec_pm_power_off(&hw->pmFsm);
    unmapLiveVdecWindows(hw);
    IOFreeData(hw, sizeof(LiveVdecHwState));
    if (lk) IOLockUnlock(lk);
    kprintf("[XRING_D5500] HW released off=%d\n", offRc);
    return offRc;
}

} // extern "C"
