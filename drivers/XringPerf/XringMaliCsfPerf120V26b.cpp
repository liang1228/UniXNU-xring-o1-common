// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringMaliCsf.cpp — XNU arm64e IOKit KMD v2 for Xiaomi Pad 7S Pro (violin / XRING O1)
 * Immortalis-G925 MC16 (Mali CSF Arch v13 / Krake).
 *
 * Stage-9B-3 Capabilities:
 *   - Reuses freestanding Host-TDD-tested pure C11 cores:
 *       XringMaliCsfRegs.h, XringMaliCsfCore.c, XringMaliCsfKmdCore.c, XringMaliCsfABI.h
 *   - OEM firmware (mali_csffw.bin) is NEVER stored in Git; linked from build-local
 *     the build output directory via strong MaliCsfFwBlob.o overriding weak 0-byte fallback symbols.
 *   - TrustZone firewall guard (PRJ-060): NEVER accesses >= +0x800 in PERI_CRG or LPCTRL_GPU.
 *   - COHERENCY_NONE (0x1f): WC 16 KiB buffers + dmb osh / dsb oshst + explicit dcacheCivac
 *     / flush_dcache64 sync for host-imported (VK_EXT_external_memory_host / IOSurface) BOs.
 *   - Dynamic per-client 48-bit LPAE page-table slab pool (up to 2048 PT pages = 4 GiB VA).
 *   - Virtual clients (up to 64 concurrent AGXDeviceUserClient connections) multiplexed over
 *     hardware AS1..AS7 & CSG0..CSG6 (dedicated doorbells DB1..DB21) via LRU idle eviction.
 *   - PanVK v13 ABI v2: 22 selectors (BO_IMPORT, VM_MAP with bo_offset, 1..4 subqueue
 *     GROUP_CREATE/SUBMIT/WAIT/GET_STATE/DESTROY with 16-qword FLUSH_CACHE2+CALL+SYNC_SET64,
 *     chunked TILER_HEAP_CREATE/DESTROY, GET_TIMESTAMP, BO_CPU_SYNC) + NTNL sandbox tunnel.
 *   - Publishes registry-visible AGXAccelerator : public IOAcceleratorES after loading
 *     com.apple.iokit.IOGPUFamily, with MetalPluginName="NativeMaliMetal",
 *     MetalPluginClassName="NativeMaliMetalDevice", NativeSandboxGrantProcess="*".
 */

#include <IOKit/IOBufferMemoryDescriptor.h>
#include "P6MaliSeedSyncCore.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "XringMaliCsf.h"
#include "XringMaliCsfRegs.h"
#include "XringMaliCsfCore.h"
#include "XringMaliCsfABI.h"
#include "XringMaliCsfKmdCore.h"
#include "XringMaliIrqCore.h"
#include "XringMaliTpcCore.h"
#include "ViolinDpuTbuCoreV3.h"
#include "XringMaliG1IoregCore.h"
#include "PlanESiliconOptCore.h"
#include "ViolinTbuFallbackCoreV21.h"
#include "ViolinFastFbV24Core.h"
#include "ViolinMaliFaultRecoveryCoreV26b.h"
static_assert(VIOLIN_FASTFB_V24_CORE == 1u, "ViolinFastFbV24Core.h must be active");
static_assert(VIOLIN_MALI_SMOOTH_V25_CORE == 1u, "ViolinMaliSmoothCoreV25.h must be active");
static_assert(VIOLIN_MALI_SMOOTH_V26_CORE == 1u, "ViolinMaliSmoothCoreV26a.h must be active");
static_assert(VIOLIN_MALI_SMOOTH_V26A_HOTFIX == 1u, "Wave 3.0d v2.6a P0-4 AB-BA cure must be active");
static_assert(VIOLIN_MALI_V26A_DEFER_DPU_WAIT == 0u, "P0-4 deferred wait must stay disabled in v2.6a");
static_assert(VIOLIN_MALI_FAULT_V26B_CORE == 1u, "Wave 3.0e v2.6b Mali fault recovery core must be active");

extern "C" {
IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *),
                           void *context, uint32_t *readback, uint64_t *router);
IOReturn armcpu_spi_mask(uint32_t intid, bool masked);

volatile uint32_t xring_mali_irq_selftest_ok = 0u;
volatile uint32_t xring_mali_irq_attached    = 0u;
volatile uint32_t xring_mali_irq_storm_trips = 0u;
volatile uint64_t xring_mali_job_irq_count   = 0ULL;
volatile uint64_t xring_mali_mmu_irq_count   = 0ULL;
volatile uint64_t xring_mali_gpu_irq_count   = 0ULL;
volatile uint64_t xring_mali_irq_wakes       = 0ULL;
volatile uint64_t xring_mali_lpae_batch_flushes = 0ULL;
volatile uint32_t xring_mali_tpc_selftest_ok = 0u;
volatile uint32_t xring_mali_tpc_applied     = 0u;
volatile uint32_t xring_mali_tpc_cfg0        = 0u;

/* Plan C v7: Real GPU busy-time + in-flight telemetry for PM GPU DVFS */
volatile uint64_t xring_mali_busy_us_total      = 0ULL;
volatile uint64_t xring_mali_inflight_start_us  = 0ULL;
volatile uint32_t xring_mali_inflight_count     = 0u;

/* Plan C v7: ISR-safe DPU scanout hardware fence (protects shown_pa + pending_pa) */
volatile uint64_t xring_mali_dpu_fence_arms     = 0ULL;
volatile uint64_t xring_mali_dpu_fence_latches  = 0ULL;
volatile uint64_t xring_mali_dpu_fence_waits    = 0ULL;
volatile uint32_t xring_mali_dpu_fence_timeouts = 0u;
volatile uint64_t xring_mali_dpu_fence_pre_arms = 0ULL;
volatile uint64_t xring_mali_v21_par_cpu_syncs    = 0ULL;
volatile uint64_t xring_mali_v21_par_import_syncs = 0ULL;
volatile uint64_t xring_mali_v21_par_alloc_syncs  = 0ULL;
volatile uint64_t xring_mali_v24_cd_blocks        = 0ULL;
volatile uint64_t xring_mali_v24_nb_blocks        = 0ULL;
volatile uint64_t xring_mali_ro_clean_skips     = 0ULL;
volatile uint32_t xring_mali_v25_selftest_ok    = 0u;
volatile uint64_t xring_mali_v25_pa_flushes     = 0ULL;
volatile uint64_t xring_mali_v25_pa_fallbacks   = 0ULL;
volatile uint64_t xring_mali_v25_run_hits       = 0ULL;
volatile uint64_t xring_mali_v25_pool0_jobs     = 0ULL;
volatile uint64_t xring_mali_v25_pool1_jobs     = 0ULL;
volatile uint64_t xring_mali_v25_pool_fallbacks = 0ULL;
volatile uint64_t xring_mali_v25_ro_post_skips  = 0ULL;
extern volatile uint32_t violin_knob_perf120_mali_pa_flush __attribute__((weak_import));
extern volatile uint32_t violin_knob_perf120_v26_smooth __attribute__((weak_import));
volatile uint32_t xring_mali_v26_selftest_ok           = 0u;
volatile uint64_t xring_mali_v26_bb_prio_subs          = 0ULL;
volatile uint64_t xring_mali_v26_app_prio_subs         = 0ULL;
volatile uint64_t xring_mali_v26_evict_idle_hits       = 0ULL;
volatile uint64_t xring_mali_v26_evict_busy_hits       = 0ULL;
volatile uint64_t xring_mali_v26_evict_wait_us_max     = 0ULL;
volatile uint64_t xring_mali_v26_unmap_pa_flushes      = 0ULL;
volatile uint64_t xring_mali_v26_unmap_pa_fallbacks    = 0ULL;
volatile uint64_t xring_mali_v26_fence_overlap_hits    = 0ULL;
volatile uint64_t xring_mali_v26_fence_pre_waits       = 0ULL;
volatile uint64_t xring_mali_v26_fence_overlap_us_total = 0ULL;
volatile uint64_t xring_mali_v26_ro_vma_fixes          = 0ULL;
volatile uint64_t xring_mali_v26_seed_tracked_imports  = 0ULL;
volatile uint32_t xring_mali_v26b_selftest_ok          = 0u;
volatile uint64_t xring_mali_v26b_as_isolations        = 0ULL;
volatile uint64_t xring_mali_v26b_csg_fault_evicts     = 0ULL;
volatile uint64_t xring_mali_v26b_gpu_resets           = 0ULL;
volatile uint64_t xring_mali_v26b_replay_guards        = 0ULL;
volatile uint32_t xring_mali_v26b_last_fault_as        = 0u;
volatile uint32_t xring_mali_v26b_last_fault_status    = 0u;
volatile uint64_t xring_mali_v26b_last_fault_addr      = 0ULL;
}

static IOSimpleLock *gMaliDpuFenceLock = nullptr;
static ViolinDpuScanoutFenceV3 gMaliDpuFence{};
static uint32_t gMaliDpuFenceEvent = 0u;


extern "C" {
void kprintf(const char *fmt, ...);
void proc_selfname(char *buf, int size);
void flush_dcache64(addr64_t addr, unsigned count, int phys);
vm_offset_t phystokv_range(addr64_t paddr, vm_size_t *max_len);

/* Late-initialized AGXAccelerator symbols from XringMaliAccelerator.late.o */
void xring_mali_accelerator_static_init(void) __asm__("__GLOBAL__sub_I_XringMaliAccelerator.cpp");
IOService *xring_mali_accelerator_allocate(void);
unsigned xring_mali_accelerator_instance_size(void);

/* Weak OEM CSF firmware fallback overridden by build-local MaliCsfFwBlob.o in the build output directory */
__attribute__((weak)) extern const uint8_t xring_mali_fw_blob[1] = {0};
__attribute__((weak)) extern const uint32_t xring_mali_fw_size = 0u;

/* Live diagnostic telemetry consumed by [VIOLIN_HB5], [VIOLIN_METAL], and watchdog */
volatile uint32_t xring_mali_stage          = 0u;
volatile uint32_t xring_mali_ready          = 0u;
volatile uint32_t xring_mali_hw_live        = 0u;
volatile uint32_t xring_mali_gpu_id         = 0u;
volatile uint32_t xring_mali_glb_ver        = 0u;
volatile uint32_t xring_mali_memrepair_ok   = 0u;
volatile uint32_t xring_mali_selftest_ok    = 0u;
volatile uint64_t xring_mali_exec_us        = 0u;
volatile uint32_t xring_mali_submits        = 0u;
volatile uint32_t xring_mali_faults         = 0u;
volatile uint32_t xring_mali_clients        = 0u;
volatile uint32_t xring_mali_accel_published = 0u;
volatile uint32_t xring_mali_as_evictions   = 0u;
volatile uint32_t xring_mali_csg_evictions  = 0u;
volatile uint32_t xring_mali_csg_suspends   = 0u;
volatile uint32_t xring_mali_csg_resumes    = 0u;
volatile uint32_t xring_mali_host_imports   = 0u;

XringMaliMetalDiag xring_mali_metal_diag{};
char xring_mali_metal_rows[32][96]{};
volatile uint32_t xring_mali_metal_rows_seq = 0u;
} // extern "C"

namespace {

constexpr uint32_t kAs0PtTables          = 32u;   /* 128 KiB contiguous PT pool for MCU AS0 */
constexpr uint32_t kClientPtMaxSlabs     = 512u;  /* 512 x 16 KiB = 2048 x 4 KiB PT tables (~4 GiB VA) */
constexpr uint32_t kClientPtTablesPerSlab = 4u;   /* 4 x 4 KiB Mali PT tables per 16 KiB slab */
constexpr uint32_t kMaxClientQueues      = 4u;
constexpr uint32_t kMaxClientGroups      = 8u;
constexpr uint32_t kMaxClientTilerHeaps  = 8u;
constexpr uint32_t kHwUserAsSlots        = 7u;    /* AS1..AS7 */
constexpr uint32_t kHwUserCsgSlots       = 7u;    /* CSG0..CSG6 (each owns DB 1+slot*3 .. 3+slot*3 <= DB21) */
constexpr size_t   kHostWcPageSize       = static_cast<size_t>(XRING_MALI_HOST_WC_PAGE_SIZE); /* 16 KiB */
constexpr uint64_t kMaliPaLimit          = (1ULL << 40);
constexpr uint64_t kMaliPaMask4k         = 0x000000FFFFFFF000ULL;
constexpr uint64_t kMaliPaMask16k        = 0x000000FFFFFFC000ULL;

/*
 * MCU AS0 dynamic shared VA layout above firmware shared section (0x04000000..0x04010000):
 * Per CSG slot s (0..6): base = 0x04020000 + s * 0x20000 (128 KiB):
 *   +0x0000..+0x7FFF : 4 subqueues x (4 KiB uIn + 4 KiB uOut) = 32 KiB
 *   +0x8000..+0x17FFF: 64 KiB CSG suspend buffer (16 x 4 KiB pages)
 */
constexpr uint64_t kAs0SlotBaseVa        = 0x04020000ULL;
constexpr uint64_t kAs0SlotStrideVa      = 0x00020000ULL;
constexpr uint64_t kAs0SuspendOffsetVa   = 0x00008000ULL;
constexpr uint32_t kAs0SuspendPages      = 16u; /* 64 KiB >= live CSG0_SUSPEND_SZ (27,712 B) */

/* Client kernel-private VA strides (above XRING_MALI_USER_VA_MAX = 0xFD00_0000_0000) */
constexpr uint64_t kClientGroupVaStride  = 0x00100000ULL; /* 1 MiB per group (4 x 64K rings + 16K fence) */
constexpr uint64_t kClientTilerVaStride  = 0x20000000ULL; /* 512 MiB per tiler heap */

/* In-kernel live self-test VA layout in AS1 */
constexpr uint64_t kSelfTestRingVa       = 0x10000000ULL;
constexpr uint64_t kSelfTestDataVa       = 0x10010000ULL;
constexpr uint64_t kSelfTestSyncVa       = (kSelfTestDataVa + 0x40ULL);
constexpr uint64_t kSelfTestFence64Va    = (kSelfTestDataVa + 0x80ULL);
constexpr uint64_t kSelfTestSubStreamVa  = 0x10020000ULL;

inline uint64_t nowUs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ULL;
}

inline uint64_t readCntfrq()
{
    uint64_t f = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return f ? f : 38400000ULL;
}

inline void dmbOsh()
{
    __asm__ volatile("dmb osh" ::: "memory");
}

inline void dsbOshSt()
{
    __asm__ volatile("dsb oshst" ::: "memory");
}

inline uint32_t dcacheLineSize()
{
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uint32_t dminline = static_cast<uint32_t>((ctr >> 16) & 0xFu);
    uint32_t sz = 4u << dminline;
    return (sz >= 16u && sz <= 256u) ? sz : 64u;
}

inline void dcacheCivacRange(const void *va, size_t len)
{
    if (!va || len == 0u) return;
    const uint64_t line = dcacheLineSize();
    uintptr_t start = reinterpret_cast<uintptr_t>(va) & ~(static_cast<uintptr_t>(line) - 1u);
    uintptr_t end = reinterpret_cast<uintptr_t>(va) + len;
    __asm__ volatile("dsb ish" ::: "memory");
    for (uintptr_t p = start; p < end; p += static_cast<uintptr_t>(line)) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

inline void syncPhysRangeNoBarrier(addr64_t curPa, uint64_t rem, uint64_t line, bool cleanOnly)
{
    while (rem > 0u) {
        vm_size_t sub = static_cast<vm_size_t>(rem);
        vm_offset_t va = phystokv_range(curPa, &sub);
        if (!va || sub == 0u) break;
        uintptr_t p = static_cast<uintptr_t>(va) & ~(static_cast<uintptr_t>(line) - 1u);
        uintptr_t vaEnd = static_cast<uintptr_t>(va) + static_cast<uintptr_t>(sub);
        if (line == 64ULL) {
            if (cleanOnly) {
                for (; p + 256u <= vaEnd; p += 256u) {
                    __asm__ volatile(
                        "dc cvac, %0\n\t"
                        "dc cvac, %1\n\t"
                        "dc cvac, %2\n\t"
                        "dc cvac, %3\n\t"
                        :: "r"(p), "r"(p + 64u), "r"(p + 128u), "r"(p + 192u) : "memory");
                }
                for (; p < vaEnd; p += 64u) {
                    __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
                }
            } else {
                for (; p + 256u <= vaEnd; p += 256u) {
                    __asm__ volatile(
                        "dc civac, %0\n\t"
                        "dc civac, %1\n\t"
                        "dc civac, %2\n\t"
                        "dc civac, %3\n\t"
                        :: "r"(p), "r"(p + 64u), "r"(p + 128u), "r"(p + 192u) : "memory");
                }
                for (; p < vaEnd; p += 64u) {
                    __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
                }
            }
        } else {
            if (cleanOnly) {
                for (; p < vaEnd; p += static_cast<uintptr_t>(line)) {
                    __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
                }
            } else {
                for (; p < vaEnd; p += static_cast<uintptr_t>(line)) {
                    __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
                }
            }
        }
        curPa += static_cast<addr64_t>(sub);
        rem -= static_cast<uint64_t>(sub);
    }
}

inline void syncDescriptorPhysCacheNoBarrier(IOMemoryDescriptor *desc, uint64_t offset, uint64_t size, uint64_t line, bool cleanOnly)
{
    if (!desc || size == 0u) return;
    uint64_t pos = offset;
    uint64_t end = offset + size;
    while (pos < end) {
        IOByteCount segLen = 0;
        addr64_t pa = desc->getPhysicalSegment(static_cast<IOByteCount>(pos), &segLen, kIOMemoryMapperNone);
        if (!pa || segLen == 0u) break;
        uint64_t chunk = segLen;
        if (chunk > (end - pos)) chunk = end - pos;
        syncPhysRangeNoBarrier(pa, chunk, line, cleanOnly);
        pos += chunk;
    }
}

inline void syncPhysRunsNoBarrier(const ViolinMaliPhysRun *runs, uint32_t runCount,
                                  uint64_t offset, uint64_t size, uint64_t line, bool cleanOnly)
{
    if (!runs || runCount == 0u || size == 0ULL) return;
    uint64_t runOff = 0ULL;
    const uint64_t reqEnd = offset + size;
    for (uint32_t r = 0u; r < runCount && runOff < reqEnd; ++r) {
        uint64_t pa = 0ULL, len = 0ULL;
        if (violin_mali_phys_run_intersect_slice(runOff, &runs[r], offset, size, &pa, &len)) {
            syncPhysRangeNoBarrier(static_cast<addr64_t>(pa), len, line, cleanOnly);
        }
        runOff += runs[r].len;
    }
}

constexpr uint32_t kMaliSyncPrimaryWorkers = 3u; /* Pool 0: 3 workers + caller = 4 cores (backboardd/large) */
constexpr uint32_t kMaliSyncClientWorkers  = 2u; /* Pool 1: 2 workers + caller = 3 cores (concurrent apps) */
constexpr uint32_t kMaliSyncMaxBos = 256u;

struct MaliSyncPool {
    IOLock *lock = nullptr;
    uint32_t workersReady = 0u;
    bool active = false;
    uint32_t jobGen = 0u;
    uint32_t remaining = 0u;
    IOMemoryDescriptor *descs[kMaliSyncMaxBos] = {};
    uint64_t sizes[kMaliSyncMaxBos] = {};
    const ViolinMaliPhysRun *runs[kMaliSyncMaxBos] = {};
    uint32_t runCounts[kMaliSyncMaxBos] = {};
    uint32_t boCount = 0u;
    uint64_t baseOff = 0ULL;
    uint64_t totalBytes = 0ULL;
    uint64_t lineSize = 64ULL;
    bool cleanOnly = true;
};

static IOLock *gMaliSyncArbLock = nullptr;
static MaliSyncPool gMaliSyncPools[VIOLIN_MALI_SYNC_POOL_COUNT] = {};

static void syncBoSliceNoBarrierEx(IOMemoryDescriptor *const *descs, const uint64_t *sizes,
                                   const ViolinMaliPhysRun *const *runs, const uint32_t *runCounts,
                                   uint32_t count, uint64_t totalBytes, uint32_t partIdx,
                                   uint32_t partCount, uint64_t line, bool cleanOnly)
{
    if (count == 0u || totalBytes == 0ULL || partCount == 0u || partIdx >= partCount) return;
    uint64_t partBytes = ((totalBytes + partCount - 1ULL) / partCount + 63ULL) & ~63ULL;
    uint64_t sStart = static_cast<uint64_t>(partIdx) * partBytes;
    if (sStart >= totalBytes) return;
    uint64_t sEnd = sStart + partBytes;
    if (sEnd > totalBytes) sEnd = totalBytes;
    uint64_t cur = 0ULL;
    for (uint32_t i = 0u; i < count && cur < sEnd; ++i) {
        uint64_t sz = sizes[i];
        uint64_t next = cur + sz;
        if (next > sStart) {
            uint64_t boOff = (sStart > cur) ? (sStart - cur) : 0ULL;
            uint64_t boEnd = (sEnd < next) ? (sEnd - cur) : sz;
            if (boEnd > boOff) {
                if (runs && runCounts && runs[i] != nullptr && runCounts[i] > 0u) {
                    syncPhysRunsNoBarrier(runs[i], runCounts[i], boOff, boEnd - boOff, line, cleanOnly);
                } else {
                    syncDescriptorPhysCacheNoBarrier(descs[i], boOff, boEnd - boOff, line, cleanOnly);
                }
            }
        }
        cur = next;
    }
}

static void xring_mali_sync_worker(void *arg, wait_result_t)
{
    const uintptr_t packed = reinterpret_cast<uintptr_t>(arg);
    const uint32_t poolIdx = static_cast<uint32_t>((packed >> 8) & 0xFFu);
    const uint32_t workerIdx = static_cast<uint32_t>(packed & 0xFFu);
    if (poolIdx >= VIOLIN_MALI_SYNC_POOL_COUNT) return;
    MaliSyncPool &pool = gMaliSyncPools[poolIdx];
    uint32_t myGen = 0u;
    for (;;) {
        IOLockLock(pool.lock);
        while (pool.jobGen == myGen) {
            IOLockSleep(pool.lock, &pool.jobGen, THREAD_UNINT);
        }
        myGen = pool.jobGen;
        const uint32_t count = pool.boCount;
        const uint64_t baseOff = pool.baseOff;
        const uint64_t totalBytes = pool.totalBytes;
        const uint64_t line = pool.lineSize;
        const bool cleanOnly = pool.cleanOnly;
        const uint32_t parts = pool.workersReady + 1u;
        IOLockUnlock(pool.lock);

        __asm__ volatile("dsb ish" ::: "memory");
        if (count == 1u && baseOff != 0ULL) {
            uint64_t so = 0ULL, sl = 0ULL;
            if (violin_mali_sync_slice_bounds(baseOff, totalBytes, workerIdx + 1u, parts, &so, &sl)) {
                if (pool.runs[0] != nullptr && pool.runCounts[0] > 0u) {
                    syncPhysRunsNoBarrier(pool.runs[0], pool.runCounts[0], so, sl, line, cleanOnly);
                } else {
                    syncDescriptorPhysCacheNoBarrier(pool.descs[0], so, sl, line, cleanOnly);
                }
            }
        } else {
            syncBoSliceNoBarrierEx(pool.descs, pool.sizes, pool.runs, pool.runCounts,
                                   count, totalBytes, workerIdx + 1u, parts, line, cleanOnly);
        }
        /* ARMv8/v9: every worker CPU MUST complete its own dc cvac/civac to PoC before
         * waking caller; caller's dsb sy only drains cache ops issued on caller CPU! */
        __asm__ volatile("dsb sy" ::: "memory");

        IOLockLock(pool.lock);
        if (pool.remaining > 0u && --pool.remaining == 0u) {
            IOLockWakeup(pool.lock, &pool.remaining, true);
        }
        IOLockUnlock(pool.lock);
    }
}

static void xring_mali_sync_pool_init()
{
    if (gMaliSyncArbLock) return;
    gMaliSyncArbLock = IOLockAlloc();
    if (!gMaliSyncArbLock) return;
    static const uint32_t kWorkersPerPool[VIOLIN_MALI_SYNC_POOL_COUNT] = {
        kMaliSyncPrimaryWorkers,
        kMaliSyncClientWorkers,
    };
    for (uint32_t p = 0u; p < VIOLIN_MALI_SYNC_POOL_COUNT; ++p) {
        gMaliSyncPools[p].lock = IOLockAlloc();
        if (!gMaliSyncPools[p].lock) continue;
        uint32_t started = 0u;
        for (uint32_t i = 0u; i < kWorkersPerPool[p]; ++i) {
            thread_t thr = nullptr;
            const uintptr_t arg = (static_cast<uintptr_t>(p) << 8) | static_cast<uintptr_t>(i);
            if (kernel_thread_start(xring_mali_sync_worker, reinterpret_cast<void *>(arg), &thr) == KERN_SUCCESS) {
                thread_deallocate(thr);
                ++started;
            } else {
                break;
            }
        }
        gMaliSyncPools[p].workersReady = started;
    }
    kprintf("[XRING_MALI_SYNC] dual pools ready p0=%u p1=%u\n",
            gMaliSyncPools[0].workersReady, gMaliSyncPools[1].workersReady);
}

static int acquireMaliSyncPool(bool preferPrimary, uint64_t totalBytes, uint64_t minParBytes)
{
    if (!gMaliSyncArbLock || totalBytes < minParBytes) return VIOLIN_MALI_SYNC_POOL_NONE;
    IOLockLock(gMaliSyncArbLock);
    const int idx = violin_mali_pick_sync_pool(
        preferPrimary, totalBytes, minParBytes,
        gMaliSyncPools[0].lock != nullptr && gMaliSyncPools[0].workersReady > 0u,
        gMaliSyncPools[0].active,
        gMaliSyncPools[1].lock != nullptr && gMaliSyncPools[1].workersReady > 0u,
        gMaliSyncPools[1].active);
    if (idx >= 0 && idx < static_cast<int>(VIOLIN_MALI_SYNC_POOL_COUNT)) {
        gMaliSyncPools[idx].active = true;
    }
    IOLockUnlock(gMaliSyncArbLock);
    if (idx == VIOLIN_MALI_SYNC_POOL_PRIMARY) {
        __atomic_fetch_add(&xring_mali_v25_pool0_jobs, 1ULL, __ATOMIC_RELAXED);
    } else if (idx == VIOLIN_MALI_SYNC_POOL_CLIENT) {
        __atomic_fetch_add(&xring_mali_v25_pool1_jobs, 1ULL, __ATOMIC_RELAXED);
    } else if (totalBytes >= minParBytes) {
        __atomic_fetch_add(&xring_mali_v25_pool_fallbacks, 1ULL, __ATOMIC_RELAXED);
    }
    return idx;
}

static void releaseMaliSyncPool(int idx)
{
    if (!gMaliSyncArbLock || idx < 0 || idx >= static_cast<int>(VIOLIN_MALI_SYNC_POOL_COUNT)) return;
    IOLockLock(gMaliSyncArbLock);
    gMaliSyncPools[idx].active = false;
    IOLockUnlock(gMaliSyncArbLock);
}

static uint32_t xring_mali_sync_batch_ex(IOMemoryDescriptor *const *descs, const uint64_t *sizes,
                                         const ViolinMaliPhysRun *const *runs, const uint32_t *runCounts,
                                         uint32_t count, uint64_t totalBytes, uint64_t line,
                                         bool cleanOnly, bool preferPrimary)
{
    if (count == 0u || totalBytes == 0ULL) return 0u;
    const int poolIdx = acquireMaliSyncPool(preferPrimary, totalBytes, (2ULL << 20));
    if (poolIdx >= 0) {
        MaliSyncPool &pool = gMaliSyncPools[poolIdx];
        IOLockLock(pool.lock);
        for (uint32_t k = 0u; k < count; ++k) {
            pool.descs[k] = descs[k];
            pool.sizes[k] = sizes[k];
            pool.runs[k] = runs ? runs[k] : nullptr;
            pool.runCounts[k] = runCounts ? runCounts[k] : 0u;
        }
        pool.boCount = count;
        pool.baseOff = 0ULL;
        pool.totalBytes = totalBytes;
        pool.lineSize = line;
        pool.cleanOnly = cleanOnly;
        pool.remaining = pool.workersReady;
        const uint32_t parts = pool.workersReady + 1u;
        ++pool.jobGen;
        IOLockWakeup(pool.lock, &pool.jobGen, false);
        IOLockUnlock(pool.lock);

        syncBoSliceNoBarrierEx(descs, sizes, runs, runCounts, count, totalBytes, 0u, parts, line, cleanOnly);
        __asm__ volatile("dsb sy" ::: "memory");

        IOLockLock(pool.lock);
        while (pool.remaining != 0u) {
            IOLockSleep(pool.lock, &pool.remaining, THREAD_UNINT);
        }
        IOLockUnlock(pool.lock);
        releaseMaliSyncPool(poolIdx);
        return 1u;
    }
    for (uint32_t k = 0u; k < count; ++k) {
        if (runs && runCounts && runs[k] != nullptr && runCounts[k] > 0u) {
            syncPhysRunsNoBarrier(runs[k], runCounts[k], 0u, sizes[k], line, cleanOnly);
        } else {
            syncDescriptorPhysCacheNoBarrier(descs[k], 0u, sizes[k], line, cleanOnly);
        }
    }
    return 0u;
}

static uint32_t xring_mali_sync_batch(IOMemoryDescriptor *const *descs, const uint64_t *sizes,
                                      uint32_t count, uint64_t totalBytes, uint64_t line, bool cleanOnly)
{
    return xring_mali_sync_batch_ex(descs, sizes, nullptr, nullptr, count, totalBytes, line, cleanOnly, false);
}

static uint32_t xring_mali_sync_range_ex(IOMemoryDescriptor *desc, uint64_t baseOff,
                                         uint64_t totalBytes, uint64_t line, bool cleanOnly,
                                         const ViolinMaliPhysRun *runs, uint32_t runCount,
                                         bool preferPrimary)
{
    if (!desc || totalBytes == 0ULL) return 0u;
    __asm__ volatile("dsb ish" ::: "memory");
    const int poolIdx = acquireMaliSyncPool(preferPrimary, totalBytes, VIOLIN_MALI_V21_PAR_THRESHOLD_BYTES);
    if (poolIdx >= 0) {
        MaliSyncPool &pool = gMaliSyncPools[poolIdx];
        IOLockLock(pool.lock);
        pool.descs[0] = desc;
        pool.sizes[0] = totalBytes;
        pool.runs[0] = runs;
        pool.runCounts[0] = runCount;
        pool.boCount = 1u;
        pool.baseOff = baseOff;
        pool.totalBytes = totalBytes;
        pool.lineSize = line;
        pool.cleanOnly = cleanOnly;
        pool.remaining = pool.workersReady;
        const uint32_t parts = pool.workersReady + 1u;
        ++pool.jobGen;
        IOLockWakeup(pool.lock, &pool.jobGen, false);
        IOLockUnlock(pool.lock);

        uint64_t so = 0ULL, sl = 0ULL;
        if (violin_mali_sync_slice_bounds(baseOff, totalBytes, 0u, parts, &so, &sl)) {
            if (runs != nullptr && runCount > 0u) {
                syncPhysRunsNoBarrier(runs, runCount, so, sl, line, cleanOnly);
            } else {
                syncDescriptorPhysCacheNoBarrier(desc, so, sl, line, cleanOnly);
            }
        }
        __asm__ volatile("dsb sy" ::: "memory");

        IOLockLock(pool.lock);
        while (pool.remaining != 0u) {
            IOLockSleep(pool.lock, &pool.remaining, THREAD_UNINT);
        }
        IOLockUnlock(pool.lock);
        releaseMaliSyncPool(poolIdx);
        return 1u;
    }
    if (runs != nullptr && runCount > 0u) {
        syncPhysRunsNoBarrier(runs, runCount, baseOff, totalBytes, line, cleanOnly);
    } else {
        syncDescriptorPhysCacheNoBarrier(desc, baseOff, totalBytes, line, cleanOnly);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    return 0u;
}

static uint32_t xring_mali_sync_range(IOMemoryDescriptor *desc, uint64_t baseOff,
                                      uint64_t totalBytes, uint64_t line, bool cleanOnly)
{
    return xring_mali_sync_range_ex(desc, baseOff, totalBytes, line, cleanOnly, nullptr, 0u, false);
}

static int gMaliWaitSleepToken = 0;
static inline void xring_mali_wait_sleep_us(uint32_t us)
{
    uint64_t deadline = 0ULL;
    clock_interval_to_deadline(us, NSEC_PER_USEC, &deadline);
    (void)assert_wait_deadline_with_leeway(
        &gMaliWaitSleepToken, THREAD_UNINT,
        TIMEOUT_URGENCY_SYS_CRITICAL | TIMEOUT_URGENCY_LEEWAY, deadline, 0ULL);
    (void)thread_block(THREAD_CONTINUE_NULL);
}

inline void flushDescriptorPhysCache(IOMemoryDescriptor *desc, uint64_t offset, uint64_t size)
{
    if (!desc || size == 0u) return;
    uint64_t pos = offset;
    uint64_t end = offset + size;
    while (pos < end) {
        IOByteCount segLen = 0;
        addr64_t pa = desc->getPhysicalSegment(static_cast<IOByteCount>(pos), &segLen, kIOMemoryMapperNone);
        if (!pa || segLen == 0u) break;
        uint64_t chunk = segLen;
        if (chunk > (end - pos)) chunk = end - pos;
        if (chunk > 0x40000000ULL) chunk = 0x40000000ULL;
        flush_dcache64(pa, static_cast<unsigned>(chunk), 1);
        pos += chunk;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

inline void smcCall4(uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t out[4])
{
    register uint64_t x0 __asm__("x0") = fid;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                     :
                     : "x4", "x5", "x6", "x7", "memory");
    out[0] = x0; out[1] = x1; out[2] = x2; out[3] = x3;
}

struct MaliDmaBuf {
    IOBufferMemoryDescriptor *desc = nullptr;
    uint8_t *cpu = nullptr;
    uint64_t pa = 0;
    size_t bytes = 0;
    bool prepared = false;
    bool contiguous = false;
    bool wc = false;

    bool allocContig(size_t sz)
    {
        release();
        if (sz == 0u || (sz & 4095u) != 0u) return false;
        IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
        desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, opts, sz, kMaliPaMask4k);
        if (!desc) return false;
        if (desc->prepare() != kIOReturnSuccess) {
            release();
            return false;
        }
        prepared = true;
        cpu = static_cast<uint8_t *>(desc->getBytesNoCopy());
        IOByteCount segLen = 0;
        addr64_t phys = desc->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
        if (!cpu || !phys || (phys & 4095ULL) != 0ULL || segLen < sz || phys + sz > kMaliPaLimit) {
            release();
            return false;
        }
        pa = static_cast<uint64_t>(phys);
        bytes = sz;
        contiguous = true;
        wc = false;
        bzero(cpu, sz);
        dcacheCivacRange(cpu, sz);
        return true;
    }

    bool allocContigWc(size_t sz)
    {
        release();
        uint64_t aligned = xring_mali_align_wc_size(static_cast<uint64_t>(sz));
        if (aligned == 0ULL) return false;
        size_t allocSz = static_cast<size_t>(aligned);
        IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                            static_cast<IOOptionBits>(kIOMapWriteCombineCache);
        desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, opts, allocSz, kMaliPaMask16k);
        if (!desc) return false;
        if (desc->prepare() != kIOReturnSuccess) {
            release();
            return false;
        }
        prepared = true;
        cpu = static_cast<uint8_t *>(desc->getBytesNoCopy());
        IOByteCount segLen = 0;
        addr64_t phys = desc->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
        if (!cpu || !phys || (phys & (kHostWcPageSize - 1u)) != 0ULL ||
            segLen < allocSz || phys + allocSz > kMaliPaLimit) {
            release();
            return false;
        }
        pa = static_cast<uint64_t>(phys);
        bytes = allocSz;
        contiguous = true;
        wc = true;
        bzero(cpu, allocSz);
        dsbOshSt();
        flushDescriptorPhysCache(desc, 0u, allocSz);
        return true;
    }

    bool allocScatter(size_t sz)
    {
        release();
        if (sz == 0u || (sz & 4095u) != 0u) return false;
        IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryMapperNone);
        desc = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, opts, sz, 4096);
        if (!desc) return false;
        if (desc->prepare() != kIOReturnSuccess) {
            release();
            return false;
        }
        prepared = true;
        cpu = static_cast<uint8_t *>(desc->getBytesNoCopy());
        if (!cpu) {
            release();
            return false;
        }
        for (size_t off = 0; off < sz; off += 4096u) {
            IOByteCount segLen = 0;
            addr64_t phys = desc->getPhysicalSegment(off, &segLen, kIOMemoryMapperNone);
            if (!phys || (phys & 4095ULL) != 0ULL || segLen < 4096u || phys + 4096ULL > kMaliPaLimit) {
                release();
                return false;
            }
        }
        IOByteCount firstLen = 0;
        pa = static_cast<uint64_t>(desc->getPhysicalSegment(0, &firstLen, kIOMemoryMapperNone));
        bytes = sz;
        contiguous = (firstLen >= sz);
        wc = false;
        bzero(cpu, sz);
        dcacheCivacRange(cpu, sz);
        return true;
    }

    bool allocScatterWc(size_t sz)
    {
        release();
        uint64_t aligned = xring_mali_align_wc_size(static_cast<uint64_t>(sz));
        if (aligned == 0ULL) return false;
        size_t allocSz = static_cast<size_t>(aligned);
        IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                            static_cast<IOOptionBits>(kIOMemoryPageable) |
                            static_cast<IOOptionBits>(kIOMapWriteCombineCache);
        desc = IOBufferMemoryDescriptor::inTaskWithOptions(nullptr, opts, allocSz, 4096);
        if (!desc) return false;
        if (desc->prepare() != kIOReturnSuccess) {
            release();
            return false;
        }
        prepared = true;
        for (size_t off = 0; off < allocSz; off += 4096u) {
            IOByteCount segLen = 0;
            addr64_t phys = desc->getPhysicalSegment(off, &segLen, kIOMemoryMapperNone);
            if (!phys || (phys & 4095ULL) != 0ULL || segLen < 4096u || phys + 4096ULL > kMaliPaLimit) {
                release();
                return false;
            }
        }
        IOMemoryMap *kmap = desc->createMappingInTask(
            kernel_task, 0, static_cast<IOOptionBits>(kIOMapAnywhere | kIOMapWriteCombineCache));
        if (!kmap || !kmap->getVirtualAddress()) {
            if (kmap) kmap->release();
            release();
            return false;
        }
        bzero(reinterpret_cast<void *>(kmap->getVirtualAddress()), allocSz);
        dsbOshSt();
        kmap->release();
        flushDescriptorPhysCache(desc, 0u, allocSz);
        IOByteCount firstLen = 0;
        pa = static_cast<uint64_t>(desc->getPhysicalSegment(0, &firstLen, kIOMemoryMapperNone));
        bytes = allocSz;
        contiguous = (firstLen >= allocSz);
        wc = true;
        return true;
    }

    uint64_t pagePa(size_t pageIdx) const
    {
        if (!desc || pageIdx * 4096u >= bytes) return 0ULL;
        IOByteCount segLen = 0;
        return static_cast<uint64_t>(desc->getPhysicalSegment(pageIdx * 4096u, &segLen, kIOMemoryMapperNone));
    }

    void release()
    {
        if (desc) {
            if (prepared) {
                desc->complete();
                prepared = false;
            }
            desc->release();
            desc = nullptr;
        }
        cpu = nullptr;
        pa = 0;
        bytes = 0;
        contiguous = false;
        wc = false;
    }
};

/* Dynamic per-client 4 KiB LPAE page-table slab pool (16 KiB slabs = 4 Mali PT tables each) */
struct MaliDynPtPool {
    struct Slab {
        MaliDmaBuf buf;
        uint32_t nextSub = 0;
    };
    Slab *slabs = nullptr;
    uint32_t slabCount = 0;
    bool batchFlush = false;
    uint8_t *pendingDirtyPage = nullptr;
    ViolinMaliDirtyPtTracker dirtyPt{};

    uint64_t cpuToPa(const uint8_t *cpu) const
    {
        if (!slabs || !cpu) return 0ULL;
        const uintptr_t addr = reinterpret_cast<uintptr_t>(cpu);
        for (uint32_t i = 0u; i < slabCount; ++i) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(slabs[i].buf.cpu);
            if (addr >= base && addr < base + kHostWcPageSize) {
                return slabs[i].buf.pa + static_cast<uint64_t>(addr - base);
            }
        }
        return 0ULL;
    }

    void recordDirtyCpu(const uint8_t *cpu)
    {
        violin_mali_pt_tracker_record(&dirtyPt, cpuToPa(cpu));
    }

    static xring_mali_err_t allocPageCb(void *cookie, uint64_t *paOut, uint8_t **cpuOut)
    {
        auto *self = static_cast<MaliDynPtPool *>(cookie);
        if (!self || !paOut || !cpuOut) return XRING_MALI_ERR_INVAL;
        if (!self->slabs) {
            self->slabs = IONewData(Slab, kClientPtMaxSlabs);
            if (!self->slabs) return XRING_MALI_ERR_OOM;
            bzero(self->slabs, sizeof(Slab) * kClientPtMaxSlabs);
        }
        if (self->slabCount == 0u || self->slabs[self->slabCount - 1u].nextSub >= kClientPtTablesPerSlab) {
            if (self->slabCount >= kClientPtMaxSlabs) return XRING_MALI_ERR_OOM;
            Slab &s = self->slabs[self->slabCount];
            if (!s.buf.allocContig(kHostWcPageSize)) return XRING_MALI_ERR_OOM;
            s.nextSub = 0u;
            self->slabCount++;
        }
        Slab &cur = self->slabs[self->slabCount - 1u];
        uint32_t sub = cur.nextSub++;
        uint64_t off = static_cast<uint64_t>(sub) * XRING_MALI_PAGE_SIZE;
        *paOut = cur.buf.pa + off;
        *cpuOut = cur.buf.cpu + off;
        return XRING_MALI_OK;
    }

    static uint8_t *paToCpuCb(void *cookie, uint64_t pa)
    {
        auto *self = static_cast<MaliDynPtPool *>(cookie);
        if (!self || !self->slabs) return nullptr;
        for (uint32_t i = 0; i < self->slabCount; ++i) {
            uint64_t base = self->slabs[i].buf.pa;
            if (pa >= base && pa < base + kHostWcPageSize) {
                return self->slabs[i].buf.cpu + (pa - base);
            }
        }
        return nullptr;
    }

    static void flushPageCb(void *cookie, uint8_t *cpu)
    {
        auto *self = static_cast<MaliDynPtPool *>(cookie);
        if (self && self->batchFlush) {
            if (self->pendingDirtyPage == cpu) {
                return;
            }
            self->recordDirtyCpu(cpu);
            if (self->pendingDirtyPage != nullptr) {
                dcacheCivacRange(self->pendingDirtyPage, XRING_MALI_PAGE_SIZE);
                __atomic_add_fetch(&xring_mali_lpae_batch_flushes, 1ULL, __ATOMIC_RELAXED);
            }
            self->pendingDirtyPage = cpu;
            return;
        }
        if (self) self->recordDirtyCpu(cpu);
        dcacheCivacRange(cpu, XRING_MALI_PAGE_SIZE);
    }

    void beginBatchFlush() { batchFlush = true; pendingDirtyPage = nullptr; violin_mali_pt_tracker_reset(&dirtyPt); }
    void endBatchFlush()
    {
        if (pendingDirtyPage != nullptr) {
            dcacheCivacRange(pendingDirtyPage, XRING_MALI_PAGE_SIZE);
            __atomic_add_fetch(&xring_mali_lpae_batch_flushes, 1ULL, __ATOMIC_RELAXED);
            pendingDirtyPage = nullptr;
        }
        batchFlush = false;
    }

    void release()
    {
        if (slabs) {
            for (uint32_t i = 0; i < slabCount; ++i) {
                slabs[i].buf.release();
            }
            IODeleteData(slabs, Slab, kClientPtMaxSlabs);
            slabs = nullptr;
        }
        slabCount = 0;
    }
};

static const xring_mali_lpae_ops_t kMaliDynPtOps = {
    &MaliDynPtPool::allocPageCb,
    &MaliDynPtPool::paToCpuCb,
    &MaliDynPtPool::flushPageCb,
};

/* Kernel wrapper stored in xring_mali_kmd_bo_t::os_cookie */
struct MaliBoObj {
    IOMemoryDescriptor *desc = nullptr;
    uint64_t bytes = 0;
    bool isImported = false;
    bool isReadOnly = false;
    bool prepared = false;
    MaliBoObj *scanoutNext = nullptr;
    task_t scanoutTask = TASK_NULL;
    uint64_t scanoutAlias = 0;
    uint64_t scanoutPage = 0;
    uint64_t scanoutSequence = 0;
    bool scanoutFailed = false;
    bool isRealDisplayScanout = false;
    bool seedSynced = false;
    bool importCleaned = false;
    bool hasMappedVma = false;
    bool hasWritableVma = false;
    bool cpuDirtied = false;
    bool isBackboarddOwner = false;
    ViolinMaliPhysRun *physRuns = nullptr;
    uint32_t physRunCount = 0u;
};

static inline void freeMaliBoPhysRuns(MaliBoObj *obj)
{
    if (obj && obj->physRuns && obj->physRunCount > 0u) {
        IODeleteData(obj->physRuns, ViolinMaliPhysRun, obj->physRunCount);
        obj->physRuns = nullptr;
        obj->physRunCount = 0u;
    }
}

struct MaliScanoutWrite {
    MaliScanoutWrite *next;
    const void *client;
    uint64_t command;
    uint64_t sequence;
    uint64_t *pages;
    uint32_t count;
};

static IOLock *gMaliScanoutLock;
static MaliBoObj *gMaliScanoutImports;
static MaliScanoutWrite *gMaliScanoutWrites;
static uint64_t gMaliScanoutSequence;
static uint64_t gMaliScanoutReader;
static bool gMaliScanoutReading;

extern "C" int xring_mali_seed_sync_selftest(uint32_t *passed_out)
{
    return p6_mali_seed_sync_run_selftest(passed_out);
}

static void trackScanoutImport(MaliBoObj *bo, task_t task, uint64_t alias)
{
    if (!p6_mali_should_track_import(gMaliScanoutLock != nullptr)) return;
    IOByteCount segmentLength = 0;
    bo->scanoutPage = bo->desc->getPhysicalSegment(0, &segmentLength, kIOMemoryMapperNone);
    bo->scanoutAlias = alias;
    bo->scanoutTask = task;
    IOLockLock(gMaliScanoutLock);
    bo->scanoutNext = gMaliScanoutImports;
    gMaliScanoutImports = bo;
    IOLockUnlock(gMaliScanoutLock);
}

static void untrackScanoutImport(MaliBoObj *bo)
{
    if (!bo->scanoutTask) return;
    IOLockLock(gMaliScanoutLock);
    auto **slot = &gMaliScanoutImports;
    while (*slot && *slot != bo) slot = &(*slot)->scanoutNext;
    if (*slot == bo) *slot = bo->scanoutNext;
    bo->scanoutNext = nullptr;
    bo->scanoutTask = TASK_NULL;
    IOLockUnlock(gMaliScanoutLock);
}

static bool writesScanoutPage(const MaliScanoutWrite *write, uint64_t page)
{
    for (uint32_t i = 0; i < write->count; ++i)
        if (write->pages[i] == page) return true;
    return false;
}

static bool pendingScanoutWrite(uint64_t page)
{
    for (auto *write = gMaliScanoutWrites; write; write = write->next)
        if (writesScanoutPage(write, page)) return true;
    return false;
}

static volatile uint64_t gMaliWrittenAliasSyncCalls = 0ULL;
static volatile uint64_t gMaliWrittenAliasSyncBos = 0ULL;
static volatile uint64_t gMaliDirtySyncCalls = 0ULL;
static volatile uint64_t gMaliDirtySyncBos = 0ULL;
static volatile uint64_t gMaliDirtySyncKb = 0ULL;
static volatile uint64_t gMaliDirtySyncUs = 0ULL;
static IOReturn syncDirtyAliases(task_t task, const uint64_t *aliases, uint32_t count)
{
    if (!gMaliScanoutLock || !aliases || count == 0u) return kIOReturnSuccess;
    if (count > 64u) count = 64u;
    const uint64_t t0 = nowUs();
    IOMemoryDescriptor *descs[64];
    uint64_t sizes[64];
    uint32_t found = 0u;
    uint64_t totalBytes = 0ULL;
    IOLockLock(gMaliScanoutLock);
    for (uint32_t i = 0u; i < count; ++i) {
        const uint64_t alias = aliases[i];
        if (!alias) continue;
        bool cleanedAlias = false;
        for (auto *bo = gMaliScanoutImports; bo; bo = bo->scanoutNext) {
            if (bo->scanoutTask == task && bo->scanoutAlias == alias) {
                bo->seedSynced = true;
                if (p6_mali_should_queue_dirty_clean(
                        bo->isRealDisplayScanout, bo->desc != nullptr, bo->bytes,
                        cleanedAlias, found, 64u)) {
                    bo->desc->retain();
                    descs[found] = bo->desc;
                    sizes[found] = bo->bytes;
                    totalBytes += bo->bytes;
                    ++found;
                    cleanedAlias = true;
                    bo->importCleaned = true;
                    bo->cpuDirtied = false;
                } else if (cleanedAlias) {
                    bo->importCleaned = true;
                    bo->cpuDirtied = false;
                } else if (violin_mali_should_mark_cpu_dirtied_v24(bo->isRealDisplayScanout, cleanedAlias)) {
                    bo->cpuDirtied = true;
                }
            }
        }
    }
    IOLockUnlock(gMaliScanoutLock);
    if (found > 0u) {
        __asm__ volatile("dsb ish" ::: "memory");
        (void)xring_mali_sync_batch(descs, sizes, found, totalBytes, dcacheLineSize(), true);
        __asm__ volatile("dsb sy" ::: "memory");
        for (uint32_t i = 0u; i < found; ++i) descs[i]->release();
        const uint64_t dt = nowUs() - t0;
        __atomic_add_fetch(&gMaliDirtySyncCalls, 1ULL, __ATOMIC_RELAXED);
        __atomic_add_fetch(&gMaliDirtySyncBos, found, __ATOMIC_RELAXED);
        __atomic_add_fetch(&gMaliDirtySyncKb, totalBytes >> 10, __ATOMIC_RELAXED);
        __atomic_add_fetch(&gMaliDirtySyncUs, dt, __ATOMIC_RELAXED);
    }
    return kIOReturnSuccess;
}
static IOReturn syncWrittenNonScanoutAliases(task_t task, const uint64_t *aliases, uint32_t count)
{
    if (!gMaliScanoutLock || !aliases || count == 0u) return kIOReturnSuccess;
    if (count > 32u) count = 32u;
    IOMemoryDescriptor *descs[32];
    uint64_t sizes[32];
    uint32_t found = 0u;
    uint64_t totalBytes = 0ULL;
    IOLockLock(gMaliScanoutLock);
    for (uint32_t i = 0u; i < count; ++i) {
        const uint64_t alias = aliases[i];
        if (!alias) continue;
        for (auto *bo = gMaliScanoutImports; bo; bo = bo->scanoutNext) {
            if (bo->scanoutTask == task && bo->scanoutAlias == alias &&
                p6_mali_can_participate_in_write_or_scanout(bo->isReadOnly)) {
                if (!bo->isRealDisplayScanout && bo->desc && bo->bytes > 0u && found < 32u) {
                    bo->desc->retain();
                    descs[found] = bo->desc;
                    sizes[found] = bo->bytes;
                    totalBytes += bo->bytes;
                    ++found;
                }
                break;
            }
        }
    }
    IOLockUnlock(gMaliScanoutLock);
    if (found > 0u) {
        __asm__ volatile("dsb ish" ::: "memory");
        (void)xring_mali_sync_batch(descs, sizes, found, totalBytes, dcacheLineSize(), false);
        __asm__ volatile("dsb sy" ::: "memory");
        for (uint32_t i = 0u; i < found; ++i) descs[i]->release();
        __atomic_add_fetch(&gMaliWrittenAliasSyncCalls, 1ULL, __ATOMIC_RELAXED);
        __atomic_add_fetch(&gMaliWrittenAliasSyncBos, found, __ATOMIC_RELAXED);
    }
    return kIOReturnSuccess;
}

static IOReturn beginScanoutWrite(const void *client, task_t task, uint64_t command,
                                 const uint64_t *aliases, uint32_t count, const bool &closing)
{
    auto *write = IONewData(MaliScanoutWrite, 1);
    auto *pages = IONewData(uint64_t, count);
    if (!write || !pages) {
        if (write) IODeleteData(write, MaliScanoutWrite, 1);
        if (pages) IODeleteData(pages, uint64_t, count);
        return kIOReturnNoMemory;
    }
    *write = {nullptr, client, command, 0, pages, count};
    IOReturn result = kIOReturnSuccess;
    IOLockLock(gMaliScanoutLock);
    for (uint32_t i = 0; i < count; ++i) {
        auto *bo = gMaliScanoutImports;
        for (; bo; bo = bo->scanoutNext)
            if (bo->scanoutTask == task && bo->scanoutAlias == aliases[i] &&
                p6_mali_can_participate_in_write_or_scanout(bo->isReadOnly)) break;
        if (!bo) {
            result = kIOReturnNotFound;
            break;
        }
        pages[i] = bo->scanoutPage;
    }
    if (result == kIOReturnSuccess) {
        for (auto *active = gMaliScanoutWrites; active; active = active->next)
            if (active->client == client && active->command == command)
                result = kIOReturnBusy;
    }
    if (result == kIOReturnSuccess) {
        // A pending reader can depend on the scheduled handler reaching completion.
        // Only the CPU interval after all writes retire can exclude a new writer.
        uint64_t fenceDeadline = 0ULL;
        bool fenceDeadlineSet = false;
        while (!closing) {
            if (gMaliScanoutReading && writesScanoutPage(write, gMaliScanoutReader)) {
                if (IOLockSleep(gMaliScanoutLock, &gMaliScanoutReader, THREAD_ABORTSAFE) != THREAD_AWAKENED) {
                    result = kIOReturnAborted;
                    break;
                }
                continue;
            }
            bool dpuPinned = false;
            if (gMaliDpuFenceLock != nullptr) {
                IOInterruptState fstate = IOSimpleLockLockDisableInterrupt(gMaliDpuFenceLock);
                for (uint32_t pi = 0u; pi < write->count; ++pi) {
                    if (violin_dpu_fence_v3_should_wait(&gMaliDpuFence, write->pages[pi])) {
                        dpuPinned = true;
                        break;
                    }
                }
                IOSimpleLockUnlockEnableInterrupt(gMaliDpuFenceLock, fstate);
            }
            if (!dpuPinned) {
                break;
            }
            if (!fenceDeadlineSet) {
                clock_interval_to_deadline(25u, kMillisecondScale, &fenceDeadline);
                fenceDeadlineSet = true;
                __atomic_fetch_add(&xring_mali_dpu_fence_waits, 1ULL, __ATOMIC_RELAXED);
            }
            if (mach_absolute_time() >= fenceDeadline) {
                __atomic_fetch_add(&xring_mali_dpu_fence_timeouts, 1u, __ATOMIC_RELAXED);
                break;
            }
            /* Release gMaliScanoutLock before sleeping on ISR-woken DPU fence event */
            IOLockUnlock(gMaliScanoutLock);
            uint64_t sliceDl = 0ULL;
            clock_interval_to_deadline(4u, kMillisecondScale, &sliceDl);
            if (sliceDl > fenceDeadline) sliceDl = fenceDeadline;
            (void)assert_wait_deadline(static_cast<event_t>(&gMaliDpuFenceEvent), THREAD_ABORTSAFE, sliceDl);
            bool stillPinned = false;
            if (!closing && gMaliDpuFenceLock != nullptr) {
                IOInterruptState fstate = IOSimpleLockLockDisableInterrupt(gMaliDpuFenceLock);
                for (uint32_t pi = 0u; pi < write->count; ++pi) {
                    if (violin_dpu_fence_v3_should_wait(&gMaliDpuFence, write->pages[pi])) {
                        stillPinned = true;
                        break;
                    }
                }
                IOSimpleLockUnlockEnableInterrupt(gMaliDpuFenceLock, fstate);
            }
            if (!stillPinned || closing) {
                clear_wait(current_thread(), THREAD_AWAKENED);
            } else {
                wait_result_t wr = thread_block(THREAD_CONTINUE_NULL);
                if (wr == THREAD_INTERRUPTED) {
                    IOLockLock(gMaliScanoutLock);
                    result = kIOReturnAborted;
                    break;
                }
            }
            IOLockLock(gMaliScanoutLock);
        }
    }
    if (closing) result = kIOReturnAborted;
    if (result == kIOReturnSuccess) {
        write->sequence = ++gMaliScanoutSequence;
        write->next = gMaliScanoutWrites;
        gMaliScanoutWrites = write;
    }
    IOLockUnlock(gMaliScanoutLock);
    if (result != kIOReturnSuccess) {
        IODeleteData(pages, uint64_t, count);
        IODeleteData(write, MaliScanoutWrite, 1);
    }
    return result;
}

static IOReturn endScanoutWrites(const void *client, uint64_t command, bool completed, bool &closing)
{
    bool found = false;
    IOLockLock(gMaliScanoutLock);
    bool wakeDpuFence = false;
    if (!command) {
        closing = true;
        wakeDpuFence = true;
        IOLockWakeup(gMaliScanoutLock, &gMaliScanoutReader, false);
    }
    auto **slot = &gMaliScanoutWrites;
    while (auto *write = *slot) {
        if (write->client != client || (command && command != write->command)) {
            slot = &write->next;
            continue;
        }
        found = true;
        for (auto *bo = gMaliScanoutImports; bo; bo = bo->scanoutNext) {
            if (bo->scanoutSequence < write->sequence && writesScanoutPage(write, bo->scanoutPage)) {
                const uint64_t prevSeq = bo->scanoutSequence;
                bo->scanoutSequence = write->sequence;
                bo->scanoutFailed = !completed;
                if (violin_mali_should_clear_cpu_dirtied_on_complete_v24(
                        completed, prevSeq, write->sequence, true)) {
                    bo->cpuDirtied = false;
                }
            }
        }
        *slot = write->next;
        IODeleteData(write->pages, uint64_t, write->count);
        IODeleteData(write, MaliScanoutWrite, 1);
    }
    if (found) IOLockWakeup(gMaliScanoutLock, &gMaliScanoutWrites, false);
    IOLockUnlock(gMaliScanoutLock);
    if (wakeDpuFence) {
        thread_wakeup(static_cast<event_t>(&gMaliDpuFenceEvent));
    }
    return found ? kIOReturnSuccess : kIOReturnNotFound;
}

struct MaliMmioWindow {
    IOMemoryMap *map = nullptr;
    volatile uint8_t *base = nullptr;
    size_t limit = 0;

    bool mapRange(uint64_t phys, size_t mapSize, size_t accessLimit)
    {
        release();
        IODeviceMemory *mem = IODeviceMemory::withRange(phys, mapSize);
        if (!mem) return false;
        map = mem->map(static_cast<IOOptionBits>(kIOMapAnywhere | kIOMapInhibitCache));
        mem->release();
        if (!map || !map->getVirtualAddress()) {
            release();
            return false;
        }
        base = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        limit = accessLimit;
        return true;
    }

    uint32_t rd32(uint32_t off) const
    {
        if (!base || off + 4u > limit) return 0xDEAD0800u;
        uint32_t v = *reinterpret_cast<volatile uint32_t *>(base + off);
        __asm__ volatile("dsb ld" ::: "memory");
        return v;
    }

    uint64_t rd64(uint32_t off) const
    {
        uint32_t lo = rd32(off);
        uint32_t hi = rd32(off + 4u);
        return static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
    }

    uint64_t rd64Coherent(uint32_t off) const
    {
        uint32_t hi1 = 0, lo = 0, hi2 = 0;
        for (uint32_t i = 0; i < 16u; ++i) {
            hi1 = rd32(off + 4u);
            lo  = rd32(off);
            hi2 = rd32(off + 4u);
            if (hi1 == hi2) break;
        }
        return static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi2) << 32);
    }

    void wr32(uint32_t off, uint32_t val) const
    {
        if (!base || off + 4u > limit) return;
        *reinterpret_cast<volatile uint32_t *>(base + off) = val;
        __asm__ volatile("dsb st" ::: "memory");
    }

    void wr64(uint32_t off, uint64_t val) const
    {
        wr32(off, static_cast<uint32_t>(val & 0xFFFFFFFFULL));
        wr32(off + 4u, static_cast<uint32_t>(val >> 32));
    }

    void release()
    {
        if (map) {
            map->release();
            map = nullptr;
        }
        base = nullptr;
        limit = 0;
    }
};

/* Legacy Stage-9B-2 single-queue state (kept for backward compatibility) */
struct MaliClientQueue {
    bool active = false;
    uint64_t queueId = 0;
    uint32_t csgSlot = 0;
    uint32_t csSlot = 0;
    uint32_t dbNr = 0;
    uint32_t asNr = 0;
    uint32_t ringBytes = 0;
    uint64_t ringGpuVa = 0;
    uint64_t insertOff = 0;
    uint64_t lastFence = 0;
    uint64_t completedFence = 0;
    MaliDmaBuf userIn;
    MaliDmaBuf userOut;
    MaliDmaBuf suspendBuf;
    xring_mali_csg_info_t csgInfo{};
    xring_mali_cs_info_t csInfo{};
};

/* Stage-9B-3 PanVK multi-subqueue CSG group (virtualized over HW CSG0..CSG6 via LRU) */
struct MaliSubqueueState {
    MaliDmaBuf ringBuf;       /* 64 KiB WC kernel ring buffer */
    MaliDmaBuf userIn;        /* 16 KiB WC page mapped in AS0 for CS_USER_INPUT */
    MaliDmaBuf userOut;       /* 16 KiB WC page mapped in AS0 for CS_USER_OUTPUT */
    uint64_t ringGpuVa = 0;
    uint64_t insertOff = 0;
    uint64_t lastSubmittedFence = 0;
    uint64_t lastStreamAddr = 0;
    uint32_t lastStreamSize = 0;
    IOMemoryDescriptor *lastStreamDesc = nullptr;
    uint64_t lastStreamBoOff = 0;
    xring_mali_cs_info_t csInfo{};
};

struct MaliClientGroup {
    bool active = false;
    bool resident = false;
    bool hasSuspendedState = false;
    bool isBackboardd = false;
    char procName[24]{};
    uint32_t slotIdx = 0;         /* 0..kMaxClientGroups-1 in client */
    uint64_t groupId = 0;
    uint64_t clientId = 0;
    uint32_t subqueueCount = 0;
    uint32_t priority = 0;
    uint32_t ringBytes = 0;
    uint64_t computeMask = 0;
    uint64_t fragmentMask = 0;
    uint64_t tilerMask = 0;
    uint8_t  maxCompute = 16;
    uint8_t  maxFragment = 16;
    uint8_t  maxTiler = 1;
    uint32_t hwCsgSlot = ~0u;
    uint32_t hwAsNr = 0;
    uint32_t groupState = XRING_MALI_GROUP_STATE_OK;
    uint32_t fatalQueues = 0;
    uint32_t faultLoggedMask = 0;
    uint64_t fenceGpuVa = 0;
    uint32_t fenceToken = 0;
    MaliDmaBuf fenceBuf;          /* 16 KiB WC shared fence page: 64B-strided sync64 slots per subqueue */
    MaliDmaBuf suspendBuf;        /* 64 KiB CSG suspend buffer */
    xring_mali_csg_info_t csgInfo{};
    MaliSubqueueState subq[XRING_MALI_GROUP_MAX_SUBQUEUES];

    uint64_t readCompletedFence(uint32_t q) const
    {
        if (!fenceBuf.cpu || q >= subqueueCount) return 0ULL;
        dmbOsh();
        return reinterpret_cast<volatile uint64_t *>(fenceBuf.cpu)[q * XRING_MALI_FENCE_SLOT_QWORDS];
    }

    bool isIdle() const
    {
        if (!active) return true;
        for (uint32_t q = 0; q < subqueueCount; ++q) {
            if (readCompletedFence(q) < subq[q].lastSubmittedFence) return false;
        }
        return true;
    }
};

struct MaliTilerHeap {
    bool active = false;
    uint32_t slotIdx = 0;
    uint64_t handle = 0;
    uint32_t chunkSize = 0;
    uint32_t chunkCount = 0;
    uint64_t ctxGpuVa = 0;
    uint64_t firstChunkGpuVa = 0;
    MaliDmaBuf ctxBuf;
    MaliDmaBuf chunks[MALI_TILER_HEAP_MAX_CHUNKS];
};

inline uint32_t csgSubqueueDoorbell(uint32_t csgSlot, uint32_t subqIdx)
{
    /* Mali CSF firmware (avalon_r49p1 mali_kbase_csf_scheduler.c:718,1767) requires all
     * command streams within a CSG to share one single per-CSG user doorbell (DB1..DB7). */
    (void)subqIdx;
    return 1u + csgSlot;
}

} // namespace

class XringMaliCsf;
class AGXDeviceUserClient;

class XringMaliCsf : public IOService {
    OSDeclareDefaultStructors(XringMaliCsf)

    IOLock *lock_ = nullptr;
    bool hwLive_ = false;
    bool hwReady_ = false;
    bool shuttingDown_ = false;
    bool vddOn_ = false;
    bool subsysOn_ = false;
    bool l2On_ = false;
    bool as0On_ = false;
    bool mcuOn_ = false;

    IOService *accelService_ = nullptr;

    /* Hardware MMIO windows (strictly NS-safe offsets enforced on PERI_CRG and LPCTRL_GPU) */
    MaliMmioWindow periCrg_;
    MaliMmioWindow voteMng_;
    MaliMmioWindow hwSpinlock_;
    MaliMmioWindow gpuCtrl_;
    MaliMmioWindow lpctrlGpu_;
    MaliMmioWindow maliGpu_;

    /* MCU AS0 DMA memory & firmware metadata */
    MaliDmaBuf as0Pt_;
    xring_mali_lpae_ctx_t as0Lpae_{};
    MaliDmaBuf fwSecBufs_[XRING_MALI_FW_MAX_SECTIONS];
    xring_mali_fw_info_t fwInfo_{};
    xring_mali_glb_info_t glbInfo_{};
    uint8_t *sharedCpu_ = nullptr;
    uint32_t sharedVa_ = 0;
    uint32_t sharedSize_ = 0;

    /* Hardware identity & LRU multiplexers */
    XringMaliAbiDeviceInfo devInfo_{};
    xring_mali_hw_alloc_t hwAlloc_{};
    xring_mali_lru_pool_t asLru_{};
    xring_mali_lru_pool_t csgLru_{};

    struct AsBinding {
        uint64_t clientId = 0;
        uint64_t pgdPa = 0;
    };
    struct CsgBinding {
        uint64_t groupId = 0;
        uint64_t clientId = 0;
        uint32_t asNr = 0;
        MaliClientGroup *group = nullptr;
    };
    AsBinding  asBind_[8]{};  /* indexed 1..7 */
    CsgBinding csgBind_[8]{}; /* indexed 0..6 */

    /* Counters */
    uint64_t totalSubmissions_ = 0;
    uint64_t totalCompletions_ = 0;
    uint64_t totalFaults_ = 0;
    uint64_t nextClientId_ = 1;
    uint64_t nextGroupId_ = 1;
    uint64_t nextQueueId_ = 1;

    /* Hardware control helpers (caller holds lock_) */
    int vddGpuVoteLocked(uint32_t cmd, bool sync);
    int hwlockAcquireLocked();
    void hwlockReleaseLocked();
    int gpuSubsysPowerOnLocked();
    int gpuSubsysPowerOffLocked();
    int maliWaitAsIdleLocked(uint32_t asNr, bool checkActiveInt = false);
    int maliLoadAsLocked(uint32_t asNr, uint64_t pgdPa);
    int maliFlushAsLocked(uint32_t asNr, bool flushMem);
    int maliFlushAsRangeLocked(uint32_t asNr, bool flushMem, uint64_t lockAddr);
    int maliFlushPaRangeCmdLocked(uint64_t pa, uint64_t bytes, uint32_t gpuCmd);
    int maliFlushPaRangeL2Locked(uint64_t pa, uint64_t bytes);
    int maliFlushPaRangeL2LscLocked(uint64_t pa, uint64_t bytes);
    int maliInvalidateAsRangeLocked(uint32_t asNr, uint64_t lockAddr);
    int maliDisableAsLocked(uint32_t asNr);
    int maliSoftResetLocked();
    void maliApplyHwQuirksLocked();
    void maliApplyPwrOverrideLocked(bool activeStage);
    void maliSyncTimestampOffsetLocked();
    int maliShaderMemoryRepairLocked();
    int maliL2PowerLocked(bool on, uint32_t mask);
    void ringGlbCsgDoorbellLocked(uint32_t csgSlot);
    void ringCsgCsDoorbellLocked(const xring_mali_csg_info_t &csg, uint32_t csSlot);
    bool buildAs0FirmwareLocked();
    bool runGlbInitAndPingLocked(uint64_t *pingUsOut);
    bool runHwCsgSelfTestLocked();
    bool runSwKmdSelfTestLocked();
    bool mapAs0GroupPagesLocked(uint32_t csgSlot, MaliClientGroup *grp);
    bool mapAs0SingleQueuePagesLocked(uint32_t csgSlot, MaliDmaBuf &uIn, MaliDmaBuf &uOut, MaliDmaBuf &susp);
    void unmapAs0SlotPagesLocked(uint32_t csgSlot);

    /* LRU AS & CSG virtualization helpers (caller holds lock_) */
    void recordEvictWaitUs(uint64_t waitUs);
    void waitIrqSliceUnlocked(uint64_t sliceUs);
    bool evictCsgSlotLocked(uint32_t csgSlot, bool waitDrain, bool terminateOnly = false);
    void clearAndUnmaskFaultAsLocked(uint32_t asNr);
    bool reloadAs0FirmwareImagesLocked();
    bool recoverGpuResetLocked(const char *reason);
    IOReturn ensureClientAsLocked(uint64_t clientId, uint64_t pgdPa, uint32_t *asNrOut);
    IOReturn ensureClientAsWithPinLocked(uint64_t clientId, uint64_t pgdPa, bool pinClient, uint32_t *asNrOut);
    IOReturn ensureGroupResidentLocked(uint64_t clientId, uint64_t pgdPa, MaliClientGroup *grp);
    void checkGroupFaultsLocked(MaliClientGroup *grp, bool allowEvict = true);
    void unblockAnyFaultedAsLocked();

    IOSimpleLock *irqLock_ = nullptr;
    XringMaliIrqState irqState_{};
    xring_mali_csg_info_t irqCsgInfo_[XRING_MALI_HW_CSG_COUNT]{};
    bool irqCsgValid_[XRING_MALI_HW_CSG_COUNT]{};
    uint32_t irqGroupCount_ = 0u;
    bool irqActive_ = false;
    uint32_t irqWaitEvent_ = 0u;
    volatile uint64_t irqSyncSeq_ = 0ULL;
    volatile uint32_t irqMmuFaultMask_ = 0u;
    volatile uint32_t gpuResetEpoch_ = 0u;
    ViolinMaliAsFaultSnapshot irqFaultSnap_[8]{};
    ViolinMaliResetGuard resetGuard_{};
    bool irqHandlersAttached_ = false;

    void configureGpuTpcLocked();
    void attachMaliIrqsLocked();
    void detachMaliIrqsLocked();
    void tripIrqStormLocked();
    static void maliJobIsr(void *ctx);
    static void maliMmuIsr(void *ctx);
    static void maliGpuIsr(void *ctx);
    void publishAgxAccelerator();
    static void hwBringupThread(void *arg, wait_result_t wr);

public:
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *properties, IOUserClient **handler) APPLE_KEXT_OVERRIDE;

    void launchLiveHwBringup();
    void prepareReboot();
    bool isShuttingDown() const { return shuttingDown_; }
    uint64_t allocClientId();
    uint64_t allocGroupId();

    /* Services invoked by AGXDeviceUserClient (all thread-safe via lock_) */
    IOReturn queryDeviceInfo(XringMaliAbiDeviceInfo *out);
    IOReturn getStatus(XringMaliAbiStatus *out);
    IOReturn getTimestamp(XringMaliAbiTimestampReply *out);
    void flushClientAsIfResident(uint64_t clientId, bool flushMem);
    void flushClientAsOnMapIfResident(uint64_t clientId, const ViolinMaliDirtyPtTracker *dirtyPt,
                                      uint64_t gpuVa, uint64_t size);
    void flushClientAsRangeIfResident(uint64_t clientId, bool flushMem, uint64_t gpuVa, uint64_t size);
    void flushClientAsOnUnmapIfResident(uint64_t clientId, const ViolinMaliDirtyPtTracker *dirtyPt,
                                        uint64_t gpuVa, uint64_t size,
                                        const ViolinMaliPhysRun *boRuns, uint32_t boRunCount,
                                        uint64_t boRunBytes);
    void detachClientResources(uint64_t clientId);

    /* Stage-9B-3 Multi-Subqueue Group execution & wait */
    IOReturn submitGroup(uint64_t clientId, uint64_t pgdPa, MaliClientGroup *grp,
                         const XringMaliAbiGroupSubmit *req,
                         IOMemoryDescriptor *streamDesc, uint64_t streamBoOff,
                         XringMaliAbiGroupSubmitReply *rep);
    IOReturn waitGroup(MaliClientGroup *grp, uint32_t subqIdx, uint64_t fence,
                       uint64_t timeoutNs, XringMaliAbiGroupWaitReply *rep);
    IOReturn getGroupState(MaliClientGroup *grp, XringMaliAbiGroupGetStateReply *rep);
    void detachGroup(MaliClientGroup *grp);

    /* Legacy v1 raw queue API */
    IOReturn createHwQueue(uint64_t clientId, uint64_t pgdPa, uint32_t ringBytes, uint32_t priority,
                           uint64_t ringGpuVa, MaliClientQueue *q);
    void destroyHwQueue(MaliClientQueue *q);
    IOReturn submitHwQueue(MaliClientQueue *q, const XringMaliAbiSubmitCs *req, XringMaliAbiSubmitCsReply *rep);
    IOReturn waitHwQueue(MaliClientQueue *q, uint64_t fence, uint64_t timeoutNs, uint64_t *completedOut);
};

class AGXDeviceUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AGXDeviceUserClient)

    XringMaliCsf *provider_ = nullptr;
    task_t task_ = TASK_NULL;
    IOLock *cliLock_ = nullptr;
    xring_mali_kmd_client_t *kmd_ = nullptr;
    bool handoffOnly_ = false;
    bool scanoutClosing_ = false;
    bool isBackboardd_ = false;
    uint64_t lastPreSyncUs_ = 0ULL;
    uint32_t bbSyncCount_ = 0;
    uint32_t bbSyncSkipped_ = 0;
    uint64_t bbSyncTotalUs_ = 0;
    uint64_t bbSyncMaxUs_ = 0;
    uint64_t clientId_ = 0;

    /* Per-client dynamic 48-bit LPAE address space (multiplexed onto HW AS1..AS7) */
    MaliDynPtPool ptPool_;
    xring_mali_lpae_ctx_t asLpae_{};
    bool lpaeReady_ = false;

    /* Cached view descriptors per BO token (prevents IOConnectUnmapMemory64 no-op / pmap_assert_free) */
    IOMemoryDescriptor **boViews_ = nullptr;
    uint32_t hostImportedCount_ = 0;

    MaliClientGroup *groups_ = nullptr;
    MaliTilerHeap *tilerHeaps_ = nullptr;
    uint64_t nextTilerHandle_ = 1;
    MaliClientQueue queues_[kMaxClientQueues];

    static IOReturn dispatchAction(OSObject *target, void *reference, IOExternalMethodArguments *args);

    IOReturn handleMethod(uint32_t selector, const void *inBuf, size_t inSize,
                          void *outBuf, size_t outSize);
    IOReturn doBoAlloc(const XringMaliAbiBoAlloc *req, XringMaliAbiBoAllocReply *rep);
    IOReturn doBoImport(const XringMaliAbiBoImport *req, XringMaliAbiBoAllocReply *rep);
    IOReturn doBoFree(const XringMaliAbiBoFree *req);
    IOReturn doBoCpuMap(const XringMaliAbiBoCpuMap *req, XringMaliAbiBoCpuMapReply *rep);
    IOReturn doBoCpuUnmap(const XringMaliAbiBoCpuUnmap *req);
    IOReturn doBoCpuSync(const XringMaliAbiBoCpuSync *req);
    IOReturn doVmMap(const XringMaliAbiVmMap *req, XringMaliAbiVmMapReply *rep);
    IOReturn doVmUnmap(const XringMaliAbiVmUnmap *req);
    IOReturn doQueueCreate(const XringMaliAbiQueueCreate *req, XringMaliAbiQueueCreateReply *rep);
    IOReturn doQueueDestroy(const XringMaliAbiQueueDestroy *req);
    IOReturn doSubmitCs(const XringMaliAbiSubmitCs *req, XringMaliAbiSubmitCsReply *rep);
    IOReturn doWaitSync(const XringMaliAbiWaitSync *req, XringMaliAbiWaitSyncReply *rep);
    IOReturn doGroupCreate(const XringMaliAbiGroupCreate *req, XringMaliAbiGroupCreateReply *rep);
    IOReturn doGroupDestroy(const XringMaliAbiGroupDestroy *req);
    IOReturn doGroupSubmit(const XringMaliAbiGroupSubmit *req, XringMaliAbiGroupSubmitReply *rep);
    IOReturn doGroupWait(const XringMaliAbiGroupWait *req, XringMaliAbiGroupWaitReply *rep);
    IOReturn doGroupGetState(const XringMaliAbiGroupGetState *req, XringMaliAbiGroupGetStateReply *rep);
    IOReturn doTilerHeapCreate(const XringMaliAbiTilerHeapCreate *req, XringMaliAbiTilerHeapCreateReply *rep);
    IOReturn doTilerHeapDestroy(const XringMaliAbiTilerHeapDestroy *req);

    bool mapPagesIntoClientLpae(uint64_t gpuVa, IOMemoryDescriptor *desc, uint64_t boOffset,
                                uint64_t size, xring_mali_map_attr_t attr);
    bool mapPagesIntoClientLpaeRuns(uint64_t gpuVa, IOMemoryDescriptor *desc, uint64_t boOffset,
                                    uint64_t size, xring_mali_map_attr_t attr,
                                    const ViolinMaliPhysRun *physRuns, uint32_t physRunCount);
    void unmapPagesFromClientLpae(uint64_t gpuVa, uint64_t size);
    void syncAllHostImportedBos(bool cleanOnly);
    void destroyGroupLocked(MaliClientGroup &grp);
    void destroyTilerHeapLocked(MaliTilerHeap &heap);
    void dropBoViewLocked(uint32_t token);
    void cleanupAllResources();

public:
    void setMaliProvider(XringMaliCsf *svc) { provider_ = svc; }
    void setHandoffOnly() { handoffOnly_ = true; }
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type,
                      OSDictionary *properties) APPLE_KEXT_OVERRIDE;
    IOReturn clientClose() APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
                                 IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
                            IOExternalMethodDispatch *dispatch, OSObject *target,
                            void *reference) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(XringMaliCsf, IOService)
OSDefineMetaClassAndStructors(AGXDeviceUserClient, IOUserClient)

static XringMaliCsf *gMaliService = nullptr;

/* =========================================================================
 * XringMaliCsf Hardware Power, Reset, MMU & MCU Methods
 * ========================================================================= */

int XringMaliCsf::vddGpuVoteLocked(uint32_t cmd, bool sync)
{
    bool ok = false;
    for (uint32_t i = 0; i < 2000u; ++i) {
        if (voteMng_.rd32(0x004u) & XRING_VM_M1_CH2_BIT) { ok = true; break; }
        IODelay(100u);
    }
    if (!ok) return -2;
    voteMng_.wr32(0x038u, XRING_VDD_GPU_ID);
    voteMng_.wr32(0x03Cu, cmd);
    voteMng_.wr32(0x040u, 0xFFu);
    voteMng_.wr32(0x044u, 0xFFu);
    voteMng_.wr32(0x000u, XRING_VM_M1_CH2_BIT);
    if (!sync) return 0;
    ok = false;
    for (uint32_t i = 0; i < 2000u; ++i) {
        if (voteMng_.rd32(0x004u) & XRING_VM_M1_CH2_BIT) { ok = true; break; }
        IODelay(100u);
    }
    if (!ok) return -5;
    return (voteMng_.rd32(0x040u) == 0u) ? 0 : -6;
}

int XringMaliCsf::hwlockAcquireLocked()
{
    for (uint32_t i = 0; i < 5000u; ++i) {
        hwSpinlock_.wr32(0x00Cu, XRING_HWLOCK_GPU_REQ_VAL);
        (void)hwSpinlock_.rd32(0x010u);
        uint32_t midl = hwSpinlock_.rd32(0x014u);
        if (((midl >> XRING_HWLOCK_GPU_MIDL_SHIFT) & 0xFFu) == XRING_HWLOCK_XR_MID) return 0;
        IODelay(1u);
    }
    return -3;
}

void XringMaliCsf::hwlockReleaseLocked()
{
    hwSpinlock_.wr32(0x00Cu, XRING_HWLOCK_GPU_CLR_VAL);
}

int XringMaliCsf::gpuSubsysPowerOnLocked()
{
    if (hwlockAcquireLocked() != 0) return -1;
    int rc = 0;
    uint32_t intr = lpctrlGpu_.rd32(0x00Cu);
    if (intr & XRING_GPC_POWER_ON_DONE) { goto unlock; }

    periCrg_.wr32(0x614u, XRING_AUTOFS_ON);
    lpctrlGpu_.wr32(0x000u, XRING_GPC_ENABLE);
    {
        bool ok = false;
        for (uint32_t i = 0; i < 5000u; ++i) {
            if ((lpctrlGpu_.rd32(0x00Cu) & XRING_GPC_POWER_ON_DONE) == XRING_GPC_POWER_ON_DONE) {
                ok = true;
                break;
            }
            IODelay(1u);
        }
        if (!ok) { rc = -6; goto autofs; }
    }
    {
        uint32_t adb = gpuCtrl_.rd32(0x040u);
        gpuCtrl_.wr32(0x040u, adb | XRING_GPU_ADB_SLV_ALL_BITS);
        bool ok = false;
        for (uint32_t i = 0; i < 5000u; ++i) {
            if ((gpuCtrl_.rd32(0x048u) & XRING_GPU_ADB_STATE_ON) == XRING_GPU_ADB_STATE_ON) {
                ok = true;
                break;
            }
            IODelay(1u);
        }
        if (!ok) { rc = -9; goto autofs; }
    }
    periCrg_.wr32(0x614u, XRING_AUTOFS_OFF);
    {
        uint32_t snd = gpuCtrl_.rd32(0x08Cu);
        gpuCtrl_.wr32(0x08Cu, snd | XRING_GPU_SND_SYS_BIT16);
    }
    goto unlock;
autofs:
    periCrg_.wr32(0x614u, XRING_AUTOFS_OFF);
unlock:
    hwlockReleaseLocked();
    return rc;
}

int XringMaliCsf::gpuSubsysPowerOffLocked()
{
    if (hwlockAcquireLocked() != 0) return -1;
    int rc = 0;
    uint32_t intr = lpctrlGpu_.rd32(0x00Cu);
    if (intr & XRING_GPC_POWER_OFF_DONE) { goto unlock; }

    periCrg_.wr32(0x614u, XRING_AUTOFS_ON);
    {
        uint32_t adb = gpuCtrl_.rd32(0x040u);
        gpuCtrl_.wr32(0x040u, adb & ~XRING_GPU_ADB_SLV_ALL_BITS);
        bool ok = false;
        for (uint32_t i = 0; i < 5000u; ++i) {
            if ((gpuCtrl_.rd32(0x048u) & XRING_GPU_ADB_STATE_OFF_MASK) == 0u) {
                ok = true;
                break;
            }
            IODelay(1u);
        }
        if (!ok) { rc = -6; goto autofs; }
    }
    lpctrlGpu_.wr32(0x000u, XRING_GPC_DISABLE);
    {
        bool ok = false;
        for (uint32_t i = 0; i < 5000u; ++i) {
            if ((lpctrlGpu_.rd32(0x00Cu) & XRING_GPC_POWER_OFF_DONE) == XRING_GPC_POWER_OFF_DONE) {
                ok = true;
                break;
            }
            IODelay(1u);
        }
        if (!ok) { rc = -9; goto autofs; }
    }
autofs:
    periCrg_.wr32(0x614u, XRING_AUTOFS_OFF);
unlock:
    hwlockReleaseLocked();
    return rc;
}

int XringMaliCsf::maliWaitAsIdleLocked(uint32_t asNr, bool checkActiveInt)
{
    uint32_t mask = MALI_AS_STATUS_ACTIVE | (checkActiveInt ? MALI_AS_STATUS_ACTIVE_INT : 0u);
    for (uint32_t i = 0; i < 200u; ++i) {
        if ((maliGpu_.rd32(MALI_AS_STATUS(asNr)) & mask) == 0u) return 0;
    }
    for (uint32_t i = 0; i < 50000u; ++i) {
        if ((maliGpu_.rd32(MALI_AS_STATUS(asNr)) & mask) == 0u) return 0;
        IODelay(1u);
    }
    return -2;
}

int XringMaliCsf::maliLoadAsLocked(uint32_t asNr, uint64_t pgdPa)
{
    maliGpu_.wr64(MALI_AS_TRANSCFG_LO(asNr), MALI_AS_TRANSCFG_AARCH64_4K_NC_SYS);
    maliGpu_.wr64(MALI_AS_TRANSTAB_LO(asNr), pgdPa);
    maliGpu_.wr64(MALI_AS_MEMATTR_LO(asNr), MALI_AS_MEMATTR_AARCH64_DEFAULT);
    maliGpu_.wr32(MALI_AS_COMMAND(asNr), MALI_AS_CMD_UPDATE);
    return maliWaitAsIdleLocked(asNr, false);
}

int XringMaliCsf::maliFlushAsLocked(uint32_t asNr, bool flushMem)
{
    return maliFlushAsRangeLocked(asNr, flushMem, VIOLIN_MALI_LOCKADDR_FULL_AS);
}

int XringMaliCsf::maliFlushAsRangeLocked(uint32_t asNr, bool flushMem, uint64_t lockAddr)
{
    maliGpu_.wr64(MALI_AS_LOCKADDR_LO(asNr), lockAddr);
    maliGpu_.wr32(MALI_AS_COMMAND(asNr), MALI_AS_CMD_LOCK);
    int rcLock = maliWaitAsIdleLocked(asNr, false);
    if (rcLock != 0) return rcLock;

    maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED);
    uint32_t gpuCmd = flushMem ? MALI_GPU_CMD_CACHE_CLN_INV_L2_LSC : MALI_GPU_CMD_CACHE_CLN_INV_L2;
    maliGpu_.wr32(MALI_REG_GPU_COMMAND, gpuCmd);

    int rcFlush = -3;
    for (uint32_t i = 0; i < 1000u; ++i) {
        if (maliGpu_.rd32(MALI_REG_GPU_IRQ_RAWSTAT) & MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED) {
            maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED);
            rcFlush = 0;
            break;
        }
    }
    if (rcFlush != 0) {
        for (uint32_t i = 0; i < 50000u; ++i) {
            if (maliGpu_.rd32(MALI_REG_GPU_IRQ_RAWSTAT) & MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED) {
                maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED);
                rcFlush = 0;
                break;
            }
            IODelay(1u);
        }
    }

    maliGpu_.wr32(MALI_AS_COMMAND(asNr), MALI_AS_CMD_UNLOCK);
    int rcUnlock = maliWaitAsIdleLocked(asNr, false);
    return (rcFlush != 0) ? rcFlush : rcUnlock;
}

int XringMaliCsf::maliFlushPaRangeCmdLocked(uint64_t pa, uint64_t bytes, uint32_t gpuCmd)
{
    if (bytes == 0ULL) return -1;
    maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_FLUSH_PA_RANGE_COMPLETED);
    maliGpu_.wr64(MALI_REG_GPU_COMMAND_ARG0_LO, pa);
    maliGpu_.wr64(MALI_REG_GPU_COMMAND_ARG1_LO, pa + bytes - 1ULL);
    maliGpu_.wr32(MALI_REG_GPU_COMMAND, gpuCmd);
    const uint32_t waitMask = MALI_GPU_IRQ_FLUSH_PA_RANGE_COMPLETED | MALI_GPU_IRQ_RESET_COMPLETED;
    for (uint32_t i = 0; i < 1000u; ++i) {
        if (maliGpu_.rd32(MALI_REG_GPU_IRQ_RAWSTAT) & waitMask) {
            maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_FLUSH_PA_RANGE_COMPLETED);
            return 0;
        }
    }
    for (uint32_t i = 0; i < 50000u; ++i) {
        if (maliGpu_.rd32(MALI_REG_GPU_IRQ_RAWSTAT) & waitMask) {
            maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_FLUSH_PA_RANGE_COMPLETED);
            return 0;
        }
        IODelay(1u);
    }
    return -3;
}

int XringMaliCsf::maliFlushPaRangeL2Locked(uint64_t pa, uint64_t bytes)
{
    return maliFlushPaRangeCmdLocked(pa, bytes, VIOLIN_MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2);
}

int XringMaliCsf::maliFlushPaRangeL2LscLocked(uint64_t pa, uint64_t bytes)
{
    return maliFlushPaRangeCmdLocked(pa, bytes, VIOLIN_MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2_LSC);
}

int XringMaliCsf::maliInvalidateAsRangeLocked(uint32_t asNr, uint64_t lockAddr)
{
    maliGpu_.wr64(MALI_AS_LOCKADDR_LO(asNr), lockAddr);
    maliGpu_.wr32(MALI_AS_COMMAND(asNr), MALI_AS_CMD_UNLOCK);
    return maliWaitAsIdleLocked(asNr, false);
}

int XringMaliCsf::maliDisableAsLocked(uint32_t asNr)
{
    /* Wave 3.0e P5 (Defect A1): match avalon_r49p1/mmu/mali_kbase_mmu.c:3145-3179
     * kbase_mmu_disable(): LOCK(FULL_AS) -> CACHE_CLN_INV_L2_LSC -> UNMAPPED/UPDATE -> UNLOCK.
     * Prevents stale L2 page-table / BO cachelines of a dead, evicted, or faulted AS from
     * poisoning recycled XNU physical pages, and releases stalled faulted transactions cleanly. */
    maliGpu_.wr64(MALI_AS_LOCKADDR_LO(asNr), VIOLIN_MALI_LOCKADDR_FULL_AS);
    maliGpu_.wr32(MALI_AS_COMMAND(asNr), MALI_AS_CMD_LOCK);
    int rcLock = maliWaitAsIdleLocked(asNr, false);

    int rcFlush = 0;
    if (l2On_) {
        maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED);
        maliGpu_.wr32(MALI_REG_GPU_COMMAND, MALI_GPU_CMD_CACHE_CLN_INV_L2_LSC);
        rcFlush = -3;
        for (uint32_t i = 0; i < 1000u; ++i) {
            if (maliGpu_.rd32(MALI_REG_GPU_IRQ_RAWSTAT) & MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED) {
                maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED);
                rcFlush = 0;
                break;
            }
        }
        if (rcFlush != 0) {
            for (uint32_t i = 0; i < 50000u; ++i) {
                if (maliGpu_.rd32(MALI_REG_GPU_IRQ_RAWSTAT) & MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED) {
                    maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED);
                    rcFlush = 0;
                    break;
                }
                IODelay(1u);
            }
        }
    }

    maliGpu_.wr64(MALI_AS_TRANSTAB_LO(asNr), 0ULL);
    maliGpu_.wr64(MALI_AS_TRANSCFG_LO(asNr), MALI_AS_TRANSCFG_UNMAPPED);
    maliGpu_.wr32(MALI_AS_COMMAND(asNr), MALI_AS_CMD_UPDATE);
    int rcUpd = maliWaitAsIdleLocked(asNr, false);

    /* Always UNLOCK so a stalled MMU fault transaction is aborted & released cleanly. */
    maliGpu_.wr32(MALI_AS_COMMAND(asNr), MALI_AS_CMD_UNLOCK);
    int rcUnl = maliWaitAsIdleLocked(asNr, false);
    return (rcLock != 0) ? rcLock : ((rcFlush != 0) ? rcFlush : ((rcUpd != 0) ? rcUpd : rcUnl));
}

int XringMaliCsf::maliSoftResetLocked()
{
    const uint32_t clearMask = MALI_GPU_IRQ_REG_COMMON |
                               MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED |
                               MALI_GPU_IRQ_FLUSH_PA_RANGE_COMPLETED;
    maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, clearMask);
    maliGpu_.wr32(MALI_REG_GPU_COMMAND, MALI_GPU_CMD_SOFT_RESET);
    for (uint32_t i = 0; i < 50000u; ++i) {
        if (maliGpu_.rd32(MALI_REG_GPU_IRQ_RAWSTAT) & MALI_GPU_IRQ_RESET_COMPLETED) {
            maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, clearMask);
            return 0;
        }
        IODelay(1u);
    }
    return -3;
}

void XringMaliCsf::maliApplyHwQuirksLocked()
{
    uint32_t sc = maliGpu_.rd32(MALI_REG_SHADER_CONFIG);
    maliGpu_.wr32(MALI_REG_SHADER_CONFIG, sc | MALI_SC_DISABLE_CRC_AFBC_COMPRESSED);
}

void XringMaliCsf::maliApplyPwrOverrideLocked(bool activeStage)
{
    if (!activeStage) {
        maliGpu_.wr32(MALI_REG_PWR_KEY, MALI_PWR_KEY_UNLOCK);
        maliGpu_.wr32(MALI_REG_PWR_OVERRIDE0, MALI_PWR_OVERRIDE0_INIT);
        return;
    }
    if (maliGpu_.rd64(MALI_REG_SHADER_READY_LO) != 0ULL) {
        maliGpu_.wr32(MALI_REG_PWR_KEY, MALI_PWR_KEY_UNLOCK);
        maliGpu_.wr32(MALI_REG_PWR_OVERRIDE0, MALI_PWR_OVERRIDE0_ACTIVE);
    }
}

void XringMaliCsf::maliSyncTimestampOffsetLocked()
{
    maliGpu_.wr64(MALI_REG_TIMESTAMP_OFFSET_LO, 0ULL);
    uint64_t gpuTs = maliGpu_.rd64Coherent(MALI_REG_TIMESTAMP_LO);
    uint64_t cpuTs = mach_absolute_time();
    maliGpu_.wr64(MALI_REG_TIMESTAMP_OFFSET_LO, cpuTs - gpuTs);
}

int XringMaliCsf::maliShaderMemoryRepairLocked()
{
    uint64_t mask = devInfo_.shader_present;
    if (mask == 0ULL) return -1;

    uint64_t t0 = nowUs();
    maliGpu_.wr64(MALI_REG_SHADER_PWRON_LO, mask);
    uint64_t rdy = 0ULL;
    bool onOk = false;
    for (uint32_t i = 0; i < 200000u; ++i) {
        rdy = maliGpu_.rd64(MALI_REG_SHADER_READY_LO);
        if ((rdy & mask) == mask) { onOk = true; break; }
        IODelay(1u);
    }
    if (!onOk) {
        kprintf("[XRING_MALI] FAIL: MEMREPAIR shader power-on timeout rdy=0x%llx mask=0x%llx\n",
                static_cast<unsigned long long>(rdy), static_cast<unsigned long long>(mask));
        return -2;
    }

    maliApplyPwrOverrideLocked(true);

    uint32_t repairMask = xring_mali_calc_memrepair_mask(rdy);
    uint32_t ctrlVal = gpuCtrl_.rd32(XRING_GPU_CTRL_MEMREPAIR_OFFSET);
    gpuCtrl_.wr32(XRING_GPU_CTRL_MEMREPAIR_OFFSET, ctrlVal | repairMask);

    maliGpu_.wr64(MALI_REG_SHADER_PWROFF_LO, mask);
    bool offOk = false;
    for (uint32_t i = 0; i < 200000u; ++i) {
        if ((maliGpu_.rd64(MALI_REG_SHADER_READY_LO) & mask) == 0ULL) { offOk = true; break; }
        IODelay(1u);
    }
    if (!offOk) {
        kprintf("[XRING_MALI] FAIL: MEMREPAIR shader ready power-off timeout\n");
        return -3;
    }

    bool transOk = false;
    for (uint32_t i = 0; i < 200000u; ++i) {
        if ((maliGpu_.rd64(MALI_REG_SHADER_PWRTRANS_LO) & mask) == 0ULL) { transOk = true; break; }
        IODelay(1u);
    }
    if (!transOk) {
        kprintf("[XRING_MALI] FAIL: MEMREPAIR shader pwrtrans timeout\n");
        return -4;
    }

    uint32_t ctrlAfter = gpuCtrl_.rd32(XRING_GPU_CTRL_MEMREPAIR_OFFSET);
    uint64_t dt = nowUs() - t0;
    xring_mali_memrepair_ok = 1u;
    kprintf("[XRING_MALI] MEMREPAIR PASS: mask=0x%x ctrl8c=0x%x us=%llu\n",
            repairMask, ctrlAfter, static_cast<unsigned long long>(dt));
    return 0;
}

int XringMaliCsf::maliL2PowerLocked(bool on, uint32_t mask)
{
    if (on) {
        maliGpu_.wr32(MALI_REG_L2_PWRON_LO, mask);
        for (uint32_t i = 0; i < 50000u; ++i) {
            if ((maliGpu_.rd32(MALI_REG_L2_READY_LO) & mask) == mask) return 0;
            IODelay(1u);
        }
    } else {
        maliGpu_.wr32(MALI_REG_L2_PWROFF_LO, mask);
        for (uint32_t i = 0; i < 50000u; ++i) {
            uint32_t rdy = maliGpu_.rd32(MALI_REG_L2_READY_LO);
            uint32_t trn = maliGpu_.rd32(MALI_REG_L2_PWRTRANS_LO);
            if ((rdy & mask) == 0u && (trn & mask) == 0u) return 0;
            IODelay(1u);
        }
    }
    return -3;
}

void XringMaliCsf::ringGlbCsgDoorbellLocked(uint32_t csgSlot)
{
    volatile uint32_t *glbIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + glbInfo_.input_offset);
    volatile uint32_t *glbOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + glbInfo_.output_offset);
    uint32_t bit = 1u << csgSlot;
    dmbOsh();
    uint32_t dbAck = glbOut[MALI_GLB_OUT_DB_ACK / 4u];
    uint32_t dbReq = glbIn[MALI_GLB_IN_DB_REQ / 4u];
    glbIn[MALI_GLB_IN_DB_REQ / 4u] = (dbReq & ~bit) | ((~dbAck) & bit);
    dmbOsh();
    maliGpu_.wr32(MALI_REG_DOORBELL(0), 1u);
}

void XringMaliCsf::ringCsgCsDoorbellLocked(const xring_mali_csg_info_t &csg, uint32_t csSlot)
{
    volatile uint32_t *csgIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + csg.input_offset);
    volatile uint32_t *csgOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + csg.output_offset);
    uint32_t bit = 1u << csSlot;
    dmbOsh();
    uint32_t dbAck = csgOut[MALI_CSG_OUT_DB_ACK / 4u];
    uint32_t dbReq = csgIn[MALI_CSG_IN_DB_REQ / 4u];
    csgIn[MALI_CSG_IN_DB_REQ / 4u] = (dbReq & ~bit) | ((~dbAck) & bit);
    dmbOsh();
}

bool XringMaliCsf::buildAs0FirmwareLocked()
{
    if (xring_mali_fw_size < MALI_CSF_FW_HDR_MIN_SIZE) {
        kprintf("[XRING_MALI] FAIL: no embedded mali_csffw.bin (size=%u)\n", xring_mali_fw_size);
        return false;
    }
    xring_mali_err_t err = xring_mali_fw_parse(xring_mali_fw_blob, xring_mali_fw_size, 1, &fwInfo_);
    if (err != XRING_MALI_OK) {
        kprintf("[XRING_MALI] FAIL: fw_parse err=%d size=%u\n", static_cast<int>(err), xring_mali_fw_size);
        return false;
    }
    if (!as0Pt_.allocContig(kAs0PtTables * XRING_MALI_PAGE_SIZE)) {
        kprintf("[XRING_MALI] FAIL: AS0 PT pool alloc failed\n");
        return false;
    }
    if (xring_mali_lpae_init(&as0Lpae_, as0Pt_.cpu, as0Pt_.pa, kAs0PtTables) != XRING_MALI_OK) {
        return false;
    }

    for (uint32_t i = 0; i < fwInfo_.section_count; ++i) {
        const xring_mali_fw_section_t &s = fwInfo_.sections[i];
        if (s.is_protected) continue;
        size_t secBytes = static_cast<size_t>(s.num_pages) * XRING_MALI_PAGE_SIZE;
        bool ok = s.is_shared ? fwSecBufs_[i].allocContigWc(secBytes)
                              : fwSecBufs_[i].allocScatter(secBytes);
        if (!ok) {
            kprintf("[XRING_MALI] FAIL: FW section %u alloc failed (%zu B)\n", i, secBytes);
            return false;
        }
        uint32_t dlen = s.data_end - s.data_start;
        if (dlen > 0u) {
            memcpy(fwSecBufs_[i].cpu, xring_mali_fw_blob + s.data_start, dlen);
        }
        if (s.is_shared) {
            dsbOshSt();
        } else {
            dcacheCivacRange(fwSecBufs_[i].cpu, secBytes);
        }

        if (static_cast<int32_t>(i) == fwInfo_.shared_section_idx) {
            sharedCpu_ = fwSecBufs_[i].cpu;
            sharedVa_ = s.va_start;
            sharedSize_ = static_cast<uint32_t>(secBytes);
        }
        xring_mali_map_attr_t attr = { s.is_read, s.is_write, s.is_exec, s.memattr_idx, 0 };
        for (uint32_t p = 0; p < s.num_pages; ++p) {
            uint64_t va = static_cast<uint64_t>(s.va_start) + static_cast<uint64_t>(p) * XRING_MALI_PAGE_SIZE;
            uint64_t pa = fwSecBufs_[i].pagePa(p);
            if (xring_mali_lpae_map_page(&as0Lpae_, va, pa, attr) != XRING_MALI_OK) {
                kprintf("[XRING_MALI] FAIL: AS0 map sec=%u page=%u\n", i, p);
                return false;
            }
        }
    }
    dcacheCivacRange(as0Pt_.cpu, static_cast<size_t>(as0Lpae_.used_tables) * XRING_MALI_PAGE_SIZE);
    return sharedCpu_ != nullptr;
}

bool XringMaliCsf::mapAs0GroupPagesLocked(uint32_t csgSlot, MaliClientGroup *grp)
{
    uint64_t baseVa = kAs0SlotBaseVa + static_cast<uint64_t>(csgSlot) * kAs0SlotStrideVa;
    xring_mali_map_attr_t ncRw = { 1, 1, 0, MALI_MEMATTR_IDX_NON_CACHEABLE, 0 };
    xring_mali_map_attr_t wbRw = { 1, 1, 0, MALI_MEMATTR_IDX_IMPL_DEF, 1 };
    for (uint32_t q = 0; q < grp->subqueueCount; ++q) {
        uint64_t qVa = baseVa + static_cast<uint64_t>(q) * 0x2000ULL;
        if (xring_mali_lpae_map_page(&as0Lpae_, qVa + 0x0000ULL, grp->subq[q].userIn.pagePa(0), ncRw) != XRING_MALI_OK)
            return false;
        if (xring_mali_lpae_map_page(&as0Lpae_, qVa + 0x1000ULL, grp->subq[q].userOut.pagePa(0), ncRw) != XRING_MALI_OK)
            return false;
    }
    for (uint32_t p = 0; p < kAs0SuspendPages; ++p) {
        if (xring_mali_lpae_map_page(&as0Lpae_, baseVa + kAs0SuspendOffsetVa + static_cast<uint64_t>(p) * 4096ULL,
                                     grp->suspendBuf.pagePa(p), wbRw) != XRING_MALI_OK)
            return false;
    }
    dcacheCivacRange(as0Pt_.cpu, static_cast<size_t>(as0Lpae_.used_tables) * XRING_MALI_PAGE_SIZE);
    if (as0On_) (void)maliFlushAsLocked(0u, true);
    return true;
}

bool XringMaliCsf::mapAs0SingleQueuePagesLocked(uint32_t csgSlot, MaliDmaBuf &uIn, MaliDmaBuf &uOut, MaliDmaBuf &susp)
{
    uint64_t baseVa = kAs0SlotBaseVa + static_cast<uint64_t>(csgSlot) * kAs0SlotStrideVa;
    xring_mali_map_attr_t ncRw = { 1, 1, 0, MALI_MEMATTR_IDX_NON_CACHEABLE, 0 };
    xring_mali_map_attr_t wbRw = { 1, 1, 0, MALI_MEMATTR_IDX_IMPL_DEF, 1 };
    if (xring_mali_lpae_map_page(&as0Lpae_, baseVa + 0x0000ULL, uIn.pagePa(0), ncRw) != XRING_MALI_OK) return false;
    if (xring_mali_lpae_map_page(&as0Lpae_, baseVa + 0x1000ULL, uOut.pagePa(0), ncRw) != XRING_MALI_OK) return false;
    for (uint32_t p = 0; p < kAs0SuspendPages; ++p) {
        if (xring_mali_lpae_map_page(&as0Lpae_, baseVa + kAs0SuspendOffsetVa + static_cast<uint64_t>(p) * 4096ULL,
                                     susp.pagePa(p), wbRw) != XRING_MALI_OK) return false;
    }
    dcacheCivacRange(as0Pt_.cpu, static_cast<size_t>(as0Lpae_.used_tables) * XRING_MALI_PAGE_SIZE);
    if (as0On_) (void)maliFlushAsLocked(0u, false);
    return true;
}

void XringMaliCsf::unmapAs0SlotPagesLocked(uint32_t csgSlot)
{
    uint64_t baseVa = kAs0SlotBaseVa + static_cast<uint64_t>(csgSlot) * kAs0SlotStrideVa;
    for (uint32_t q = 0; q < XRING_MALI_GROUP_MAX_SUBQUEUES; ++q) {
        uint64_t qVa = baseVa + static_cast<uint64_t>(q) * 0x2000ULL;
        (void)xring_mali_lpae_unmap_page(&as0Lpae_, qVa + 0x0000ULL);
        (void)xring_mali_lpae_unmap_page(&as0Lpae_, qVa + 0x1000ULL);
    }
    for (uint32_t p = 0; p < kAs0SuspendPages; ++p) {
        (void)xring_mali_lpae_unmap_page(&as0Lpae_, baseVa + kAs0SuspendOffsetVa + static_cast<uint64_t>(p) * 4096ULL);
    }
    dcacheCivacRange(as0Pt_.cpu, static_cast<size_t>(as0Lpae_.used_tables) * XRING_MALI_PAGE_SIZE);
    if (as0On_) (void)maliFlushAsLocked(0u, true);
}

bool XringMaliCsf::runGlbInitAndPingLocked(uint64_t *pingUsOut)
{
    dmbOsh();
    if (xring_mali_glb_parse_header(sharedCpu_, sharedVa_, sharedSize_, &glbInfo_) != XRING_MALI_OK) {
        kprintf("[XRING_MALI] FAIL: GLB header parse failed\n");
        return false;
    }
    devInfo_.glb_version  = glbInfo_.version;
    devInfo_.group_num    = glbInfo_.group_num;
    devInfo_.group_stride = glbInfo_.group_stride;
    xring_mali_glb_ver    = glbInfo_.version;

    xring_mali_csg_info_t csg0{};
    if (xring_mali_csg_parse_info(sharedCpu_, sharedVa_, sharedSize_, &glbInfo_, 0u, &csg0) == XRING_MALI_OK) {
        devInfo_.stream_num = csg0.stream_num;
        devInfo_.max_subqueues = (csg0.stream_num < XRING_MALI_GROUP_MAX_SUBQUEUES)
                                     ? csg0.stream_num
                                     : XRING_MALI_GROUP_MAX_SUBQUEUES;
        xring_mali_cs_info_t cs0{};
        if (xring_mali_cs_parse_info(sharedCpu_, sharedVa_, sharedSize_, &csg0, 0u, &cs0) == XRING_MALI_OK) {
            uint32_t regs = MALI_STREAM_FEATURES_WORK_REGS(cs0.features);
            uint32_t sbs  = MALI_STREAM_FEATURES_SCOREBOARDS(cs0.features);
            devInfo_.cs_reg_count = (regs >= 32u && (regs & 3u) == 0u) ? regs : 128u;
            devInfo_.scoreboard_slot_count = (sbs >= 8u && sbs <= 16u) ? sbs : 16u;
            devInfo_.unpreserved_cs_reg_count = 4u;
        }
        uint32_t sf[4] = {};
        for (uint32_t s = 0; s < csg0.stream_num && s < 4u; ++s) {
            xring_mali_cs_info_t csi{};
            if (xring_mali_cs_parse_info(sharedCpu_, sharedVa_, sharedSize_, &csg0, s, &csi) == XRING_MALI_OK) {
                sf[s] = csi.features;
            }
        }
        kprintf("[XRING_MALI] CSG0_STREAMS: n=%u stride=%u susp=%u feat=(0x%x,0x%x,0x%x,0x%x)\n",
                csg0.stream_num, csg0.stream_stride, csg0.suspend_size, sf[0], sf[1], sf[2], sf[3]);
    }

    volatile uint32_t *glbIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + glbInfo_.input_offset);
    volatile uint32_t *glbOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + glbInfo_.output_offset);

    uint32_t cfgMask = MALI_GLB_REQ_CFG_ALLOC_EN | MALI_GLB_REQ_CFG_PWROFF_TIMER | MALI_GLB_REQ_CFG_PROGRESS_TIMER;
    dmbOsh();
    uint32_t gAck = glbOut[MALI_GLB_OUT_ACK / 4u];
    uint32_t gReq = glbIn[MALI_GLB_IN_REQ / 4u];
    glbIn[MALI_GLB_IN_ALLOC_EN_LO / 4u]      = static_cast<uint32_t>(devInfo_.shader_present & 0xFFFFFFFFULL);
    glbIn[MALI_GLB_IN_ALLOC_EN_HI / 4u]      = static_cast<uint32_t>(devInfo_.shader_present >> 32);
    /* Keep MCU-controlled shader core power management (GLB_PWROFF_TIMER=0 switches MCU to
     * host-controlled power mode firmware_hctl_core_pwr and causes MCU_STATUS=FATAL on draw!).
     * With default HYSTERESIS_VAL_UNIT_SHIFT=10 at 38.4MHz CNTFRQ: 0x64 * 1024 / 38.4MHz = 2.67ms.
     * DEFAULT_PROGRESS_TIMEOUT_CYCLES = 2,500,000,000 / 1024 = 0x002540BE (~5s @ 500MHz). */
    glbIn[MALI_GLB_IN_PWROFF_TIMER / 4u]     = 0x00000064u;
    glbIn[MALI_GLB_IN_PROGRESS_TIMER / 4u]   = 0x002540BEu;
    glbIn[MALI_GLB_IN_ACK_IRQ_MASK / 4u]     = 0xFFFFFFFFu;
    uint32_t gNext = xring_mali_glb_toggle_req(gReq, gAck, cfgMask);
    glbIn[MALI_GLB_IN_REQ / 4u] = gNext;
    dmbOsh();
    maliGpu_.wr32(MALI_REG_DOORBELL(0), 1u);

    bool initOk = false;
    for (uint32_t i = 0; i < 200000u; ++i) {
        dmbOsh();
        gAck = glbOut[MALI_GLB_OUT_ACK / 4u];
        if (xring_mali_glb_is_acked(gNext, gAck, cfgMask)) { initOk = true; break; }
        IODelay(1u);
    }
    if (!initOk) {
        kprintf("[XRING_MALI] FAIL: GLB_INIT timeout req=0x%x ack=0x%x\n", gNext, gAck);
        return false;
    }

    uint64_t t0 = nowUs();
    uint32_t pNext = xring_mali_glb_toggle_req(gNext, gAck, MALI_GLB_REQ_PING_MASK);
    glbIn[MALI_GLB_IN_REQ / 4u] = pNext;
    dmbOsh();
    maliGpu_.wr32(MALI_REG_DOORBELL(0), 1u);

    bool pingOk = false;
    for (uint32_t i = 0; i < 100000u; ++i) {
        dmbOsh();
        gAck = glbOut[MALI_GLB_OUT_ACK / 4u];
        if (xring_mali_glb_is_acked(pNext, gAck, MALI_GLB_REQ_PING_MASK)) { pingOk = true; break; }
        IODelay(1u);
    }
    uint64_t dt = nowUs() - t0;
    if (pingUsOut) *pingUsOut = dt;
    if (!pingOk) {
        kprintf("[XRING_MALI] FAIL: GLB_PING timeout\n");
        return false;
    }
    return true;
}

/*
 * Stage-9B-3 Enhanced Live Silicon Self-Test:
 *   Phase 1: Direct ring STORE_MULTIPLE + SYNC_SET32 + SYNC_ADD32 (Stage-9B-2 baseline)
 *   Phase 2: Exact 16-qword PanVK ring submission packet (FLUSH_CACHE2 -> CALL -> FLUSH_CACHE2 -> SYNC_SET64)
 *            proving indirect command stream CALL + 64-bit fence signaling on silicon!
 */
bool XringMaliCsf::runHwCsgSelfTestLocked()
{
    uint32_t asNr = 1u, csgSlot = 0u, dbNr = 1u;
    MaliDmaBuf asPt, ringBuf, dataBuf, subBuf, uIn, uOut, suspBuf;
    xring_mali_lpae_ctx_t asLpae{};
    xring_mali_csg_info_t csg{};
    xring_mali_cs_info_t cs{};
    bool asLoaded = false, csgStarted = false, csStarted = false, as0Mapped = false;
    bool pass = false;

    if (!asPt.allocContig(16u * XRING_MALI_PAGE_SIZE) ||
        !ringBuf.allocContigWc(XRING_MALI_PAGE_SIZE) ||
        !dataBuf.allocContigWc(XRING_MALI_PAGE_SIZE) ||
        !subBuf.allocContigWc(XRING_MALI_PAGE_SIZE) ||
        !uIn.allocContigWc(XRING_MALI_PAGE_SIZE) ||
        !uOut.allocContigWc(XRING_MALI_PAGE_SIZE) ||
        !suspBuf.allocScatter(kAs0SuspendPages * XRING_MALI_PAGE_SIZE)) {
        kprintf("[XRING_MALI] SELFTEST FAIL: DMA alloc failed\n");
        goto cleanup;
    }

    if (xring_mali_csg_parse_info(sharedCpu_, sharedVa_, sharedSize_, &glbInfo_, csgSlot, &csg) != XRING_MALI_OK ||
        xring_mali_cs_parse_info(sharedCpu_, sharedVa_, sharedSize_, &csg, 0u, &cs) != XRING_MALI_OK ||
        csg.suspend_size > kAs0SuspendPages * XRING_MALI_PAGE_SIZE) {
        kprintf("[XRING_MALI] SELFTEST FAIL: CSG/CS parse or suspend_size=%u\n", csg.suspend_size);
        goto cleanup;
    }

    if (xring_mali_lpae_init(&asLpae, asPt.cpu, asPt.pa, 16u) != XRING_MALI_OK) goto cleanup;

    {
        volatile uint32_t *ud = reinterpret_cast<volatile uint32_t *>(dataBuf.cpu);
        ud[0]  = 0x11111111u;
        ud[1]  = 0x22222222u;
        ud[2]  = 0x33333333u;
        ud[3]  = 0x44444444u;
        ud[8]  = 0x00000000u; /* Phase-2 CALL target word at +0x20 */
        ud[16] = 0x00000000u; /* Phase-1 sync32 at +0x40 */
        reinterpret_cast<volatile uint64_t *>(dataBuf.cpu)[16] = 0ULL; /* Phase-2 fence64 at +0x80 */

        /* Phase-1 direct ring program at ring[0..15] */
        uint64_t *ring = reinterpret_cast<uint64_t *>(ringBuf.cpu);
        ring[0]  = xring_mali_cs_move48(0u, kSelfTestDataVa);
        ring[1]  = xring_mali_cs_move32(2u, 0x56494F4Cu);
        ring[2]  = xring_mali_cs_move32(3u, 0x494E3942u);
        ring[3]  = xring_mali_cs_move32(4u, 0x1337C0DEu);
        ring[4]  = xring_mali_cs_move32(5u, 0xCAFEBABEu);
        ring[5]  = xring_mali_cs_store_multiple(2u, 0u, 0x0007u, 0);
        ring[6]  = xring_mali_cs_wait(0xFFFFu);
        ring[7]  = xring_mali_cs_move48(6u, kSelfTestSyncVa);
        ring[8]  = xring_mali_cs_sync_set32(5u, 6u, MALI_CS_SYNC_SCOPE_SYSTEM, 0u, 0u);
        ring[9]  = xring_mali_cs_move32(8u, 0x00000001u);
        ring[10] = xring_mali_cs_sync_add32(8u, 6u, MALI_CS_SYNC_SCOPE_SYSTEM, 0u, 0u);
        ring[11] = xring_mali_cs_wait(0xFFFFu);
        ring[12] = xring_mali_cs_nop();
        ring[13] = xring_mali_cs_nop();
        ring[14] = xring_mali_cs_nop();
        ring[15] = xring_mali_cs_nop();

        /* Phase-2 indirect sub-stream at kSelfTestSubStreamVa (32 B) + exact 16-qword CALL packet at ring[16..31] */
        uint64_t *sub = reinterpret_cast<uint64_t *>(subBuf.cpu);
        sub[0] = xring_mali_cs_move48(0u, kSelfTestDataVa + 0x20ULL);
        sub[1] = xring_mali_cs_move32(2u, 0xCA119B03u);
        sub[2] = xring_mali_cs_store_multiple(2u, 0u, 0x0001u, 0);
        sub[3] = xring_mali_cs_wait(0xFFFFu);

        uint32_t latestFlush = maliGpu_.rd32(MALI_REG_USER_LATEST_FLUSH);
        if (xring_mali_cs_encode_submit_packet(
                &ring[16], devInfo_.cs_reg_count, kSelfTestSubStreamVa, 32u,
                latestFlush, kSelfTestFence64Va, 0x0000000100000001ULL) != XRING_MALI_OK) {
            goto cleanup;
        }

        xring_mali_map_attr_t ncRo = { 1, 0, 0, MALI_MEMATTR_IDX_NON_CACHEABLE, 0 };
        xring_mali_map_attr_t ncRw = { 1, 1, 0, MALI_MEMATTR_IDX_NON_CACHEABLE, 0 };
        if (xring_mali_lpae_map_page(&asLpae, kSelfTestRingVa, ringBuf.pa, ncRo) != XRING_MALI_OK ||
            xring_mali_lpae_map_page(&asLpae, kSelfTestDataVa, dataBuf.pa, ncRw) != XRING_MALI_OK ||
            xring_mali_lpae_map_page(&asLpae, kSelfTestSubStreamVa, subBuf.pa, ncRo) != XRING_MALI_OK) {
            goto cleanup;
        }
        dcacheCivacRange(asPt.cpu, static_cast<size_t>(asLpae.used_tables) * XRING_MALI_PAGE_SIZE);
        dsbOshSt();
    }

    if (!mapAs0SingleQueuePagesLocked(csgSlot, uIn, uOut, suspBuf)) goto cleanup;
    as0Mapped = true;

    if (maliLoadAsLocked(asNr, xring_mali_lpae_pgd_pa(&asLpae)) != 0) {
        kprintf("[XRING_MALI] SELFTEST FAIL: AS%u load failed\n", asNr);
        goto cleanup;
    }
    asLoaded = true;

    {
        uint64_t slotBaseVa = kAs0SlotBaseVa + static_cast<uint64_t>(csgSlot) * kAs0SlotStrideVa;
        uint64_t uInVa  = slotBaseVa + 0x0000ULL;
        uint64_t uOutVa = slotBaseVa + 0x1000ULL;
        uint64_t suspVa = slotBaseVa + kAs0SuspendOffsetVa;

        volatile uint32_t *csIn   = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + cs.input_offset);
        volatile uint32_t *csOut  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + cs.output_offset);
        volatile uint32_t *csgIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + csg.input_offset);
        volatile uint32_t *csgOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + csg.output_offset);

        csIn[MALI_CS_IN_BASE_LO / 4u]        = static_cast<uint32_t>(kSelfTestRingVa & 0xFFFFFFFFULL);
        csIn[MALI_CS_IN_BASE_HI / 4u]        = static_cast<uint32_t>(kSelfTestRingVa >> 32);
        csIn[MALI_CS_IN_SIZE / 4u]           = 4096u;
        csIn[MALI_CS_IN_USER_INPUT_LO / 4u]  = static_cast<uint32_t>(uInVa & 0xFFFFFFFFULL);
        csIn[MALI_CS_IN_USER_INPUT_HI / 4u]  = static_cast<uint32_t>(uInVa >> 32);
        csIn[MALI_CS_IN_USER_OUTPUT_LO / 4u] = static_cast<uint32_t>(uOutVa & 0xFFFFFFFFULL);
        csIn[MALI_CS_IN_USER_OUTPUT_HI / 4u] = static_cast<uint32_t>(uOutVa >> 32);
        csIn[MALI_CS_IN_CONFIG / 4u]         = (dbNr << 8u) | 0u;
        csIn[MALI_CS_IN_ACK_IRQ_MASK / 4u]   = 0xFFFFFFFFu;
        csIn[MALI_CS_IN_REQ / 4u]            = MALI_CS_STATE_START | MALI_CS_REQ_IDLE_EMPTY_MASK;
        dmbOsh();
        ringCsgCsDoorbellLocked(csg, 0u);

        csgIn[MALI_CSG_IN_ALLOW_COMPUTE_LO / 4u]     = static_cast<uint32_t>(devInfo_.shader_present & 0xFFFFFFFFULL);
        csgIn[MALI_CSG_IN_ALLOW_COMPUTE_HI / 4u]     = static_cast<uint32_t>(devInfo_.shader_present >> 32);
        csgIn[MALI_CSG_IN_ALLOW_FRAGMENT_LO / 4u]    = static_cast<uint32_t>(devInfo_.shader_present & 0xFFFFFFFFULL);
        csgIn[MALI_CSG_IN_ALLOW_FRAGMENT_HI / 4u]    = static_cast<uint32_t>(devInfo_.shader_present >> 32);
        csgIn[MALI_CSG_IN_ALLOW_OTHER / 4u]          = static_cast<uint32_t>(devInfo_.tiler_present & 0xFFFFFFFFULL);
        csgIn[MALI_CSG_IN_EP_REQ_LO / 4u]            = xring_mali_csg_ep_req_lo(16u, 16u, 1u, 0u);
        csgIn[MALI_CSG_IN_EP_REQ_HI / 4u]            = 0u;
        csgIn[MALI_CSG_IN_CONFIG / 4u]               = asNr;
        csgIn[MALI_CSG_IN_SUSPEND_BUF_LO / 4u]       = static_cast<uint32_t>(suspVa & 0xFFFFFFFFULL);
        csgIn[MALI_CSG_IN_SUSPEND_BUF_HI / 4u]       = static_cast<uint32_t>(suspVa >> 32);
        csgIn[MALI_CSG_IN_PROTM_SUSPEND_BUF_LO / 4u] = 0u;
        csgIn[MALI_CSG_IN_PROTM_SUSPEND_BUF_HI / 4u] = 0u;
        csgIn[MALI_CSG_IN_ACK_IRQ_MASK / 4u]         = 0xFFFFFFFFu;

        dmbOsh();
        uint32_t csgAck = csgOut[MALI_CSG_OUT_ACK / 4u];
        uint32_t csgReq = ((~csgAck) & MALI_CSG_REQ_EP_CFG_MASK) | MALI_CSG_STATE_START;
        csgIn[MALI_CSG_IN_REQ / 4u] = csgReq;
        dmbOsh();

        uint64_t tCsg = nowUs();
        ringGlbCsgDoorbellLocked(csgSlot);

        uint32_t csAck = 0;
        for (uint32_t i = 0; i < 200000u; ++i) {
            dmbOsh();
            csgAck = csgOut[MALI_CSG_OUT_ACK / 4u];
            csAck = csOut[MALI_CS_OUT_ACK / 4u];
            if ((csgAck & MALI_CSG_STATE_MASK) == MALI_CSG_STATE_START &&
                ((csgAck ^ csgReq) & MALI_CSG_REQ_EP_CFG_MASK) == 0u) {
                csgStarted = true;
                if ((csAck & MALI_CS_STATE_MASK) == MALI_CS_STATE_START) {
                    csStarted = true;
                    break;
                }
            }
            IODelay(1u);
        }
        uint64_t csgUs = nowUs() - tCsg;
        if (!csStarted) {
            kprintf("[XRING_MALI] SELFTEST FAIL: CSG/CS start timeout csg_ack=0x%x cs_ack=0x%x\n", csgAck, csAck);
            goto cleanup;
        }
        maliApplyPwrOverrideLocked(true);

        /* Execute both Phase 1 (0..128) and Phase 2 CALL+SYNC_SET64 (128..256) */
        volatile uint32_t *userIn  = reinterpret_cast<volatile uint32_t *>(uIn.cpu);
        volatile uint32_t *userOut = reinterpret_cast<volatile uint32_t *>(uOut.cpu);
        userIn[MALI_CS_USER_EXTRACT_INIT_LO / 4u] = 0u;
        userIn[MALI_CS_USER_EXTRACT_INIT_HI / 4u] = 0u;
        userIn[MALI_CS_USER_INSERT_LO / 4u]       = 256u;
        userIn[MALI_CS_USER_INSERT_HI / 4u]       = 0u;
        dmbOsh();

        uint64_t tExec = nowUs();
        maliGpu_.wr32(MALI_REG_DOORBELL(dbNr), 1u);
        totalSubmissions_++;
        xring_mali_submits = static_cast<uint32_t>(totalSubmissions_);

        uint32_t extract = 0;
        uint64_t fence64 = 0ULL;
        bool done = false;
        for (uint32_t i = 0; i < 200000u; ++i) {
            dmbOsh();
            extract = userOut[MALI_CS_USER_EXTRACT_LO / 4u];
            fence64 = reinterpret_cast<volatile uint64_t *>(dataBuf.cpu)[16];
            if (extract == 256u && fence64 == 0x0000000100000001ULL) {
                done = true;
                break;
            }
            IODelay(1u);
        }
        uint64_t execUs = nowUs() - tExec;
        dmbOsh();

        volatile uint32_t *ud = reinterpret_cast<volatile uint32_t *>(dataBuf.cpu);
        uint32_t csFault  = csOut[MALI_CS_OUT_FAULT / 4u];
        uint32_t csFatal  = csOut[MALI_CS_OUT_FATAL / 4u];
        uint32_t asFault  = maliGpu_.rd32(MALI_AS_FAULTSTATUS(asNr));
        uint32_t mmuRaw   = maliGpu_.rd32(MALI_REG_MMU_IRQ_RAWSTAT);
        uint32_t mmuFault = xring_mali_mmu_irq_page_faults(mmuRaw);
        uint32_t anyFault = csFault | csFatal | asFault | mmuFault;
        if (anyFault != 0u) {
            totalFaults_++;
            xring_mali_faults = static_cast<uint32_t>(totalFaults_);
        }
        if (done) {
            totalCompletions_++;
            xring_mali_exec_us = execUs;
        }
        pass = done &&
               ud[0] == 0x56494F4Cu &&
               ud[1] == 0x494E3942u &&
               ud[2] == 0x1337C0DEu &&
               ud[3] == 0x44444444u &&
               ud[8] == 0xCA119B03u &&
               ud[16] == 0xCAFEBABFu &&
               fence64 == 0x0000000100000001ULL &&
               anyFault == 0u;

        kprintf("[XRING_MALI] HW_SELFTEST %s: csg_us=%llu exec_us=%llu ext=%u call=0x%x fence64=0x%llx flt=0x%x\n",
                pass ? "PASS" : "FAIL",
                static_cast<unsigned long long>(csgUs),
                static_cast<unsigned long long>(execUs),
                extract, ud[8], static_cast<unsigned long long>(fence64), anyFault);
    }

cleanup:
    if (csStarted) {
        volatile uint32_t *csIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + cs.input_offset);
        volatile uint32_t *csOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + cs.output_offset);
        csIn[MALI_CS_IN_REQ / 4u] = (csIn[MALI_CS_IN_REQ / 4u] & ~MALI_CS_STATE_MASK) | MALI_CS_STATE_STOP;
        dmbOsh();
        ringCsgCsDoorbellLocked(csg, 0u);
        ringGlbCsgDoorbellLocked(csgSlot);
        for (uint32_t i = 0; i < 50000u; ++i) {
            dmbOsh();
            if ((csOut[MALI_CS_OUT_ACK / 4u] & MALI_CS_STATE_MASK) == MALI_CS_STATE_STOP) break;
            IODelay(1u);
        }
    }
    if (csgStarted) {
        volatile uint32_t *csgIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + csg.input_offset);
        volatile uint32_t *csgOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + csg.output_offset);
        csgIn[MALI_CSG_IN_REQ / 4u] = (csgIn[MALI_CSG_IN_REQ / 4u] & ~MALI_CSG_STATE_MASK) | MALI_CSG_STATE_TERMINATE;
        dmbOsh();
        ringGlbCsgDoorbellLocked(csgSlot);
        for (uint32_t i = 0; i < 50000u; ++i) {
            dmbOsh();
            if ((csgOut[MALI_CSG_OUT_ACK / 4u] & MALI_CSG_STATE_MASK) == MALI_CSG_STATE_TERMINATE) break;
            IODelay(1u);
        }
    }
    if (asLoaded)  (void)maliDisableAsLocked(asNr);
    if (as0Mapped) unmapAs0SlotPagesLocked(csgSlot);
    suspBuf.release();
    uOut.release();
    uIn.release();
    subBuf.release();
    dataBuf.release();
    ringBuf.release();
    asPt.release();
    return pass;
}

bool XringMaliCsf::runSwKmdSelfTestLocked()
{
    xring_mali_fw_info_t info{};
    xring_mali_err_t fwRc = xring_mali_fw_parse(xring_mali_fw_blob, xring_mali_fw_size, 1, &info);
    if (fwRc != XRING_MALI_OK || info.section_count != 9u || info.mapped_pages_non_prot != 240u) {
        kprintf("[XRING_MALI] SW_SELFTEST FAIL: fw_parse rc=%d sz=%u sec=%u pages=%u\n",
                static_cast<int>(fwRc), xring_mali_fw_size, info.section_count, info.mapped_pages_non_prot);
        return false;
    }

    MaliDynPtPool dynPt;
    MaliDmaBuf boBuf;
    xring_mali_lpae_ctx_t lpae{};
    auto *cli = IONewData(xring_mali_kmd_client_t, 1);
    if (cli) bzero(cli, sizeof(xring_mali_kmd_client_t));
    bool ok = false;
    if (cli && boBuf.allocContigWc(8192u)) {
        xring_mali_kmd_client_init(cli, XRING_MALI_USER_VA_MIN, XRING_MALI_USER_VA_MAX);
        uint64_t h = 0, mapBytes = 0, paOut = 0, pteOut = 0;
        uint32_t tok = 0;
        void *cookie = nullptr;
        uint64_t pkt[XRING_MALI_SUBMIT_PKT_QWORDS]{};
        xring_mali_map_attr_t attr = { 1, 1, 0, MALI_MEMATTR_IDX_NON_CACHEABLE, 0 };
        if (xring_mali_lpae_init_dynamic(&lpae, &kMaliDynPtOps, &dynPt, kClientPtMaxSlabs * kClientPtTablesPerSlab) == XRING_MALI_OK &&
            xring_mali_cs_encode_submit_packet(pkt, 96u, 0x10002000ULL, 64u, 1u, XRING_MALI_KERN_GROUP_VA_BASE, 9ULL) == XRING_MALI_OK &&
            xring_mali_tiler_encode_chunk_ptr(XRING_MALI_KERN_TILER_VA_BASE, 2u * 1024u * 1024u) == (XRING_MALI_KERN_TILER_VA_BASE | 0x200ULL) &&
            xring_mali_kmd_bo_register(cli, boBuf.bytes, XRING_MALI_BO_FLAG_WRITE_COMBINE, &boBuf, &h) == XRING_MALI_OK &&
            xring_mali_kmd_bo_cpu_map_acquire(cli, h, &tok, &mapBytes) == XRING_MALI_OK &&
            xring_mali_kmd_bo_cpu_map_release(cli, h, tok) == XRING_MALI_OK &&
            xring_mali_kmd_vma_add_ex(cli, h, 0x10000000ULL, 8192u, 4096u, XRING_MALI_VM_FLAG_READ | XRING_MALI_VM_FLAG_WRITE) == XRING_MALI_OK &&
            xring_mali_lpae_map_page(&lpae, 0x10000000ULL, boBuf.pagePa(1), attr) == XRING_MALI_OK &&
            xring_mali_lpae_translate(&lpae, 0x10000000ULL, &paOut, &pteOut) == XRING_MALI_OK &&
            paOut == boBuf.pagePa(1) &&
            xring_mali_lpae_unmap_page(&lpae, 0x10000000ULL) == XRING_MALI_OK &&
            xring_mali_kmd_vma_remove(cli, 0x10000000ULL, 8192u, nullptr) == XRING_MALI_OK &&
            xring_mali_kmd_bo_unregister(cli, h, 0, &cookie) == XRING_MALI_OK &&
            cookie == &boBuf) {
            ok = true;
        }
    }
    if (cli) IODeleteData(cli, xring_mali_kmd_client_t, 1);
    boBuf.release();
    dynPt.release();
    kprintf("[XRING_MALI] SW_SELFTEST %s: fw_sz=%u dyn_pt_tbls=%u abi=v%u\n",
            ok ? "PASS" : "FAIL", xring_mali_fw_size, lpae.used_tables, XRING_MALI_ABI_VERSION);
    return ok;
}

void XringMaliCsf::publishAgxAccelerator()
{
    if (accelService_ != nullptr) return;

    uint32_t accelEn = 1u;
    (void)PE_parse_boot_argn("xring-mali-accel", &accelEn, sizeof(accelEn));
    if (accelEn == 0u) {
        kprintf("[XRING_MALI] AGXAccelerator disabled by xring-mali-accel=0\n");
        return;
    }

    OSReturn gpuRc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily");
    kprintf("[XRING_MALI] kext_load IOGPUFamily=0x%x\n", static_cast<unsigned>(gpuRc));
    if (gpuRc != kOSReturnSuccess) {
        kprintf("[XRING_MALI] FAIL: IOGPUFamily load failed rc=0x%x\n", static_cast<unsigned>(gpuRc));
        return;
    }

    void *loadHandle = OSMetaClass::preModLoad("com.apple.iokit.IOGPUFamily");
    if (!loadHandle) {
        kprintf("[XRING_MALI] FAIL: OSMetaClass::preModLoad(IOGPUFamily) returned NULL\n");
        return;
    }
    xring_mali_accelerator_static_init();
    OSReturn postRc = OSMetaClass::postModLoad(loadHandle);
    kprintf("[XRING_MALI] AGXAccelerator postModLoad=0x%x size=%u\n",
            static_cast<unsigned>(postRc), xring_mali_accelerator_instance_size());
    if (postRc != kOSReturnSuccess) return;

    IOService *accel = xring_mali_accelerator_allocate();
    if (!accel) {
        kprintf("[XRING_MALI] FAIL: xring_mali_accelerator_allocate returned NULL\n");
        return;
    }
    if (!accel->init() || !accel->attach(this)) {
        accel->release();
        kprintf("[XRING_MALI] FAIL: AGXAccelerator init/attach failed\n");
        return;
    }
    accel->setName("AGXAccelerator");
    accel->setProperty("MetalPluginName", "NativeMaliMetal");
    accel->setProperty("MetalPluginClassName", "NativeMaliMetalDevice");
    accel->setProperty("IOUserClientClass", "AGXDeviceUserClient");
    accel->setProperty("NativeSandboxGrantProcess", "*");
    accel->setProperty("gpu-id", devInfo_.gpu_id, 32u);
    accel->setProperty("gpu-arch", "arm,mali-valhall-csf-v13");
    {
        xring_mali_g1_prop_spec_t g1Specs[XRING_MALI_G1_PROP_COUNT];
        const size_t g1Count = xring_mali_g1_get_specs(g1Specs, XRING_MALI_G1_PROP_COUNT);
        for (size_t gi = 0u; gi < g1Count; ++gi) {
            if (g1Specs[gi].kind == XRING_MALI_G1_PROP_STRING && g1Specs[gi].str_val) {
                accel->setProperty(g1Specs[gi].key, g1Specs[gi].str_val);
            } else if (g1Specs[gi].kind == XRING_MALI_G1_PROP_BOOL) {
                accel->setProperty(g1Specs[gi].key, g1Specs[gi].bool_val ? kOSBooleanTrue : kOSBooleanFalse);
            }
        }
    }
    if (!accel->start(this)) {
        accel->detach(this);
        accel->release();
        kprintf("[XRING_MALI] FAIL: AGXAccelerator start failed\n");
        return;
    }
    accelService_ = accel;
    xring_mali_accel_published = 1u;
    accel->registerService();
    kprintf("[XRING_MALI] PASS: published AGXAccelerator (IOAcceleratorES -> NativeMaliMetal / NativeMaliMetalDevice)\n");
    {
        uint32_t g1Pass = 0u;
        const int g1Rc = xring_mali_g1_run_selftest(&g1Pass);
        OSString *glesMtl = OSDynamicCast(OSString, accel->getProperty(XRING_MALI_G1_KEY_GLES_METAL_BUNDLE));
        OSString *glesBdl = OSDynamicCast(OSString, accel->getProperty(XRING_MALI_G1_KEY_GLES_BUNDLE));
        OSBoolean *glesDef = OSDynamicCast(OSBoolean, accel->getProperty(XRING_MALI_G1_KEY_GLES_DEFAULT_MTL));
        OSString *glPar   = OSDynamicCast(OSString, accel->getProperty(XRING_MALI_G1_KEY_GL_BUNDLE_PARITY));
        OSObject *cleanup = accel->getProperty(XRING_MALI_G1_KEY_FORBIDDEN_CLEANUP);
        xring_mali_g1_ioreg_readback_t rb = {
            glesMtl ? glesMtl->getCStringNoCopy() : nullptr,
            glesBdl ? glesBdl->getCStringNoCopy() : nullptr,
            glesDef != nullptr,
            glesDef ? glesDef->getValue() : false,
            glPar ? glPar->getCStringNoCopy() : nullptr,
            cleanup != nullptr,
        };
        const bool rbOk = xring_mali_g1_validate_readback(&rb);
        kprintf("[XRING_MALI] G1_IOREG ok=%u IOGLESMetalBundleName=%s IOGLESBundleName=%s IOGLESDefaultUseMetal=%u IOGLBundleName=%s EnableDataBufferCleanup=%s selftest=%s(%u/%u,rc=%d)\n",
                rbOk ? 1u : 0u,
                rb.gles_metal_bundle ? rb.gles_metal_bundle : "<missing>",
                rb.gles_bundle ? rb.gles_bundle : "<missing>",
                (rb.gles_default_use_metal_present && rb.gles_default_use_metal_val) ? 1u : 0u,
                rb.gl_bundle_parity ? rb.gl_bundle_parity : "<missing>",
                rb.enable_data_buffer_cleanup_present ? "set" : "unset",
                (g1Rc == 0 && g1Pass == XRING_MALI_G1_SELFTEST_COUNT) ? "PASS" : "FAIL",
                g1Pass, XRING_MALI_G1_SELFTEST_COUNT, g1Rc);
    }
}

void XringMaliCsf::hwBringupThread(void *arg, wait_result_t)
{
    auto *self = static_cast<XringMaliCsf *>(arg);
    IOSleep(2000u);

    IOLockLock(self->lock_);
    if (self->shuttingDown_) {
        IOLockUnlock(self->lock_);
        thread_terminate(current_thread());
        return;
    }

    xring_mali_stage = 2u;
    bool mapped =
        self->periCrg_.mapRange(XRING_PERI_CRG_BASE, 0x1000u, 0x800u) &&
        self->voteMng_.mapRange(XRING_VOTE_MNG_XCTRL_BASE, 0x1000u, 0x1000u) &&
        self->hwSpinlock_.mapRange(XRING_HWSPINLOCK_BASE, 0x1000u, 0x1000u) &&
        self->gpuCtrl_.mapRange(XRING_GPU_CTRL_BASE, 0x1000u, 0x1000u) &&
        self->lpctrlGpu_.mapRange(XRING_GPU_LPCTRL_BASE, 0x1000u, 0x800u) &&
        self->maliGpu_.mapRange(MALI_GPU_PHYS_BASE, MALI_GPU_KMD_MAP_SIZE, MALI_GPU_KMD_MAP_SIZE);
    if (!mapped) {
        kprintf("[XRING_MALI] FAIL: MMIO window mapping failed\n");
        IOLockUnlock(self->lock_);
        thread_terminate(current_thread());
        return;
    }

    if (!self->buildAs0FirmwareLocked()) {
        IOLockUnlock(self->lock_);
        thread_terminate(current_thread());
        return;
    }

    xring_mali_stage = 3u;
    uint64_t bl31Pre[4] = {};
    smcCall4(XRING_FID_BL31_GPU_POWER_GET, 0, 0, 0, bl31Pre);
    if (bl31Pre[0] != 0ULL) {
        kprintf("[XRING_MALI] FAIL: BL31 GPU_POWER_GET rc=0x%llx\n",
                static_cast<unsigned long long>(bl31Pre[0]));
        IOLockUnlock(self->lock_);
        thread_terminate(current_thread());
        return;
    }

    uint64_t tPwr = nowUs();
    int vddRc = self->vddGpuVoteLocked(XRING_MEDIA_POWER_ON, true);
    if (vddRc == 0) self->vddOn_ = true;
    int subRc = (vddRc == 0 || bl31Pre[2] != 0ULL) ? self->gpuSubsysPowerOnLocked() : -99;
    if (subRc == 0) self->subsysOn_ = true;
    uint64_t pwrUs = nowUs() - tPwr;
    if (!self->subsysOn_) {
        kprintf("[XRING_MALI] FAIL: power-on vdd=%d sub=%d\n", vddRc, subRc);
        IOLockUnlock(self->lock_);
        thread_terminate(current_thread());
        return;
    }
    self->configureGpuTpcLocked();

    /* Probe full Immortalis-G925 MC16 (PAN_ARCH=13) identity & capability registers */
    self->devInfo_.gpu_id                    = self->maliGpu_.rd32(MALI_REG_GPU_ID);
    self->devInfo_.l2_features               = self->maliGpu_.rd32(MALI_REG_L2_FEATURES);
    self->devInfo_.core_features             = self->maliGpu_.rd32(MALI_REG_CORE_FEATURES);
    self->devInfo_.tiler_features            = self->maliGpu_.rd32(MALI_REG_TILER_FEATURES);
    self->devInfo_.mem_features              = self->maliGpu_.rd32(MALI_REG_MEM_FEATURES);
    self->devInfo_.mmu_features              = self->maliGpu_.rd32(MALI_REG_MMU_FEATURES);
    self->devInfo_.as_present                = self->maliGpu_.rd32(MALI_REG_AS_PRESENT);
    self->devInfo_.csf_id                    = self->maliGpu_.rd32(MALI_REG_CSF_ID);
    self->devInfo_.shader_present            = self->maliGpu_.rd64(MALI_REG_SHADER_PRESENT_LO);
    self->devInfo_.tiler_present             = self->maliGpu_.rd64(MALI_REG_TILER_PRESENT_LO);
    self->devInfo_.l2_present                = self->maliGpu_.rd64(MALI_REG_L2_PRESENT_LO);
    self->devInfo_.coherency_features        = self->maliGpu_.rd32(MALI_REG_COHERENCY_FEATURES);
    self->devInfo_.gpu_features              = self->maliGpu_.rd64(MALI_REG_GPU_FEATURES_LO);
    self->devInfo_.thread_max_threads        = self->maliGpu_.rd32(MALI_REG_THREAD_MAX_THREADS);
    self->devInfo_.thread_max_workgroup_size = self->maliGpu_.rd32(MALI_REG_THREAD_MAX_WORKGROUP_SIZE);
    self->devInfo_.thread_max_barrier_size   = self->maliGpu_.rd32(MALI_REG_THREAD_MAX_BARRIER_SIZE);
    self->devInfo_.thread_features           = self->maliGpu_.rd32(MALI_REG_THREAD_FEATURES);
    self->devInfo_.texture_features[0]       = self->maliGpu_.rd32(MALI_REG_TEXTURE_FEATURES_0);
    self->devInfo_.texture_features[1]       = self->maliGpu_.rd32(MALI_REG_TEXTURE_FEATURES_1);
    self->devInfo_.texture_features[2]       = self->maliGpu_.rd32(MALI_REG_TEXTURE_FEATURES_2);
    self->devInfo_.texture_features[3]       = self->maliGpu_.rd32(MALI_REG_TEXTURE_FEATURES_3);
    self->devInfo_.timestamp_frequency       = readCntfrq();
    xring_mali_gpu_id = self->devInfo_.gpu_id;

    uint32_t l2Mask = static_cast<uint32_t>(self->devInfo_.l2_present & 0xFFFFFFFFULL);
    if (l2Mask == 0u) l2Mask = 1u;

    int rstRc = self->maliSoftResetLocked();
    if (rstRc == 0) {
        self->maliApplyHwQuirksLocked();
        uint32_t amba = self->maliGpu_.rd32(MALI_REG_AMBA_ENABLE);
        self->maliGpu_.wr32(MALI_REG_AMBA_ENABLE, xring_mali_amba_enable_rmw(amba, MALI_COHERENCY_NONE));
        self->devInfo_.coherency_mode = self->maliGpu_.rd32(MALI_REG_AMBA_ENABLE) & MALI_AMBA_ENABLE_COHERENCY_MASK;
        self->maliSyncTimestampOffsetLocked();
        self->maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_REG_COMMON);
        self->maliGpu_.wr32(MALI_REG_GPU_IRQ_MASK,  MALI_GPU_IRQ_REG_COMMON);
        self->maliGpu_.wr32(MALI_REG_JOB_IRQ_CLEAR, 0xFFFFFFFFu);
        self->maliGpu_.wr32(MALI_REG_JOB_IRQ_MASK,  0xFFFFFFFFu);
        self->maliGpu_.wr32(MALI_REG_MMU_IRQ_CLEAR, 0xFFFFFFFFu);
        self->maliGpu_.wr32(MALI_REG_MMU_IRQ_MASK,  MALI_MMU_IRQ_PAGE_FAULT_MASK);
        self->maliApplyPwrOverrideLocked(false);
    }

    int l2Rc = (rstRc == 0) ? self->maliL2PowerLocked(true, l2Mask) : -1;
    if (l2Rc == 0) self->l2On_ = true;

    int mrRc = self->l2On_ ? self->maliShaderMemoryRepairLocked() : -1;
    int as0Rc = (self->l2On_ && mrRc == 0) ? self->maliLoadAsLocked(0u, xring_mali_lpae_pgd_pa(&self->as0Lpae_)) : -1;
    if (as0Rc == 0) self->as0On_ = true;

    if (!self->as0On_) {
        kprintf("[XRING_MALI] FAIL: rst=%d l2=%d mr=%d as0=%d gpu_id=0x%x\n",
                rstRc, l2Rc, mrRc, as0Rc, self->devInfo_.gpu_id);
        IOLockUnlock(self->lock_);
        thread_terminate(current_thread());
        return;
    }

    if (self->maliWaitAsIdleLocked(0u, true) != 0) {
        kprintf("[XRING_MALI] FAIL: AS0 TURSEHW_2716 AS_ACTIVE_INT stuck\n");
        IOLockUnlock(self->lock_);
        thread_terminate(current_thread());
        return;
    }

    xring_mali_stage = 4u;
    uint64_t tMcu = nowUs();
    self->maliGpu_.wr32(MALI_REG_MCU_CONTROL, MALI_MCU_CONTROL_AUTO);
    self->mcuOn_ = true;

    bool mcuBootOk = false;
    for (uint32_t i = 0; i < 500000u; ++i) {
        if (self->maliGpu_.rd32(MALI_REG_JOB_IRQ_RAWSTAT) & MALI_JOB_IRQ_GLOBAL_IF) {
            mcuBootOk = true;
            break;
        }
        if (self->maliGpu_.rd32(MALI_REG_MCU_STATUS) == MALI_MCU_STATUS_FATAL) break;
        IODelay(1u);
    }
    uint64_t mcuUs = nowUs() - tMcu;
    if (!mcuBootOk) {
        kprintf("[XRING_MALI] FAIL: MCU boot timeout status=%u as0_flt=0x%x\n",
                self->maliGpu_.rd32(MALI_REG_MCU_STATUS), self->maliGpu_.rd32(MALI_AS_FAULTSTATUS(0)));
        IOLockUnlock(self->lock_);
        thread_terminate(current_thread());
        return;
    }
    self->maliGpu_.wr32(MALI_REG_JOB_IRQ_CLEAR, MALI_JOB_IRQ_GLOBAL_IF);
    dmbOsh();

    xring_mali_stage = 5u;
    uint64_t pingUs = 0;
    if (!self->runGlbInitAndPingLocked(&pingUs)) {
        IOLockUnlock(self->lock_);
        thread_terminate(current_thread());
        return;
    }

    self->devInfo_.flags = XRING_MALI_DEV_FLAG_HW_LIVE |
                           XRING_MALI_DEV_FLAG_MCU_READY |
                           XRING_MALI_DEV_FLAG_NON_COHERENT |
                           XRING_MALI_DEV_FLAG_HOST_IMPORT;
    self->hwReady_ = true;

    kprintf("[XRING_MALI] MCU_READY: id=0x%x sh=0x%llx feat=0x%llx thr=(%u,%u,0x%x) cs=(%u/%u) pwr=%llu mcu=%llu ping=%llu\n",
            self->devInfo_.gpu_id,
            static_cast<unsigned long long>(self->devInfo_.shader_present),
            static_cast<unsigned long long>(self->devInfo_.gpu_features),
            self->devInfo_.thread_max_threads, self->devInfo_.thread_max_workgroup_size,
            self->devInfo_.thread_features, self->devInfo_.cs_reg_count, self->devInfo_.scoreboard_slot_count,
            static_cast<unsigned long long>(pwrUs),
            static_cast<unsigned long long>(mcuUs),
            static_cast<unsigned long long>(pingUs));

    uint32_t runSt = 1u;
    (void)PE_parse_boot_argn("xring-mali-selftest", &runSt, sizeof(runSt));
    if (runSt != 0u) {
        bool stOk = self->runHwCsgSelfTestLocked();
        xring_mali_selftest_ok = stOk ? 1u : 0u;
        if (stOk) xring_mali_stage = 6u;
    }

    self->setProperty("gpu-id", self->devInfo_.gpu_id, 32u);
    self->setProperty("shader-present", self->devInfo_.shader_present, 64u);
    self->setProperty("glb-version", self->devInfo_.glb_version, 32u);
    self->setProperty("hw-live", 1u, 32u);
    self->setProperty("mcu-ready", 1u, 32u);

    self->attachMaliIrqsLocked();
    xring_mali_stage = 7u;
    xring_mali_ready = 1u;
    IOLockUnlock(self->lock_);

    self->registerService();
    self->publishAgxAccelerator();
    kprintf("[XRING_MALI] PASS: registered XringMaliCsf + AGXAccelerator (hw_live=1, abi=v%u)\n",
            XRING_MALI_ABI_VERSION);
    thread_terminate(current_thread());
}

void XringMaliCsf::prepareReboot()
{
    if (!lock_) return;
    IOLockLock(lock_);
    shuttingDown_ = true;
    hwReady_ = false;
    xring_mali_ready = 0u;

    detachMaliIrqsLocked();
    if (!hwLive_) {
        xring_mali_stage = 9u;
        IOLockUnlock(lock_);
        return;
    }

    if (mcuOn_ && sharedCpu_ && glbInfo_.version != 0u) {
        for (uint32_t g = 0; g < glbInfo_.group_num && g < XRING_MALI_HW_CSG_COUNT; ++g) {
            xring_mali_csg_info_t csg{};
            if (xring_mali_csg_parse_info(sharedCpu_, sharedVa_, sharedSize_, &glbInfo_, g, &csg) == XRING_MALI_OK) {
                volatile uint32_t *csgIn = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + csg.input_offset);
                volatile uint32_t *csgOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + csg.output_offset);
                if ((csgOut[MALI_CSG_OUT_ACK / 4u] & MALI_CSG_STATE_MASK) == MALI_CSG_STATE_TERMINATE) continue;
                csgIn[MALI_CSG_IN_REQ / 4u] = (csgIn[MALI_CSG_IN_REQ / 4u] & ~MALI_CSG_STATE_MASK) | MALI_CSG_STATE_TERMINATE;
                dmbOsh();
                ringGlbCsgDoorbellLocked(g);
                for (uint32_t i = 0; i < 20000u; ++i) {
                    dmbOsh();
                    if ((csgOut[MALI_CSG_OUT_ACK / 4u] & MALI_CSG_STATE_MASK) == MALI_CSG_STATE_TERMINATE) break;
                    IODelay(1u);
                }
            }
        }
    }

    uint32_t mcuSt = 0xFFu;
    if (mcuOn_) {
        maliGpu_.wr32(MALI_REG_MCU_CONTROL, MALI_MCU_CONTROL_DISABLE);
        for (uint32_t i = 0; i < 50000u; ++i) {
            mcuSt = maliGpu_.rd32(MALI_REG_MCU_STATUS);
            if (mcuSt == MALI_MCU_STATUS_DISABLED) break;
            IODelay(1u);
        }
        mcuOn_ = false;
    }

    if (as0On_) {
        for (uint32_t as = XRING_MALI_HW_USER_AS_FIRST; as <= XRING_MALI_HW_USER_AS_LAST; ++as) {
            (void)maliDisableAsLocked(as);
        }
        (void)maliDisableAsLocked(0u);
        as0On_ = false;
    }

    if (l2On_) {
        uint32_t l2Mask = static_cast<uint32_t>(devInfo_.l2_present & 0xFFFFFFFFULL);
        if (l2Mask == 0u) l2Mask = 1u;
        (void)maliL2PowerLocked(false, l2Mask);
        l2On_ = false;
    }

    int subOffRc = 0;
    if (subsysOn_) {
        subOffRc = gpuSubsysPowerOffLocked();
        subsysOn_ = false;
        IODelay(5000u);
    }

    int vddOffRc = 0;
    if (vddOn_) {
        vddOffRc = vddGpuVoteLocked(XRING_MEDIA_POWER_OFF, false);
        vddOn_ = false;
        IODelay(2000u);
    }

    uint64_t bl31Post[4] = {};
    smcCall4(XRING_FID_BL31_GPU_POWER_GET, 0, 0, 0, bl31Post);
    xring_mali_stage = 9u;
    kprintf("[XRING_MALI] REBOOT_TEARDOWN PASS: mcu_st=%u sub_off=%d vdd_off=%d bl31=(%llu,%llu)\n",
            mcuSt, subOffRc, vddOffRc,
            static_cast<unsigned long long>(bl31Post[2]),
            static_cast<unsigned long long>(bl31Post[3]));
    IOLockUnlock(lock_);
}

/* =========================================================================
 * LRU AS1..AS7 & CSG0..CSG6 Virtualization Engine (caller holds lock_)
 * ========================================================================= */

void XringMaliCsf::clearAndUnmaskFaultAsLocked(uint32_t asNr)
{
    if (asNr >= 8u || !irqLock_) return;
    const uint32_t bit = (1u << asNr);
    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(irqLock_);
    irqFaultSnap_[asNr].valid = 0u;
    __atomic_fetch_and(&irqMmuFaultMask_, ~bit, __ATOMIC_ACQ_REL);
    if (hwLive_ && maliGpu_.base) {
        maliGpu_.wr32(MALI_REG_MMU_IRQ_CLEAR, bit);
        if (__atomic_load_n(&irqActive_, __ATOMIC_RELAXED) && !irqState_.storm_tripped) {
            uint32_t curMask = maliGpu_.rd32(MALI_REG_MMU_IRQ_MASK);
            maliGpu_.wr32(MALI_REG_MMU_IRQ_MASK, curMask | (bit & MALI_MMU_IRQ_PAGE_FAULT_MASK));
        }
    }
    IOSimpleLockUnlockEnableInterrupt(irqLock_, istate);
}

bool XringMaliCsf::reloadAs0FirmwareImagesLocked()
{
    if (!as0Pt_.cpu || xring_mali_fw_size < MALI_CSF_FW_HDR_MIN_SIZE) return false;
    /* Unmap all user CSG slot pages from AS0 LPAE without touching GPU registers (GPU is in reset). */
    for (uint32_t s = 0u; s < kHwUserCsgSlots; ++s) {
        uint64_t baseVa = kAs0SlotBaseVa + static_cast<uint64_t>(s) * kAs0SlotStrideVa;
        for (uint32_t q = 0u; q < XRING_MALI_GROUP_MAX_SUBQUEUES; ++q) {
            uint64_t qVa = baseVa + static_cast<uint64_t>(q) * 0x2000ULL;
            (void)xring_mali_lpae_unmap_page(&as0Lpae_, qVa + 0x0000ULL);
            (void)xring_mali_lpae_unmap_page(&as0Lpae_, qVa + 0x1000ULL);
        }
        for (uint32_t p = 0u; p < kAs0SuspendPages; ++p) {
            (void)xring_mali_lpae_unmap_page(&as0Lpae_, baseVa + kAs0SuspendOffsetVa + static_cast<uint64_t>(p) * 4096ULL);
        }
    }
    /* Reload mutable/shared FW sections from immutable embedded firmware blob (no DMA realloc). */
    for (uint32_t i = 0u; i < fwInfo_.section_count; ++i) {
        const xring_mali_fw_section_t &s = fwInfo_.sections[i];
        if (s.is_protected || (!s.is_write && !s.is_shared)) continue;
        if (!fwSecBufs_[i].cpu) return false;
        const size_t secBytes = static_cast<size_t>(s.num_pages) * XRING_MALI_PAGE_SIZE;
        bzero(fwSecBufs_[i].cpu, secBytes);
        const uint32_t dlen = (s.data_end > s.data_start) ? (s.data_end - s.data_start) : 0u;
        if (dlen > 0u && static_cast<size_t>(dlen) <= secBytes) {
            memcpy(fwSecBufs_[i].cpu, xring_mali_fw_blob + s.data_start, dlen);
        }
        if (s.is_shared) {
            dsbOshSt();
        } else {
            dcacheCivacRange(fwSecBufs_[i].cpu, secBytes);
        }
    }
    dcacheCivacRange(as0Pt_.cpu, static_cast<size_t>(as0Lpae_.used_tables) * XRING_MALI_PAGE_SIZE);
    return sharedCpu_ != nullptr;
}

bool XringMaliCsf::recoverGpuResetLocked(const char *reason)
{
    if (!hwLive_ || !maliGpu_.base || shuttingDown_) return false;
    const uint64_t tStart = nowUs();
    if (!violin_mali_reset_guard_begin_v26b(&resetGuard_, tStart)) {
        kprintf("[XRING_MALI] GPU_RESET_SUPPRESSED reason=%s total=%u sup=%u\n",
                reason ? reason : "?", resetGuard_.total_resets, resetGuard_.suppressed_resets);
        return false;
    }

    kprintf("[XRING_MALI] GPU_RESET_START reason=%s resets=%u\n",
            reason ? reason : "?", resetGuard_.total_resets);

    hwReady_ = false;
    detachMaliIrqsLocked();

    if (irqLock_) {
        IOInterruptState istate = IOSimpleLockLockDisableInterrupt(irqLock_);
        __atomic_store_n(&irqMmuFaultMask_, 0u, __ATOMIC_RELEASE);
        for (uint32_t a = 0u; a < 8u; ++a) irqFaultSnap_[a] = ViolinMaliAsFaultSnapshot{};
        IOSimpleLockUnlockEnableInterrupt(irqLock_, istate);
    }

    /* Detach all resident CSG/AS bindings cleanly so healthy clients re-bind on next submit. */
    for (uint32_t s = 0u; s < kHwUserCsgSlots; ++s) {
        MaliClientGroup *g = csgBind_[s].group;
        if (g) {
            g->resident = false;
            g->hwCsgSlot = ~0u;
            g->hwAsNr = 0u;
            g->hasSuspendedState = false;
            for (uint32_t q = 0u; q < g->subqueueCount; ++q) {
                g->subq[q].insertOff = 0ULL;
            }
        }
        csgBind_[s] = CsgBinding{};
    }
    for (uint32_t a = 0u; a < 8u; ++a) asBind_[a] = AsBinding{};
    (void)xring_mali_lru_init(&asLru_, XRING_MALI_HW_USER_AS_FIRST, kHwUserAsSlots);
    (void)xring_mali_lru_init(&csgLru_, 0u, kHwUserCsgSlots);

    mcuOn_ = false;
    as0On_ = false;
    l2On_ = false;

    int rstRc = maliSoftResetLocked();
    if (rstRc != 0) {
        const uint32_t clearMask = MALI_GPU_IRQ_REG_COMMON |
                                   MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED |
                                   MALI_GPU_IRQ_FLUSH_PA_RANGE_COMPLETED;
        maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, clearMask);
        maliGpu_.wr32(MALI_REG_GPU_COMMAND, MALI_GPU_CMD_HARD_RESET);
        for (uint32_t i = 0u; i < 50000u; ++i) {
            if (maliGpu_.rd32(MALI_REG_GPU_IRQ_RAWSTAT) & MALI_GPU_IRQ_RESET_COMPLETED) {
                maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, clearMask);
                rstRc = 0;
                break;
            }
            IODelay(1u);
        }
    }

    bool ok = false;
    uint64_t pingUs = 0ULL;
    if (rstRc == 0) {
        maliApplyHwQuirksLocked();
        uint32_t amba = maliGpu_.rd32(MALI_REG_AMBA_ENABLE);
        maliGpu_.wr32(MALI_REG_AMBA_ENABLE, xring_mali_amba_enable_rmw(amba, MALI_COHERENCY_NONE));
        maliSyncTimestampOffsetLocked();
        maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_REG_COMMON);
        maliGpu_.wr32(MALI_REG_GPU_IRQ_MASK,  MALI_GPU_IRQ_REG_COMMON);
        maliGpu_.wr32(MALI_REG_JOB_IRQ_CLEAR, 0xFFFFFFFFu);
        maliGpu_.wr32(MALI_REG_JOB_IRQ_MASK,  0xFFFFFFFFu);
        maliGpu_.wr32(MALI_REG_MMU_IRQ_CLEAR, 0xFFFFFFFFu);
        maliGpu_.wr32(MALI_REG_MMU_IRQ_MASK,  MALI_MMU_IRQ_PAGE_FAULT_MASK);
        maliApplyPwrOverrideLocked(false);

        uint32_t l2Mask = static_cast<uint32_t>(devInfo_.l2_present & 0xFFFFFFFFULL);
        if (l2Mask == 0u) l2Mask = 1u;
        if (maliL2PowerLocked(true, l2Mask) == 0) {
            l2On_ = true;
            if (maliShaderMemoryRepairLocked() == 0 && reloadAs0FirmwareImagesLocked() &&
                maliLoadAsLocked(0u, xring_mali_lpae_pgd_pa(&as0Lpae_)) == 0) {
                as0On_ = true;
                if (maliWaitAsIdleLocked(0u, true) == 0) {
                    maliGpu_.wr32(MALI_REG_MCU_CONTROL, MALI_MCU_CONTROL_AUTO);
                    mcuOn_ = true;
                    bool mcuBootOk = false;
                    for (uint32_t i = 0u; i < 500000u; ++i) {
                        if (maliGpu_.rd32(MALI_REG_JOB_IRQ_RAWSTAT) & MALI_JOB_IRQ_GLOBAL_IF) {
                            mcuBootOk = true;
                            break;
                        }
                        if (maliGpu_.rd32(MALI_REG_MCU_STATUS) == MALI_MCU_STATUS_FATAL) break;
                        IODelay(1u);
                    }
                    if (mcuBootOk) {
                        maliGpu_.wr32(MALI_REG_JOB_IRQ_CLEAR, MALI_JOB_IRQ_GLOBAL_IF);
                        dmbOsh();
                        if (runGlbInitAndPingLocked(&pingUs)) {
                            hwReady_ = true;
                            attachMaliIrqsLocked();
                            ok = true;
                        }
                    }
                }
            }
        }
    }

    __atomic_fetch_add(&xring_mali_v26b_gpu_resets, 1ULL, __ATOMIC_RELAXED);
    violin_mali_reset_guard_end_v26b(&resetGuard_);
    __atomic_add_fetch(&gpuResetEpoch_, 1u, __ATOMIC_RELEASE);
    __atomic_add_fetch(&irqSyncSeq_, 1ULL, __ATOMIC_RELEASE);
    __asm__ volatile("sev" ::: "memory");
    thread_wakeup(static_cast<event_t>(&irqWaitEvent_));
    kprintf("[XRING_MALI] GPU_RESET_DONE ok=%u dt_us=%llu ping_us=%llu reason=%s\n",
            ok ? 1u : 0u,
            static_cast<unsigned long long>(nowUs() - tStart),
            static_cast<unsigned long long>(pingUs),
            reason ? reason : "?");
    return ok;
}

void XringMaliCsf::checkGroupFaultsLocked(MaliClientGroup *grp, bool allowEvict)
{
    if (!hwLive_ || !hwReady_ || !grp || !grp->resident) return;
    dmbOsh();
    const uint32_t faultAs = grp->hwAsNr;
    const uint32_t faultSlot = grp->hwCsgSlot;
    const uint32_t mmuRawNow = maliGpu_.rd32(MALI_REG_MMU_IRQ_RAWSTAT);
    const uint32_t latchedNow = __atomic_load_n(&irqMmuFaultMask_, __ATOMIC_ACQUIRE);
    const uint32_t effMmuMask = violin_mali_effective_fault_mask_v26b(latchedNow, mmuRawNow);
    if ((effMmuMask & VIOLIN_MALI_V26B_AS0_FAULT_BIT) != 0u) {
        kprintf("[XRING_MALI] AS0_MCU_FAULT mmu=0x%x latch=0x%x as0_flt=0x%x as0_addr=0x%llx\n",
                mmuRawNow, latchedNow, maliGpu_.rd32(MALI_AS_FAULTSTATUS(0)),
                static_cast<unsigned long long>(maliGpu_.rd64(MALI_AS_FAULTADDRESS_LO(0))));
        if (allowEvict) (void)recoverGpuResetLocked("as0_mcu_fault");
        return;
    }
    const uint32_t asIrqBits = (faultAs >= 1u && faultAs <= 7u) ? (1u << faultAs) : 0u;

    /* Wave 3.0e P2 (Defect B1): gate on effective fault mask (ISR-latched OR poll RAWSTAT),
     * NOT RAWSTAT alone — eliminates dead-code bypass when IRQs are attached (mali.att=1)! */
    if (asIrqBits != 0u && (effMmuMask & asIrqBits) != 0u) {
        ViolinMaliAsFaultSnapshot snap{};
        if (irqLock_) {
            IOInterruptState istate = IOSimpleLockLockDisableInterrupt(irqLock_);
            snap = irqFaultSnap_[faultAs];
            IOSimpleLockUnlockEnableInterrupt(irqLock_, istate);
        }
        uint32_t asFault = snap.valid ? snap.fault_status : maliGpu_.rd32(MALI_AS_FAULTSTATUS(faultAs));
        uint64_t asAddr  = snap.valid ? snap.fault_addr   : maliGpu_.rd64(MALI_AS_FAULTADDRESS_LO(faultAs));
        uint64_t asExtra = snap.valid ? snap.fault_extra  : maliGpu_.rd64(MALI_AS_FAULTEXTRA_LO(faultAs));
        if (asFault == 0u) {
            asFault = maliGpu_.rd32(MALI_AS_FAULTSTATUS(faultAs));
            asAddr  = maliGpu_.rd64(MALI_AS_FAULTADDRESS_LO(faultAs));
            asExtra = maliGpu_.rd64(MALI_AS_FAULTEXTRA_LO(faultAs));
        }
        grp->groupState |= XRING_MALI_GROUP_STATE_FATAL_FAULT;
        uint8_t fCode = 0u, fAcc = 0u, fCore = 0u, fUtlb = 0u, fIr = 0u;
        violin_mali_decode_fault_source_v26b(asFault, &fCode, &fAcc, &fCore, &fUtlb, &fIr);
        __atomic_store_n(&xring_mali_v26b_last_fault_as, faultAs, __ATOMIC_RELAXED);
        __atomic_store_n(&xring_mali_v26b_last_fault_status, asFault, __ATOMIC_RELAXED);
        __atomic_store_n(&xring_mali_v26b_last_fault_addr, asAddr, __ATOMIC_RELAXED);

        uint32_t gpuFlt   = maliGpu_.rd32(MALI_REG_GPU_FAULTSTATUS);
        uint64_t gpuFaddr = gpuFlt ? maliGpu_.rd64(MALI_REG_GPU_FAULTADDRESS_LO) : 0ULL;
        if ((grp->faultLoggedMask & 0x80000000u) == 0u) {
            grp->faultLoggedMask |= 0x80000000u;
            totalFaults_++;
            xring_mali_faults = static_cast<uint32_t>(totalFaults_);
            kprintf("[XRING_MALI] GROUP_AS_FAULT grp=%llu proc=%s as=%u csg=%u as_flt=0x%x src=(c=%u,u=%u,ir=%u,code=0x%x,acc=%u) as_addr=0x%llx extra=0x%llx mmu=0x%x latch=0x%x gflt=0x%x gaddr=0x%llx\n",
                    static_cast<unsigned long long>(grp->groupId), grp->procName, grp->hwAsNr, grp->hwCsgSlot,
                    asFault, fCore, fUtlb, fIr, fCode, fAcc,
                    static_cast<unsigned long long>(asAddr),
                    static_cast<unsigned long long>(asExtra), mmuRawNow, latchedNow,
                    gpuFlt, static_cast<unsigned long long>(gpuFaddr));
            /* Request live CSG status snapshot so CS_OUT_STATUS_CMD_PTR reflects faulting PC */
            volatile uint32_t *csgIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->csgInfo.input_offset);
            volatile uint32_t *csgOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->csgInfo.output_offset);
            uint32_t stAck = csgOut[MALI_CSG_OUT_ACK / 4u];
            uint32_t stReq = (csgIn[MALI_CSG_IN_REQ / 4u] & ~MALI_CSG_REQ_STATUS_UPDATE_MASK) |
                             ((~stAck) & MALI_CSG_REQ_STATUS_UPDATE_MASK);
            csgIn[MALI_CSG_IN_REQ / 4u] = stReq;
            dmbOsh();
            ringGlbCsgDoorbellLocked(grp->hwCsgSlot);
            for (uint32_t sp = 0; sp < 5000u; ++sp) {
                dmbOsh();
                if (((csgOut[MALI_CSG_OUT_ACK / 4u] ^ stReq) & MALI_CSG_REQ_STATUS_UPDATE_MASK) == 0u) break;
                IODelay(1u);
            }
            for (uint32_t dq = 0; dq < grp->subqueueCount; ++dq) {
                volatile uint32_t *dOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[dq].csInfo.output_offset);
                volatile uint32_t *duOut = reinterpret_cast<volatile uint32_t *>(grp->subq[dq].userOut.cpu);
                uint64_t dExt = duOut ? (static_cast<uint64_t>(duOut[MALI_CS_USER_EXTRACT_LO / 4u]) |
                                         (static_cast<uint64_t>(duOut[MALI_CS_USER_EXTRACT_HI / 4u]) << 32))
                                      : 0ULL;
                uint64_t dPc  = static_cast<uint64_t>(dOut[MALI_CS_OUT_STATUS_CMD_PTR_LO / 4u]) |
                                (static_cast<uint64_t>(dOut[MALI_CS_OUT_STATUS_CMD_PTR_HI / 4u]) << 32);
                kprintf("[XRING_MALI]   AS_FLT_Q grp=%llu q=%u ins=%llu ext=%llu done=%llu/%llu pc=0x%llx\n",
                        static_cast<unsigned long long>(grp->groupId), dq,
                        static_cast<unsigned long long>(grp->subq[dq].insertOff),
                        static_cast<unsigned long long>(dExt),
                        static_cast<unsigned long long>(grp->readCompletedFence(dq)),
                        static_cast<unsigned long long>(grp->subq[dq].lastSubmittedFence),
                        static_cast<unsigned long long>(dPc));
                kprintf("[XRING_MALI]   AS_FLT_S q=%u wait=0x%x blk=0x%x flt=0x%x fat=0x%x saddr=0x%llx ssz=%u\n",
                        dq,
                        dOut[MALI_CS_OUT_STATUS_WAIT / 4u],
                        dOut[MALI_CS_OUT_STATUS_BLOCKED_REASON / 4u],
                        dOut[MALI_CS_OUT_FAULT / 4u],
                        dOut[MALI_CS_OUT_FATAL / 4u],
                        static_cast<unsigned long long>(grp->subq[dq].lastStreamAddr),
                        grp->subq[dq].lastStreamSize);
                IOMemoryDescriptor *sdesc = grp->subq[dq].lastStreamDesc;
                uint64_t sboOff = grp->subq[dq].lastStreamBoOff;
                uint32_t ssz = grp->subq[dq].lastStreamSize;
                if (sdesc && ssz >= 8u && sboOff + 8u <= sdesc->getLength()) {
                    uint32_t maxDump = (dq == 0u) ? 384u : 256u;
                    uint32_t dlen = ssz < maxDump ? ssz : maxDump;
                    if (sboOff + dlen > sdesc->getLength()) {
                        dlen = static_cast<uint32_t>(sdesc->getLength() - sboOff);
                    }
                    dlen &= ~7u;
                    uint64_t cpuQ[48]{};
                    (void)sdesc->readBytes(static_cast<IOByteCount>(sboOff), cpuQ, dlen);
                    uint64_t dram0 = 0xDEADDEADDEADDEADULL;
                    IOMemoryMap *wcMap = sdesc->createMappingInTask(
                        kernel_task, 0, static_cast<IOOptionBits>(kIOMapAnywhere | kIOMapWriteCombineCache));
                    if (wcMap && wcMap->getVirtualAddress() && sboOff + 8u <= wcMap->getLength()) {
                        dram0 = *reinterpret_cast<const volatile uint64_t *>(wcMap->getVirtualAddress() + sboOff);
                    }
                    if (wcMap) wcMap->release();
                    kprintf("[XRING_MALI]   CS_VIEW q=%u boOff=0x%llx dram0=0x%llx cpu0=0x%llx nq=%u\n",
                            dq, static_cast<unsigned long long>(sboOff),
                            static_cast<unsigned long long>(dram0),
                            static_cast<unsigned long long>(cpuQ[0]), dlen / 8u);
                    uint32_t nq = dlen / 8u;
                    for (uint32_t qi = 0; qi < nq; qi += 4u) {
                        uint64_t w0 = (qi + 0u < nq) ? cpuQ[qi + 0u] : 0ULL;
                        uint64_t w1 = (qi + 1u < nq) ? cpuQ[qi + 1u] : 0ULL;
                        uint64_t w2 = (qi + 2u < nq) ? cpuQ[qi + 2u] : 0ULL;
                        uint64_t w3 = (qi + 3u < nq) ? cpuQ[qi + 3u] : 0ULL;
                        kprintf("[XRING_MALI]   CS q=%u +%03x: %016llx %016llx %016llx %016llx\n",
                                dq, qi * 8u,
                                static_cast<unsigned long long>(w0),
                                static_cast<unsigned long long>(w1),
                                static_cast<unsigned long long>(w2),
                                static_cast<unsigned long long>(w3));
                    }
                }
            }
        }
        /* Strict avalon_r49p1 ordering (mali_kbase_mmu_csf.c:297-322):
         * 1. maliDisableAsLocked(faultAs) [LOCK -> CLN_INV_L2_LSC -> UNMAPPED -> UNLOCK]
         * 2. Terminate CSG slot & release LRU bindings
         * 3. ONLY THEN clear MMU_IRQ_CLEAR & re-enable MMU_IRQ_MASK for faultAs! */
        (void)maliDisableAsLocked(faultAs);
        if (allowEvict) {
            bool termOk = true;
            if (faultSlot < kHwUserCsgSlots && csgBind_[faultSlot].group == grp) {
                uint64_t badCid = csgBind_[faultSlot].clientId;
                uint64_t badGid = grp->groupId;
                termOk = evictCsgSlotLocked(faultSlot, false, true);
                (void)xring_mali_lru_release(&csgLru_, badGid, 1, nullptr);
                if (badCid != 0ULL && asBind_[faultAs].clientId == badCid) {
                    (void)xring_mali_lru_release(&asLru_, badCid, 1, nullptr);
                    asBind_[faultAs] = AsBinding{};
                }
                __atomic_fetch_add(&xring_mali_v26b_as_isolations, 1ULL, __ATOMIC_RELAXED);
                kprintf("[XRING_MALI] GROUP_AS_FAULT_ISOLATED grp=%llu proc=%s as=%u csg=%u termOk=%u\n",
                        static_cast<unsigned long long>(badGid), grp->procName, faultAs, faultSlot,
                        termOk ? 1u : 0u);
            }
            clearAndUnmaskFaultAsLocked(faultAs);
            if (!termOk) {
                (void)recoverGpuResetLocked("as_fault_csg_term_fail");
            }
            return;
        }
    }

    bool anyCsFault = false;
    for (uint32_t q = 0; q < grp->subqueueCount; ++q) {
        volatile uint32_t *csIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[q].csInfo.input_offset);
        volatile uint32_t *csOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[q].csInfo.output_offset);
        uint32_t csReq = csIn[MALI_CS_IN_REQ / 4u];
        uint32_t csAck = csOut[MALI_CS_OUT_ACK / 4u];
        uint32_t flt   = csOut[MALI_CS_OUT_FAULT / 4u];
        uint32_t fat   = csOut[MALI_CS_OUT_FATAL / 4u];
        bool evFatal   = ((csAck ^ csReq) & MALI_CS_REQ_FATAL_MASK) != 0u;
        bool evFault   = ((csAck ^ csReq) & MALI_CS_REQ_FAULT_MASK) != 0u;
        if (evFatal || evFault) {
            anyCsFault = true;
            grp->fatalQueues |= (1u << q);
            grp->groupState |= XRING_MALI_GROUP_STATE_FATAL_FAULT;
            /* Acknowledge CS fault/fatal toggle bits so MCU stops re-asserting stale event */
            const uint32_t ackBits = (evFatal ? MALI_CS_REQ_FATAL_MASK : 0u) |
                                     (evFault ? MALI_CS_REQ_FAULT_MASK : 0u);
            csIn[MALI_CS_IN_REQ / 4u] = (csReq & ~ackBits) | (csAck & ackBits);
            dmbOsh();
            if ((grp->faultLoggedMask & (1u << q)) == 0u) {
                grp->faultLoggedMask |= (1u << q);
                totalFaults_++;
                xring_mali_faults = static_cast<uint32_t>(totalFaults_);
                uint64_t fltInfo = static_cast<uint64_t>(csOut[MALI_CS_OUT_FAULT_INFO_LO / 4u]) |
                                   (static_cast<uint64_t>(csOut[MALI_CS_OUT_FAULT_INFO_HI / 4u]) << 32);
                uint64_t fatInfo = static_cast<uint64_t>(csOut[MALI_CS_OUT_FATAL_INFO_LO / 4u]) |
                                   (static_cast<uint64_t>(csOut[MALI_CS_OUT_FATAL_INFO_HI / 4u]) << 32);
                uint64_t cmdPtr  = static_cast<uint64_t>(csOut[MALI_CS_OUT_STATUS_CMD_PTR_LO / 4u]) |
                                   (static_cast<uint64_t>(csOut[MALI_CS_OUT_STATUS_CMD_PTR_HI / 4u]) << 32);
                volatile uint32_t *uOut = reinterpret_cast<volatile uint32_t *>(grp->subq[q].userOut.cpu);
                uint64_t ext = uOut ? (static_cast<uint64_t>(uOut[MALI_CS_USER_EXTRACT_LO / 4u]) |
                                       (static_cast<uint64_t>(uOut[MALI_CS_USER_EXTRACT_HI / 4u]) << 32))
                                    : 0ULL;
                kprintf("[XRING_MALI] GROUP_FAULT grp=%llu as=%u csg=%u q=%u ack=0x%x req=0x%x flt=0x%x fat=0x%x fi=0x%llx fti=0x%llx pc=0x%llx ins=%llu ext=%llu feat=0x%x\n",
                        static_cast<unsigned long long>(grp->groupId), grp->hwAsNr, grp->hwCsgSlot, q,
                        csAck, csReq, flt, fat,
                        static_cast<unsigned long long>(fltInfo),
                        static_cast<unsigned long long>(fatInfo),
                        static_cast<unsigned long long>(cmdPtr),
                        static_cast<unsigned long long>(grp->subq[q].insertOff),
                        static_cast<unsigned long long>(ext),
                        grp->subq[q].csInfo.features);
            }
        }
    }

    /* Wave 3.0e P3 (Defect B2): immediately terminate/evict faulted CSG (e.g., flt=0x69
     * RESOURCE_EVICTION_TIMEOUT) so endpoints are released to healthy clients (backboardd). */
    if (anyCsFault && allowEvict && faultSlot < kHwUserCsgSlots && csgBind_[faultSlot].group == grp) {
        uint64_t badCid = csgBind_[faultSlot].clientId;
        uint64_t badGid = grp->groupId;
        if (faultAs >= 1u && faultAs <= 7u) {
            (void)maliDisableAsLocked(faultAs);
        }
        bool termOk = evictCsgSlotLocked(faultSlot, false, true);
        (void)xring_mali_lru_release(&csgLru_, badGid, 1, nullptr);
        if (badCid != 0ULL && faultAs >= 1u && faultAs <= 7u && asBind_[faultAs].clientId == badCid) {
            (void)xring_mali_lru_release(&asLru_, badCid, 1, nullptr);
            asBind_[faultAs] = AsBinding{};
        }
        if (faultAs >= 1u && faultAs <= 7u && (effMmuMask & (1u << faultAs)) != 0u) {
            clearAndUnmaskFaultAsLocked(faultAs);
        }
        __atomic_fetch_add(&xring_mali_v26b_csg_fault_evicts, 1ULL, __ATOMIC_RELAXED);
        kprintf("[XRING_MALI] GROUP_CS_FAULT_EVICTED grp=%llu proc=%s as=%u csg=%u termOk=%u\n",
                static_cast<unsigned long long>(badGid), grp->procName, faultAs, faultSlot,
                termOk ? 1u : 0u);
        if (!termOk) {
            (void)recoverGpuResetLocked("cs_fault_evict_fail");
        }
    }
}

bool XringMaliCsf::evictCsgSlotLocked(uint32_t csgSlot, bool waitDrain, bool terminateOnly)
{
    if (csgSlot >= kHwUserCsgSlots) return true;
    CsgBinding &cb = csgBind_[csgSlot];
    MaliClientGroup *grp = cb.group;
    if (!grp) return true;

    bool suspendedOk = false;
    bool csgTerminated = false;
    const bool wasResident = grp->resident;
    if (hwLive_ && hwReady_ && wasResident) {
        if (waitDrain && !grp->isIdle()) {
            for (uint32_t i = 0; i < 200000u && !grp->isIdle(); ++i) {
                IODelay(1u);
            }
        }
        bool drained = grp->isIdle();
        if (!terminateOnly) {
            checkGroupFaultsLocked(grp, false);
        }
        const bool isFaulted = (grp->groupState & XRING_MALI_GROUP_STATE_FATAL_FAULT) != 0u;
        const bool wantSuspend = !terminateOnly && !isFaulted && drained;
        volatile uint32_t *csgIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->csgInfo.input_offset);
        volatile uint32_t *csgOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->csgInfo.output_offset);

        if (wantSuspend) {
            /* Per avalon_r49p1 halt_csg_slot(group, true): send CSG_REQ_STATE_SUSPEND directly
             * WITHOUT stopping individual CSs first, so MCU saves r0..r127 into suspendBuf. */
            csgIn[MALI_CSG_IN_REQ / 4u] = (csgIn[MALI_CSG_IN_REQ / 4u] & ~MALI_CSG_STATE_MASK) | MALI_CSG_STATE_SUSPEND;
            dmbOsh();
            ringGlbCsgDoorbellLocked(csgSlot);
            uint32_t csgAckEnd = 0u;
            for (uint32_t i = 0; i < 100000u; ++i) {
                dmbOsh();
                csgAckEnd = csgOut[MALI_CSG_OUT_ACK / 4u];
                if ((csgAckEnd & MALI_CSG_STATE_MASK) == MALI_CSG_STATE_SUSPEND) {
                    suspendedOk = true;
                    break;
                }
                IODelay(1u);
            }
            if (suspendedOk) {
                /* Per avalon_r49p1 cleanup_csg_slot(): reset CS_REQ to STOP (no doorbell) */
                for (uint32_t q = 0; q < grp->subqueueCount; ++q) {
                    volatile uint32_t *csIn = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[q].csInfo.input_offset);
                    csIn[MALI_CS_IN_REQ / 4u] = (csIn[MALI_CS_IN_REQ / 4u] & ~MALI_CS_STATE_MASK) | MALI_CS_STATE_STOP;
                }
                dmbOsh();
                /* unmapAs0SlotPagesLocked calls maliFlushAsLocked(0, true) flushing suspendBuf to DRAM */
                unmapAs0SlotPagesLocked(csgSlot);
                grp->hasSuspendedState = true;
                __atomic_add_fetch(&xring_mali_csg_suspends, 1u, __ATOMIC_RELAXED);
            } else {
                kprintf("[XRING_MALI] CSG_SUSPEND_TIMEOUT grp=%llu proc=%s csg=%u csgAck=0x%x mcu=%u as0Flt=0x%x\n",
                        static_cast<unsigned long long>(grp->groupId), grp->procName, csgSlot,
                        csgAckEnd, maliGpu_.rd32(MALI_REG_MCU_STATUS), maliGpu_.rd32(MALI_AS_FAULTSTATUS(0)));
            }
        }

        if (!suspendedOk) {
            const uint32_t csStopMax = isFaulted ? 5000u : 50000u;
            const uint32_t csgTermMax = isFaulted ? 10000u : 100000u;
            bool csAllStopped = true;
            for (uint32_t q = 0; q < grp->subqueueCount; ++q) {
                volatile uint32_t *csIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[q].csInfo.input_offset);
                volatile uint32_t *csOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[q].csInfo.output_offset);
                csIn[MALI_CS_IN_REQ / 4u] = (csIn[MALI_CS_IN_REQ / 4u] & ~MALI_CS_STATE_MASK) | MALI_CS_STATE_STOP;
                dmbOsh();
                ringCsgCsDoorbellLocked(grp->csgInfo, q);
                ringGlbCsgDoorbellLocked(csgSlot);
                bool stopped = false;
                for (uint32_t i = 0; i < csStopMax; ++i) {
                    dmbOsh();
                    if ((csOut[MALI_CS_OUT_ACK / 4u] & MALI_CS_STATE_MASK) == MALI_CS_STATE_STOP) {
                        stopped = true;
                        break;
                    }
                    IODelay(1u);
                }
                if (!stopped) csAllStopped = false;
            }
            csgIn[MALI_CSG_IN_REQ / 4u] = (csgIn[MALI_CSG_IN_REQ / 4u] & ~MALI_CSG_STATE_MASK) | MALI_CSG_STATE_TERMINATE;
            dmbOsh();
            ringGlbCsgDoorbellLocked(csgSlot);
            uint32_t csgAckEnd = 0u;
            for (uint32_t i = 0; i < csgTermMax; ++i) {
                dmbOsh();
                csgAckEnd = csgOut[MALI_CSG_OUT_ACK / 4u];
                if ((csgAckEnd & MALI_CSG_STATE_MASK) == MALI_CSG_STATE_TERMINATE) {
                    csgTerminated = true;
                    break;
                }
                IODelay(1u);
            }
            if (!drained || !csAllStopped || !csgTerminated) {
                kprintf("[XRING_MALI] CSG_EVICT_TIMEOUT grp=%llu proc=%s csg=%u idle=%u csStop=%u csgTerm=%u csgAck=0x%x mcu=%u as0Flt=0x%x\n",
                        static_cast<unsigned long long>(grp->groupId), grp->procName, csgSlot,
                        drained ? 1u : 0u, csAllStopped ? 1u : 0u, csgTerminated ? 1u : 0u,
                        csgAckEnd, maliGpu_.rd32(MALI_REG_MCU_STATUS), maliGpu_.rd32(MALI_AS_FAULTSTATUS(0)));
            }
            if (csgTerminated) {
                unmapAs0SlotPagesLocked(csgSlot);
            }
            grp->hasSuspendedState = false;
        }
    }

    grp->resident = false;
    grp->hwCsgSlot = ~0u;
    grp->hwAsNr = 0u;
    if (!suspendedOk) {
        for (uint32_t q = 0; q < grp->subqueueCount; ++q) {
            grp->subq[q].insertOff = 0ULL;
        }
    }
    cb = CsgBinding{};
    return (!hwLive_ || !hwReady_ || !wasResident) || suspendedOk || csgTerminated;
}

void XringMaliCsf::unblockAnyFaultedAsLocked()
{
    if (!hwLive_ || !hwReady_) return;
    const uint32_t mmuRaw = maliGpu_.rd32(MALI_REG_MMU_IRQ_RAWSTAT);
    const uint32_t effMask = violin_mali_effective_fault_mask_v26b(
        __atomic_load_n(&irqMmuFaultMask_, __ATOMIC_ACQUIRE), mmuRaw);
    if (effMask == 0u) return;
    if ((effMask & VIOLIN_MALI_V26B_AS0_FAULT_BIT) != 0u) {
        kprintf("[XRING_MALI] AS0_MCU_FAULT_UNBLOCK mmu=0x%x eff=0x%x as0_flt=0x%x\n",
                mmuRaw, effMask, maliGpu_.rd32(MALI_AS_FAULTSTATUS(0)));
        (void)recoverGpuResetLocked("as0_mcu_fault");
        return;
    }
    for (uint32_t as = 1u; as <= 7u; ++as) {
        const uint32_t irqBits = (1u << as);
        if ((effMask & irqBits) == 0u) continue;
        bool isolated = false;
        for (uint32_t s = 0u; s < kHwUserCsgSlots; ++s) {
            if (csgBind_[s].group && csgBind_[s].asNr == as) {
                checkGroupFaultsLocked(csgBind_[s].group, true);
                isolated = true;
                if (!hwReady_) return; /* escalated to GPU reset */
            }
        }
        /* If no CSG was bound (or fault bit is still latched), isolate AS directly */
        const uint32_t postEff = violin_mali_effective_fault_mask_v26b(
            __atomic_load_n(&irqMmuFaultMask_, __ATOMIC_ACQUIRE),
            maliGpu_.rd32(MALI_REG_MMU_IRQ_RAWSTAT));
        if (!isolated || (postEff & irqBits) != 0u) {
            (void)maliDisableAsLocked(as);
            if (asBind_[as].clientId != 0ULL) {
                (void)xring_mali_lru_release(&asLru_, asBind_[as].clientId, 1, nullptr);
                asBind_[as] = AsBinding{};
            }
            clearAndUnmaskFaultAsLocked(as);
            __atomic_fetch_add(&xring_mali_v26b_as_isolations, 1ULL, __ATOMIC_RELAXED);
            kprintf("[XRING_MALI] AS_FAULT_UNBLOCKED as=%u mmu=0x%x eff=0x%x\n", as, mmuRaw, effMask);
        }
    }
}

void XringMaliCsf::recordEvictWaitUs(uint64_t waitUs)
{
    uint64_t cur = __atomic_load_n(&xring_mali_v26_evict_wait_us_max, __ATOMIC_RELAXED);
    while (waitUs > cur &&
           !__atomic_compare_exchange_n(&xring_mali_v26_evict_wait_us_max, &cur, waitUs,
                                        true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
}

void XringMaliCsf::waitIrqSliceUnlocked(uint64_t sliceUs)
{
    const uint64_t seqBefore = __atomic_load_n(&irqSyncSeq_, __ATOMIC_ACQUIRE);
    IOLockUnlock(lock_);
    uint64_t dl = 0ULL;
    clock_interval_to_deadline(static_cast<uint32_t>(sliceUs), kMicrosecondScale, &dl);
    (void)assert_wait_deadline(static_cast<event_t>(&irqWaitEvent_), THREAD_UNINT, dl);
    if (__atomic_load_n(&irqSyncSeq_, __ATOMIC_ACQUIRE) != seqBefore || shuttingDown_) {
        clear_wait(current_thread(), THREAD_AWAKENED);
    } else {
        (void)thread_block(THREAD_CONTINUE_NULL);
    }
    IOLockLock(lock_);
}

IOReturn XringMaliCsf::ensureClientAsLocked(uint64_t clientId, uint64_t pgdPa, uint32_t *asNrOut)
{
    return ensureClientAsWithPinLocked(clientId, pgdPa, false, asNrOut);
}

IOReturn XringMaliCsf::ensureClientAsWithPinLocked(uint64_t clientId, uint64_t pgdPa, bool pinClient, uint32_t *asNrOut)
{
    if (!asNrOut || clientId == 0ULL) return kIOReturnBadArgument;
    const uint32_t knobV26 = (&violin_knob_perf120_v26_smooth != nullptr)
        ? __atomic_load_n(&violin_knob_perf120_v26_smooth, __ATOMIC_ACQUIRE) : 1u;

    uint64_t waitStartUs = 0ULL;
    uint32_t pickIdx = 0u;
    bool wasResident = false;
    bool needsEvict = false;
    bool evictIdle = false;

    for (;;) {
        if (shuttingDown_) return kIOReturnNotReady;
        uint8_t asIdle[XRING_MALI_LRU_MAX_SLOTS]{};
        for (uint32_t i = 0u; i < asLru_.slot_count && i < XRING_MALI_LRU_MAX_SLOTS; ++i) {
            asIdle[i] = 1u;
            const uint32_t candAs = asLru_.first_hw_id + i;
            for (uint32_t s = 0u; s < kHwUserCsgSlots; ++s) {
                if (csgBind_[s].group && csgBind_[s].asNr == candAs && !csgBind_[s].group->isIdle()) {
                    asIdle[i] = 0u;
                    break;
                }
            }
        }
        if (!violin_mali_lru_pick_slot_v26(asLru_.slot_count, asLru_.owner_id, asLru_.last_used,
                                           asLru_.pin_count, asIdle, clientId, knobV26,
                                           &pickIdx, &wasResident, &needsEvict, &evictIdle)) {
            return kIOReturnNoResources;
        }
        if (wasResident) {
            asLru_.last_used[pickIdx] = asLru_.clock_seq++;
            const uint32_t hwAs = asLru_.first_hw_id + pickIdx;
            if (violin_mali_should_pin_slot_v26(pinClient, knobV26, asLru_.pin_count[pickIdx])) {
                (void)xring_mali_lru_pin(&asLru_, hwAs);
            }
            *asNrOut = hwAs;
            return kIOReturnSuccess;
        }
        if (needsEvict && !evictIdle) {
            if (waitStartUs == 0ULL) waitStartUs = nowUs();
            const uint64_t waitedUs = nowUs() - waitStartUs;
            if (violin_mali_evict_should_wait_unlocked_v26(false, knobV26, waitedUs)) {
                waitIrqSliceUnlocked(VIOLIN_MALI_V26_EVICT_DRAIN_SLICE_US);
                continue;
            }
        }
        break;
    }

    if (waitStartUs != 0ULL) {
        recordEvictWaitUs(nowUs() - waitStartUs);
    }

    const uint32_t hwAs = asLru_.first_hw_id + pickIdx;
    const uint64_t evictedClient = needsEvict ? asLru_.owner_id[pickIdx] : 0ULL;
    if (evictedClient != 0ULL) {
        __atomic_add_fetch(&xring_mali_as_evictions, 1u, __ATOMIC_RELAXED);
        if (evictIdle) __atomic_fetch_add(&xring_mali_v26_evict_idle_hits, 1ULL, __ATOMIC_RELAXED);
        else           __atomic_fetch_add(&xring_mali_v26_evict_busy_hits, 1ULL, __ATOMIC_RELAXED);
        for (uint32_t s = 0; s < kHwUserCsgSlots; ++s) {
            if (csgBind_[s].group && csgBind_[s].asNr == hwAs) {
                uint64_t oldGrp = csgBind_[s].groupId;
                evictCsgSlotLocked(s, true);
                (void)xring_mali_lru_release(&csgLru_, oldGrp, 1, nullptr);
                __atomic_add_fetch(&xring_mali_csg_evictions, 1u, __ATOMIC_RELAXED);
            }
        }
        if (hwLive_ && hwReady_) {
            (void)maliDisableAsLocked(hwAs);
        }
    }

    asLru_.owner_id[pickIdx] = clientId;
    asLru_.last_used[pickIdx] = asLru_.clock_seq++;
    asLru_.pin_count[pickIdx] = 0u;
    if (hwLive_ && hwReady_) {
        if (maliLoadAsLocked(hwAs, pgdPa) != 0) {
            (void)xring_mali_lru_release(&asLru_, clientId, 1, nullptr);
            return kIOReturnIOError;
        }
        /* Wave 3.0e P5 (Defect A1): purge stale GPU L2 PTW lines for freshly bound client PGDs */
        (void)maliFlushAsLocked(hwAs, false);
    }
    if (violin_mali_should_pin_slot_v26(pinClient, knobV26, asLru_.pin_count[pickIdx])) {
        (void)xring_mali_lru_pin(&asLru_, hwAs);
    }
    asBind_[hwAs].clientId = clientId;
    asBind_[hwAs].pgdPa = pgdPa;
    *asNrOut = hwAs;
    return kIOReturnSuccess;
}

IOReturn XringMaliCsf::ensureGroupResidentLocked(uint64_t clientId, uint64_t pgdPa, MaliClientGroup *grp)
{
    unblockAnyFaultedAsLocked();
    const uint32_t knobV26 = (&violin_knob_perf120_v26_smooth != nullptr)
        ? __atomic_load_n(&violin_knob_perf120_v26_smooth, __ATOMIC_ACQUIRE) : 1u;
    const bool pinGrp = grp->isBackboardd;

    uint32_t asNr = 0u;
    IOReturn rc = ensureClientAsWithPinLocked(clientId, pgdPa, pinGrp, &asNr);
    if (rc != kIOReturnSuccess) return rc;
    if (!grp->active || (grp->groupState & XRING_MALI_GROUP_STATE_FATAL_FAULT)) {
        return kIOReturnIOError;
    }

    /* Fast path: group already resident on this exact AS */
    if (grp->resident && grp->hwAsNr == asNr && grp->hwCsgSlot < kHwUserCsgSlots) {
        const uint32_t idx = grp->hwCsgSlot - csgLru_.first_hw_id;
        if (idx < csgLru_.slot_count && csgLru_.owner_id[idx] == grp->groupId) {
            csgLru_.last_used[idx] = csgLru_.clock_seq++;
            if (violin_mali_should_pin_slot_v26(pinGrp, knobV26, csgLru_.pin_count[idx])) {
                (void)xring_mali_lru_pin(&csgLru_, grp->hwCsgSlot);
            }
        }
        return kIOReturnSuccess;
    }

    uint64_t waitStartUs = 0ULL;
    uint32_t pickIdx = 0u;
    bool wasResident = false;
    bool needsEvict = false;
    bool evictIdle = false;

    for (;;) {
        if (shuttingDown_) return kIOReturnNotReady;
        if (!grp->active || (grp->groupState & XRING_MALI_GROUP_STATE_FATAL_FAULT)) {
            return kIOReturnIOError;
        }
        /* Re-verify if a concurrent thread on grp already made grp resident while lock_ was dropped */
        if (grp->resident && grp->hwAsNr == asNr &&
            grp->hwCsgSlot >= csgLru_.first_hw_id &&
            grp->hwCsgSlot < (csgLru_.first_hw_id + csgLru_.slot_count) &&
            csgBind_[grp->hwCsgSlot].group == grp) {
            const uint32_t idx = grp->hwCsgSlot - csgLru_.first_hw_id;
            if (csgLru_.owner_id[idx] == grp->groupId) {
                csgLru_.last_used[idx] = csgLru_.clock_seq++;
                if (violin_mali_should_pin_slot_v26(pinGrp, knobV26, csgLru_.pin_count[idx])) {
                    (void)xring_mali_lru_pin(&csgLru_, grp->hwCsgSlot);
                }
            }
            if (waitStartUs != 0ULL) recordEvictWaitUs(nowUs() - waitStartUs);
            return kIOReturnSuccess;
        }
        uint8_t csgIdle[XRING_MALI_LRU_MAX_SLOTS]{};
        for (uint32_t i = 0u; i < csgLru_.slot_count && i < XRING_MALI_LRU_MAX_SLOTS; ++i) {
            const uint32_t s = csgLru_.first_hw_id + i;
            csgIdle[i] = (s >= kHwUserCsgSlots || !csgBind_[s].group || csgBind_[s].group->isIdle()) ? 1u : 0u;
        }
        if (!violin_mali_lru_pick_slot_v26(csgLru_.slot_count, csgLru_.owner_id, csgLru_.last_used,
                                           csgLru_.pin_count, csgIdle, grp->groupId, knobV26,
                                           &pickIdx, &wasResident, &needsEvict, &evictIdle)) {
            return kIOReturnNoResources;
        }
        if (needsEvict && !evictIdle) {
            if (waitStartUs == 0ULL) waitStartUs = nowUs();
            const uint64_t waitedUs = nowUs() - waitStartUs;
            if (violin_mali_evict_should_wait_unlocked_v26(false, knobV26, waitedUs)) {
                waitIrqSliceUnlocked(VIOLIN_MALI_V26_EVICT_DRAIN_SLICE_US);
                /* Re-verify AS residency if lock_ was dropped */
                rc = ensureClientAsWithPinLocked(clientId, pgdPa, pinGrp, &asNr);
                if (rc != kIOReturnSuccess) return rc;
                continue;
            }
        }
        break;
    }

    if (waitStartUs != 0ULL) {
        recordEvictWaitUs(nowUs() - waitStartUs);
    }

    const uint32_t csgSlot = csgLru_.first_hw_id + pickIdx;
    if (wasResident) {
        if (grp->resident && grp->hwAsNr == asNr && grp->hwCsgSlot == csgSlot &&
            csgBind_[csgSlot].group == grp) {
            csgLru_.last_used[pickIdx] = csgLru_.clock_seq++;
            if (violin_mali_should_pin_slot_v26(pinGrp, knobV26, csgLru_.pin_count[pickIdx])) {
                (void)xring_mali_lru_pin(&csgLru_, csgSlot);
            }
            return kIOReturnSuccess;
        }
        /* Stale LRU ownership or AS mismatch on pickIdx: evict cleanly before reprogramming! */
        evictCsgSlotLocked(csgSlot, true);
    }
    const uint64_t evictedGrp = needsEvict ? csgLru_.owner_id[pickIdx] : 0ULL;
    if (evictedGrp != 0ULL) {
        __atomic_add_fetch(&xring_mali_csg_evictions, 1u, __ATOMIC_RELAXED);
        if (evictIdle) __atomic_fetch_add(&xring_mali_v26_evict_idle_hits, 1ULL, __ATOMIC_RELAXED);
        else           __atomic_fetch_add(&xring_mali_v26_evict_busy_hits, 1ULL, __ATOMIC_RELAXED);
        evictCsgSlotLocked(csgSlot, true);
    }

    csgLru_.owner_id[pickIdx] = grp->groupId;
    csgLru_.last_used[pickIdx] = csgLru_.clock_seq++;
    csgLru_.pin_count[pickIdx] = 0u;
    if (violin_mali_should_pin_slot_v26(pinGrp, knobV26, csgLru_.pin_count[pickIdx])) {
        (void)xring_mali_lru_pin(&csgLru_, csgSlot);
    }

    grp->hwCsgSlot = csgSlot;
    grp->hwAsNr = asNr;

    if (!hwLive_ || !hwReady_) {
        grp->resident = true;
        csgBind_[csgSlot] = { grp->groupId, clientId, asNr, grp };
        return kIOReturnSuccess;
    }

    if (xring_mali_csg_parse_info(sharedCpu_, sharedVa_, sharedSize_, &glbInfo_, csgSlot, &grp->csgInfo) != XRING_MALI_OK) {
        (void)xring_mali_lru_release(&csgLru_, grp->groupId, 1, nullptr);
        return kIOReturnIOError;
    }
    const bool isResume = grp->hasSuspendedState;
    for (uint32_t q = 0; q < grp->subqueueCount; ++q) {
        if (xring_mali_cs_parse_info(sharedCpu_, sharedVa_, sharedSize_, &grp->csgInfo, q, &grp->subq[q].csInfo) != XRING_MALI_OK) {
            (void)xring_mali_lru_release(&csgLru_, grp->groupId, 1, nullptr);
            return kIOReturnIOError;
        }
        volatile uint32_t *uIn = reinterpret_cast<volatile uint32_t *>(grp->subq[q].userIn.cpu);
        volatile uint32_t *uOut = reinterpret_cast<volatile uint32_t *>(grp->subq[q].userOut.cpu);
        if (isResume) {
            /* Per avalon_r49p1 program_cs_extract_init(): preserve ring cursors and
             * seed CS_EXTRACT_INIT from last CS_EXTRACT before CSG_REQ_STATE_RESUME. */
            dmbOsh();
            uIn[MALI_CS_USER_EXTRACT_INIT_LO / 4u] = uOut[MALI_CS_USER_EXTRACT_LO / 4u];
            uIn[MALI_CS_USER_EXTRACT_INIT_HI / 4u] = uOut[MALI_CS_USER_EXTRACT_HI / 4u];
            uIn[MALI_CS_USER_INSERT_LO / 4u]       = static_cast<uint32_t>(grp->subq[q].insertOff & 0xFFFFFFFFULL);
            uIn[MALI_CS_USER_INSERT_HI / 4u]       = static_cast<uint32_t>(grp->subq[q].insertOff >> 32);
        } else {
            /* Reset ring cursors cleanly on fresh CSG START */
            grp->subq[q].insertOff = 0ULL;
            uIn[MALI_CS_USER_EXTRACT_INIT_LO / 4u] = 0u;
            uIn[MALI_CS_USER_EXTRACT_INIT_HI / 4u] = 0u;
            uIn[MALI_CS_USER_INSERT_LO / 4u]       = 0u;
            uIn[MALI_CS_USER_INSERT_HI / 4u]       = 0u;
            uOut[MALI_CS_USER_EXTRACT_LO / 4u]     = 0u;
            uOut[MALI_CS_USER_EXTRACT_HI / 4u]     = 0u;
        }
    }
    dsbOshSt();

    if (!mapAs0GroupPagesLocked(csgSlot, grp)) {
        (void)xring_mali_lru_release(&csgLru_, grp->groupId, 1, nullptr);
        return kIOReturnNoResources;
    }

    uint64_t slotBaseVa = kAs0SlotBaseVa + static_cast<uint64_t>(csgSlot) * kAs0SlotStrideVa;
    for (uint32_t q = 0; q < grp->subqueueCount; ++q) {
        uint64_t qVa = slotBaseVa + static_cast<uint64_t>(q) * 0x2000ULL;
        uint32_t dbNr = csgSubqueueDoorbell(csgSlot, q);
        volatile uint32_t *csIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[q].csInfo.input_offset);
        volatile uint32_t *csOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[q].csInfo.output_offset);
        uint32_t csAckPrev = csOut[MALI_CS_OUT_ACK / 4u];
        csIn[MALI_CS_IN_BASE_LO / 4u]        = static_cast<uint32_t>(grp->subq[q].ringGpuVa & 0xFFFFFFFFULL);
        csIn[MALI_CS_IN_BASE_HI / 4u]        = static_cast<uint32_t>(grp->subq[q].ringGpuVa >> 32);
        csIn[MALI_CS_IN_SIZE / 4u]           = grp->ringBytes;
        csIn[MALI_CS_IN_USER_INPUT_LO / 4u]  = static_cast<uint32_t>((qVa + 0x0000ULL) & 0xFFFFFFFFULL);
        csIn[MALI_CS_IN_USER_INPUT_HI / 4u]  = static_cast<uint32_t>((qVa + 0x0000ULL) >> 32);
        csIn[MALI_CS_IN_USER_OUTPUT_LO / 4u] = static_cast<uint32_t>((qVa + 0x1000ULL) & 0xFFFFFFFFULL);
        csIn[MALI_CS_IN_USER_OUTPUT_HI / 4u] = static_cast<uint32_t>((qVa + 0x1000ULL) >> 32);
        csIn[MALI_CS_IN_CONFIG / 4u]         = (dbNr << 8u) | (grp->priority & 0xFu);
        csIn[MALI_CS_IN_ACK_IRQ_MASK / 4u]   = 0xFFFFFFFFu;
        /* Sync all CS event/toggle bits from CS_ACK so reused CS slots never trigger stale events */
        csIn[MALI_CS_IN_REQ / 4u]            = (csAckPrev & ~MALI_CS_STATE_MASK) | MALI_CS_STATE_START | MALI_CS_REQ_IDLE_EMPTY_MASK;
        dmbOsh();
        ringCsgCsDoorbellLocked(grp->csgInfo, q);
    }

    uint64_t cMask = grp->computeMask  ? (grp->computeMask  & devInfo_.shader_present) : devInfo_.shader_present;
    uint64_t fMask = grp->fragmentMask ? (grp->fragmentMask & devInfo_.shader_present) : devInfo_.shader_present;
    uint64_t tMask = grp->tilerMask    ? (grp->tilerMask    & devInfo_.tiler_present)  : devInfo_.tiler_present;
    if (cMask == 0ULL) cMask = devInfo_.shader_present;
    if (fMask == 0ULL) fMask = devInfo_.shader_present;
    if (tMask == 0ULL) tMask = devInfo_.tiler_present;

    volatile uint32_t *csgIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->csgInfo.input_offset);
    volatile uint32_t *csgOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->csgInfo.output_offset);
    uint64_t suspVa = slotBaseVa + kAs0SuspendOffsetVa;
    csgIn[MALI_CSG_IN_ALLOW_COMPUTE_LO / 4u]     = static_cast<uint32_t>(cMask & 0xFFFFFFFFULL);
    csgIn[MALI_CSG_IN_ALLOW_COMPUTE_HI / 4u]     = static_cast<uint32_t>(cMask >> 32);
    csgIn[MALI_CSG_IN_ALLOW_FRAGMENT_LO / 4u]    = static_cast<uint32_t>(fMask & 0xFFFFFFFFULL);
    csgIn[MALI_CSG_IN_ALLOW_FRAGMENT_HI / 4u]    = static_cast<uint32_t>(fMask >> 32);
    csgIn[MALI_CSG_IN_ALLOW_OTHER / 4u]          = static_cast<uint32_t>(tMask & 0xFFFFFFFFULL);
    csgIn[MALI_CSG_IN_EP_REQ_LO / 4u]            = xring_mali_csg_ep_req_lo(grp->maxCompute, grp->maxFragment, grp->maxTiler, static_cast<uint8_t>(grp->priority));
    csgIn[MALI_CSG_IN_EP_REQ_HI / 4u]            = 0u;
    csgIn[MALI_CSG_IN_CONFIG / 4u]               = asNr;
    csgIn[MALI_CSG_IN_SUSPEND_BUF_LO / 4u]       = static_cast<uint32_t>(suspVa & 0xFFFFFFFFULL);
    csgIn[MALI_CSG_IN_SUSPEND_BUF_HI / 4u]       = static_cast<uint32_t>(suspVa >> 32);
    csgIn[MALI_CSG_IN_PROTM_SUSPEND_BUF_LO / 4u] = 0u;
    csgIn[MALI_CSG_IN_PROTM_SUSPEND_BUF_HI / 4u] = 0u;
    csgIn[MALI_CSG_IN_ACK_IRQ_MASK / 4u]         = 0xFFFFFFFFu;

    dmbOsh();
    uint32_t csgAck = csgOut[MALI_CSG_OUT_ACK / 4u];
    /* Preserve all non-state, non-EP_CFG toggle bits from CSG_ACK (IDLE/STATUS_UPDATE/SYNC_UPDATE/PROGRESS_TIMER)
     * per avalon_r49p1 mali_kbase_csf_scheduler.c:2980-2992 */
    const uint32_t targetCsgState = isResume ? MALI_CSG_STATE_RESUME : MALI_CSG_STATE_START;
    uint32_t csgReq = 0u;
    if (irqLock_) {
        IOInterruptState istate = IOSimpleLockLockDisableInterrupt(irqLock_);
        csgAck = csgOut[MALI_CSG_OUT_ACK / 4u];
        csgReq = (csgAck & ~(MALI_CSG_STATE_MASK | MALI_CSG_REQ_EP_CFG_MASK)) |
                 ((~csgAck) & MALI_CSG_REQ_EP_CFG_MASK) |
                 targetCsgState;
        csgIn[MALI_CSG_IN_REQ / 4u] = csgReq;
        dmbOsh();
        IOSimpleLockUnlockEnableInterrupt(irqLock_, istate);
    } else {
        csgReq = (csgAck & ~(MALI_CSG_STATE_MASK | MALI_CSG_REQ_EP_CFG_MASK)) |
                 ((~csgAck) & MALI_CSG_REQ_EP_CFG_MASK) |
                 targetCsgState;
        csgIn[MALI_CSG_IN_REQ / 4u] = csgReq;
        dmbOsh();
    }
    ringGlbCsgDoorbellLocked(csgSlot);

    bool started = false;
    for (uint32_t i = 0; i < 200000u; ++i) {
        dmbOsh();
        csgAck = csgOut[MALI_CSG_OUT_ACK / 4u];
        if ((csgAck & MALI_CSG_STATE_MASK) == targetCsgState &&
            ((csgAck ^ csgReq) & MALI_CSG_REQ_EP_CFG_MASK) == 0u) {
            bool allCs = true;
            for (uint32_t q = 0; q < grp->subqueueCount; ++q) {
                volatile uint32_t *csOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[q].csInfo.output_offset);
                if ((csOut[MALI_CS_OUT_ACK / 4u] & MALI_CS_STATE_MASK) != MALI_CS_STATE_START) {
                    allCs = false;
                    break;
                }
            }
            if (allCs) { started = true; break; }
        }
        IODelay(1u);
    }

    if (!started) {
        volatile uint32_t *cs0Out = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[0].csInfo.output_offset);
        kprintf("[XRING_MALI] CSG_START_TIMEOUT grp=%llu proc=%s res=%u as=%u csg=%u req=0x%x ack=0x%x cs0Ack=0x%x mcu=%u as0Flt=0x%x\n",
                static_cast<unsigned long long>(grp->groupId), grp->procName, isResume ? 1u : 0u, asNr, csgSlot,
                csgReq, csgAck, cs0Out[MALI_CS_OUT_ACK / 4u],
                maliGpu_.rd32(MALI_REG_MCU_STATUS), maliGpu_.rd32(MALI_AS_FAULTSTATUS(0)));
        unmapAs0SlotPagesLocked(csgSlot);
        (void)xring_mali_lru_release(&csgLru_, grp->groupId, 1, nullptr);
        grp->hwCsgSlot = ~0u;
        grp->hwAsNr = 0u;
        return kIOReturnTimeout;
    }

    if (isResume) {
        grp->hasSuspendedState = false;
        uint32_t rcnt = __atomic_add_fetch(&xring_mali_csg_resumes, 1u, __ATOMIC_RELAXED);
        if (rcnt <= 10u || (rcnt % 50u) == 0u) {
            kprintf("[XRING_MALI] CSG_RESUME_OK #%u grp=%llu proc=%s as=%u csg=%u q0_ins=%llu\n",
                    rcnt, static_cast<unsigned long long>(grp->groupId), grp->procName,
                    asNr, csgSlot, static_cast<unsigned long long>(grp->subq[0].insertOff));
        }
    }
    maliApplyPwrOverrideLocked(true);
    grp->resident = true;
    csgBind_[csgSlot] = { grp->groupId, clientId, asNr, grp };
    return kIOReturnSuccess;
}

/* =========================================================================
 * XringMaliCsf IOService Lifecycle & Thread-Safe Client Backends
 * ========================================================================= */

bool XringMaliCsf::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;

    lock_ = IOLockAlloc();
    irqLock_ = IOSimpleLockAlloc();
    if (!lock_ || !irqLock_) {
        if (irqLock_) { IOSimpleLockFree(irqLock_); irqLock_ = nullptr; }
        if (lock_) { IOLockFree(lock_); lock_ = nullptr; }
        IOService::stop(provider);
        return false;
    }
    {
        uint32_t irqPass = 0u;
        int irqRc = xring_mali_irq_run_selftest(&irqPass);
        xring_mali_irq_selftest_ok = (irqRc == 0 && irqPass == XRING_MALI_IRQ_SELFTEST_COUNT) ? 1u : 0u;
        kprintf("[XRING_MALI_IRQ] selftest=%s(%u/%u,rc=%d)\n",
                xring_mali_irq_selftest_ok ? "PASS" : "FAIL", irqPass, XRING_MALI_IRQ_SELFTEST_COUNT, irqRc);
        uint32_t tpcPass = 0u;
        int tpcRc = xring_mali_tpc_run_selftest(&tpcPass);
        xring_mali_tpc_selftest_ok = (tpcRc == 0 && tpcPass == XRING_MALI_TPC_SELFTEST_COUNT) ? 1u : 0u;
        kprintf("[XRING_MALI_TPC] selftest=%s(%u/%u,rc=%d)\n",
                xring_mali_tpc_selftest_ok ? "PASS" : "FAIL", tpcPass, XRING_MALI_TPC_SELFTEST_COUNT, tpcRc);
        uint32_t v25Pass = 0u;
        int v25Rc = violin_mali_v25_run_selftest(&v25Pass);
        const bool v25Ok = (v25Rc == 0 && v25Pass == VIOLIN_MALI_V25_SELFTEST_COUNT);
        __atomic_store_n(&xring_mali_v25_selftest_ok, v25Ok ? 1u : 0u, __ATOMIC_RELEASE);
        kprintf("[XRING_MALI_V25_SELFTEST] %s %u/%u rc=%d\n",
                v25Ok ? "PASS" : "FAIL", v25Pass, VIOLIN_MALI_V25_SELFTEST_COUNT, v25Rc);
        uint32_t v26Pass = 0u;
        int v26Rc = violin_mali_smooth_v26_selftest(&v26Pass);
        const bool v26Ok = (v26Rc == 0 && v26Pass == VIOLIN_MALI_V26_SELFTEST_COUNT);
        __atomic_store_n(&xring_mali_v26_selftest_ok, v26Ok ? 1u : 0u, __ATOMIC_RELEASE);
        kprintf("[XRING_MALI_V26_SELFTEST] %s %u/%u rc=%d\n",
                v26Ok ? "PASS" : "FAIL", v26Pass, VIOLIN_MALI_V26_SELFTEST_COUNT, v26Rc);
        uint32_t v26bPass = 0u;
        int v26bRc = violin_mali_v26b_selftest(&v26bPass);
        const bool v26bOk = (v26bRc == 0 && v26bPass == VIOLIN_MALI_V26B_SELFTEST_COUNT);
        __atomic_store_n(&xring_mali_v26b_selftest_ok, v26bOk ? 1u : 0u, __ATOMIC_RELEASE);
        kprintf("[XRING_MALI_V26B_SELFTEST] %s %u/%u rc=%d\n",
                v26bOk ? "PASS" : "FAIL", v26bPass, VIOLIN_MALI_V26B_SELFTEST_COUNT, v26bRc);
    }
    violin_mali_reset_guard_init_v26b(&resetGuard_);
    xring_mali_sync_pool_init();
    xring_mali_hw_alloc_init(&hwAlloc_);
    (void)xring_mali_lru_init(&asLru_, XRING_MALI_HW_USER_AS_FIRST, kHwUserAsSlots);
    (void)xring_mali_lru_init(&csgLru_, 0u, kHwUserCsgSlots);

    /* Populate baseline ABI v2 Immortalis-G925 MC16 (PAN_ARCH=13) defaults (overwritten by live probe) */
    bzero(&devInfo_, sizeof(devInfo_));
    devInfo_.abi_version               = XRING_MALI_ABI_VERSION;
    devInfo_.gpu_id                    = 0xD8300015u;
    devInfo_.l2_features               = 0x08140306u;
    devInfo_.core_features             = 0x50000004u;
    devInfo_.tiler_features            = 0x00000809u;
    devInfo_.mem_features              = 0x00000301u;
    devInfo_.mmu_features              = 0x00002830u;
    devInfo_.as_present                = 0x000000FFu;
    devInfo_.csf_id                    = 0x04200412u;
    devInfo_.glb_version               = 0x030A0000u;
    devInfo_.group_num                 = 8u;
    devInfo_.stream_num                = 4u;
    devInfo_.shader_present            = 0x05770677ULL;
    devInfo_.tiler_present             = 0x1ULL;
    devInfo_.l2_present                = 0x1ULL;
    devInfo_.va_bits                   = 48u;
    devInfo_.pa_bits                   = 40u;
    devInfo_.va_start                  = XRING_MALI_USER_VA_MIN;
    devInfo_.va_size                   = XRING_MALI_USER_VA_MAX - XRING_MALI_USER_VA_MIN;
    devInfo_.max_bo_bytes              = XRING_MALI_MAX_BO_BYTES;
    devInfo_.coherency_mode            = MALI_COHERENCY_NONE;
    devInfo_.coherency_features        = 0u;
    devInfo_.gpu_features              = 0x00000001ULL;
    devInfo_.thread_max_threads        = 2048u;
    devInfo_.thread_max_workgroup_size = 1024u;
    devInfo_.thread_max_barrier_size   = 1024u;
    devInfo_.thread_features           = 0x00020000u;
    devInfo_.texture_features[0]       = 0xC1FFFEFFu;
    devInfo_.texture_features[1]       = 0x0000FFFFu;
    devInfo_.cs_reg_count              = 128u;
    devInfo_.scoreboard_slot_count     = 16u;
    devInfo_.unpreserved_cs_reg_count  = 4u;
    devInfo_.max_subqueues             = XRING_MALI_GROUP_MAX_SUBQUEUES;
    devInfo_.timestamp_frequency       = readCntfrq();
    devInfo_.flags                     = XRING_MALI_DEV_FLAG_NON_COHERENT | XRING_MALI_DEV_FLAG_HOST_IMPORT;

    setProperty("IOUserClientClass", "AGXDeviceUserClient");
    setProperty("kmd-abi-version", XRING_MALI_ABI_VERSION, 32u);
    setProperty("gpu-arch", "arm,mali-valhall-csf-v13");

    uint32_t isQemu = 0u, maliEn = 0u, runSt = 1u;
    (void)PE_parse_boot_argn("violin_qemu", &isQemu, sizeof(isQemu));
    (void)PE_parse_boot_argn("xring-mali", &maliEn, sizeof(maliEn));
    (void)PE_parse_boot_argn("xring-mali-selftest", &runSt, sizeof(runSt));

    hwLive_ = (isQemu == 0u && maliEn == 1u);
    xring_mali_hw_live = hwLive_ ? 1u : 0u;
    xring_mali_stage = 1u;

    if (!hwLive_) {
        unsigned long long zeroVal = 0ULL;
        setProperty("hw-live", zeroVal, 32u);
        setProperty("mcu-ready", zeroVal, 32u);
        if (runSt != 0u) {
            IOLockLock(lock_);
            bool ok = runSwKmdSelfTestLocked();
            IOLockUnlock(lock_);
            xring_mali_selftest_ok = ok ? 1u : 0u;
        }
        xring_mali_stage = 7u;
        xring_mali_ready = 1u;
        registerService();
        publishAgxAccelerator();
        kprintf("[XRING_MALI] PASS: registered XringMaliCsf + AGXAccelerator (hw_live=0, st=%u)\n",
                xring_mali_selftest_ok);
    }
    return true;
}

void XringMaliCsf::launchLiveHwBringup()
{
    if (!hwLive_) return;
    thread_t thr = nullptr;
    if (kernel_thread_start(hwBringupThread, this, &thr) == KERN_SUCCESS) {
        thread_deallocate(thr);
        kprintf("[XRING_MALI] started live Immortalis-G925 MC16 bring-up thread\n");
    } else {
        kprintf("[XRING_MALI] FAIL: kernel_thread_start failed\n");
    }
}

void XringMaliCsf::stop(IOService *provider)
{
    prepareReboot();
    IOService::stop(provider);
}

void XringMaliCsf::free()
{
    if (accelService_) {
        accelService_->release();
        accelService_ = nullptr;
    }
    for (uint32_t i = 0; i < XRING_MALI_FW_MAX_SECTIONS; ++i) fwSecBufs_[i].release();
    as0Pt_.release();
    maliGpu_.release();
    lpctrlGpu_.release();
    gpuCtrl_.release();
    hwSpinlock_.release();
    voteMng_.release();
    periCrg_.release();
    if (lock_) {
        IOLockFree(lock_);
        lock_ = nullptr;
    }
    IOService::free();
}

uint64_t XringMaliCsf::allocClientId()
{
    IOLockLock(lock_);
    uint64_t id = nextClientId_++;
    IOLockUnlock(lock_);
    return id;
}

uint64_t XringMaliCsf::allocGroupId()
{
    IOLockLock(lock_);
    uint64_t id = nextGroupId_++;
    IOLockUnlock(lock_);
    return id;
}

IOReturn XringMaliCsf::newUserClient(task_t owningTask, void *securityID, UInt32 type,
                                     OSDictionary *properties, IOUserClient **handler)
{
    if (handler) *handler = nullptr;
    if (shuttingDown_) return kIOReturnNotReady;

    auto *cli = new AGXDeviceUserClient;
    if (!cli) return kIOReturnNoMemory;
    cli->setMaliProvider(this);
    if (!cli->initWithTask(owningTask, securityID, type, properties)) {
        cli->release();
        return kIOReturnNoResources;
    }
    if (!cli->attach(this) || !cli->start(this)) {
        cli->detach(this);
        cli->release();
        return kIOReturnNoResources;
    }
    __atomic_add_fetch(&xring_mali_clients, 1u, __ATOMIC_RELAXED);
    if (handler) *handler = cli;
    return kIOReturnSuccess;
}

IOReturn XringMaliCsf::queryDeviceInfo(XringMaliAbiDeviceInfo *out)
{
    if (!out) return kIOReturnBadArgument;
    IOLockLock(lock_);
    *out = devInfo_;
    IOLockUnlock(lock_);
    return kIOReturnSuccess;
}

IOReturn XringMaliCsf::getStatus(XringMaliAbiStatus *out)
{
    if (!out) return kIOReturnBadArgument;
    IOLockLock(lock_);
    out->submissions = totalSubmissions_;
    out->completions = totalCompletions_;
    out->faults      = totalFaults_;
    out->mcu_status  = (hwLive_ && hwReady_) ? maliGpu_.rd32(MALI_REG_MCU_STATUS) : 0u;
    out->hw_ready    = hwReady_ ? 1u : 0u;
    IOLockUnlock(lock_);
    return kIOReturnSuccess;
}

IOReturn XringMaliCsf::getTimestamp(XringMaliAbiTimestampReply *out)
{
    if (!out) return kIOReturnBadArgument;
    IOLockLock(lock_);
    if (hwLive_ && hwReady_) {
        out->timestamp = maliGpu_.rd64Coherent(MALI_REG_TIMESTAMP_LO);
        out->latest_flush = maliGpu_.rd32(MALI_REG_USER_LATEST_FLUSH);
    } else {
        out->timestamp = mach_absolute_time();
        out->latest_flush = 0u;
    }
    out->reserved = 0u;
    IOLockUnlock(lock_);
    return kIOReturnSuccess;
}

void XringMaliCsf::flushClientAsIfResident(uint64_t clientId, bool flushMem)
{
    if (clientId == 0ULL) return;
    IOLockLock(lock_);
    uint32_t hwAs = 0u;
    if (hwLive_ && hwReady_ && xring_mali_lru_find(&asLru_, clientId, &hwAs) == XRING_MALI_OK) {
        if (violin_mali_as_flush_blocked_by_fault_v26b(
                hwAs, __atomic_load_n(&irqMmuFaultMask_, __ATOMIC_ACQUIRE),
                maliGpu_.rd32(MALI_REG_MMU_IRQ_RAWSTAT))) {
            __atomic_fetch_add(&xring_mali_v26b_replay_guards, 1ULL, __ATOMIC_RELAXED);
            unblockAnyFaultedAsLocked();
            IOLockUnlock(lock_);
            return;
        }
        (void)maliFlushAsLocked(hwAs, flushMem);
    }
    IOLockUnlock(lock_);
}

void XringMaliCsf::flushClientAsOnMapIfResident(uint64_t clientId, const ViolinMaliDirtyPtTracker *dirtyPt,
                                                uint64_t gpuVa, uint64_t size)
{
    if (clientId == 0ULL) return;
    IOLockLock(lock_);
    uint32_t hwAs = 0u;
    if (hwLive_ && hwReady_ && xring_mali_lru_find(&asLru_, clientId, &hwAs) == XRING_MALI_OK) {
        if (violin_mali_as_flush_blocked_by_fault_v26b(
                hwAs, __atomic_load_n(&irqMmuFaultMask_, __ATOMIC_ACQUIRE),
                maliGpu_.rd32(MALI_REG_MMU_IRQ_RAWSTAT))) {
            __atomic_fetch_add(&xring_mali_v26b_replay_guards, 1ULL, __ATOMIC_RELAXED);
            unblockAnyFaultedAsLocked();
            IOLockUnlock(lock_);
            return;
        }
        const uint32_t knobPa = (&violin_knob_perf120_mali_pa_flush != nullptr)
            ? __atomic_load_n(&violin_knob_perf120_mali_pa_flush, __ATOMIC_ACQUIRE) : 1u;
        bool usedPa = false;
        if (violin_mali_pt_can_use_pa_flush(dirtyPt, knobPa, gpuVa, size)) {
            int rc = 0;
            for (uint32_t i = 0u; i < dirtyPt->count && rc == 0; ++i) {
                rc = maliFlushPaRangeL2Locked(dirtyPt->pas[i], XRING_MALI_PAGE_SIZE);
            }
            if (rc == 0) {
                rc = maliInvalidateAsRangeLocked(hwAs, violin_mali_as_lockaddr(gpuVa, size));
            }
            if (rc == 0) {
                usedPa = true;
                __atomic_fetch_add(&xring_mali_v25_pa_flushes, 1ULL, __ATOMIC_RELAXED);
            }
        }
        if (!usedPa) {
            __atomic_fetch_add(&xring_mali_v25_pa_fallbacks, 1ULL, __ATOMIC_RELAXED);
            (void)maliFlushAsLocked(hwAs, false);
        }
    }
    IOLockUnlock(lock_);
}

void XringMaliCsf::flushClientAsRangeIfResident(uint64_t clientId, bool flushMem, uint64_t gpuVa, uint64_t size)
{
    if (clientId == 0ULL) return;
    IOLockLock(lock_);
    uint32_t hwAs = 0u;
    if (hwLive_ && hwReady_ && xring_mali_lru_find(&asLru_, clientId, &hwAs) == XRING_MALI_OK) {
        if (violin_mali_as_flush_blocked_by_fault_v26b(
                hwAs, __atomic_load_n(&irqMmuFaultMask_, __ATOMIC_ACQUIRE),
                maliGpu_.rd32(MALI_REG_MMU_IRQ_RAWSTAT))) {
            __atomic_fetch_add(&xring_mali_v26b_replay_guards, 1ULL, __ATOMIC_RELAXED);
            unblockAnyFaultedAsLocked();
            IOLockUnlock(lock_);
            return;
        }
        (void)maliFlushAsRangeLocked(hwAs, flushMem, violin_mali_as_lockaddr(gpuVa, size));
    }
    IOLockUnlock(lock_);
}

void XringMaliCsf::flushClientAsOnUnmapIfResident(uint64_t clientId, const ViolinMaliDirtyPtTracker *dirtyPt,
                                                  uint64_t gpuVa, uint64_t size,
                                                  const ViolinMaliPhysRun *boRuns, uint32_t boRunCount,
                                                  uint64_t boRunBytes)
{
    if (clientId == 0ULL) return;
    IOLockLock(lock_);
    uint32_t hwAs = 0u;
    if (hwLive_ && hwReady_ && xring_mali_lru_find(&asLru_, clientId, &hwAs) == XRING_MALI_OK) {
        if (violin_mali_as_flush_blocked_by_fault_v26b(
                hwAs, __atomic_load_n(&irqMmuFaultMask_, __ATOMIC_ACQUIRE),
                maliGpu_.rd32(MALI_REG_MMU_IRQ_RAWSTAT))) {
            __atomic_fetch_add(&xring_mali_v26b_replay_guards, 1ULL, __ATOMIC_RELAXED);
            unblockAnyFaultedAsLocked();
            IOLockUnlock(lock_);
            return;
        }
        const uint32_t knobPa = (&violin_knob_perf120_mali_pa_flush != nullptr)
            ? __atomic_load_n(&violin_knob_perf120_mali_pa_flush, __ATOMIC_ACQUIRE) : 1u;
        const uint32_t knobV26 = (&violin_knob_perf120_v26_smooth != nullptr)
            ? __atomic_load_n(&violin_knob_perf120_v26_smooth, __ATOMIC_ACQUIRE) : 1u;
        const uint64_t lockAddr = violin_mali_as_lockaddr(gpuVa, size);
        bool usedPa = false;
        if (boRuns != nullptr &&
            violin_mali_unmap_can_use_pa_flush_v26(dirtyPt, knobPa, knobV26, gpuVa, size, boRunCount, boRunBytes)) {
            /* Match avalon_r49p1 Arch 13 mmu_flush_invalidate_teardown_pages:
             * 1. Lock targeted VA range
             * 2. PA-range L2 flush dirty PT pages (0x4308)
             * 3. PA-range L2+LSC flush unmapped BO physical runs (0x6308)
             * 4. Unlock targeted VA range (invalidates TLB) */
            maliGpu_.wr64(MALI_AS_LOCKADDR_LO(hwAs), lockAddr);
            maliGpu_.wr32(MALI_AS_COMMAND(hwAs), MALI_AS_CMD_LOCK);
            int rc = maliWaitAsIdleLocked(hwAs, false);
            for (uint32_t i = 0u; i < dirtyPt->count && rc == 0; ++i) {
                rc = maliFlushPaRangeL2Locked(dirtyPt->pas[i], XRING_MALI_PAGE_SIZE);
            }
            for (uint32_t r = 0u; r < boRunCount && rc == 0; ++r) {
                rc = maliFlushPaRangeL2LscLocked(boRuns[r].pa, boRuns[r].len);
            }
            maliGpu_.wr32(MALI_AS_COMMAND(hwAs), MALI_AS_CMD_UNLOCK);
            int rcUnlock = maliWaitAsIdleLocked(hwAs, false);
            if (rc == 0 && rcUnlock == 0) {
                usedPa = true;
                __atomic_fetch_add(&xring_mali_v26_unmap_pa_flushes, 1ULL, __ATOMIC_RELAXED);
            }
        }
        if (!usedPa) {
            __atomic_fetch_add(&xring_mali_v26_unmap_pa_fallbacks, 1ULL, __ATOMIC_RELAXED);
            (void)maliFlushAsRangeLocked(hwAs, true, lockAddr);
        }
    }
    IOLockUnlock(lock_);
}

void XringMaliCsf::detachGroup(MaliClientGroup *grp)
{
    if (!grp || !grp->active) return;
    IOLockLock(lock_);
    if (grp->resident && grp->hwCsgSlot < kHwUserCsgSlots) {
        evictCsgSlotLocked(grp->hwCsgSlot, true, true);
    }
    (void)xring_mali_lru_release(&csgLru_, grp->groupId, 1, nullptr);
    IOLockUnlock(lock_);
}

void XringMaliCsf::detachClientResources(uint64_t clientId)
{
    if (clientId == 0ULL) return;
    IOLockLock(lock_);
    for (uint32_t s = 0; s < kHwUserCsgSlots; ++s) {
        if (csgBind_[s].group && csgBind_[s].clientId == clientId) {
            uint64_t gid = csgBind_[s].groupId;
            evictCsgSlotLocked(s, true, true);
            (void)xring_mali_lru_release(&csgLru_, gid, 1, nullptr);
        }
    }
    uint32_t hwAs = 0u;
    if (xring_mali_lru_release(&asLru_, clientId, 1, &hwAs) == XRING_MALI_OK) {
        if (hwLive_ && hwReady_ && hwAs >= 1u && hwAs <= 7u) {
            (void)maliDisableAsLocked(hwAs);
            clearAndUnmaskFaultAsLocked(hwAs);
        }
        if (hwAs < 8u) asBind_[hwAs] = AsBinding{};
    }
    IOLockUnlock(lock_);
}

IOReturn XringMaliCsf::submitGroup(uint64_t clientId, uint64_t pgdPa, MaliClientGroup *grp,
                                   const XringMaliAbiGroupSubmit *req,
                                   IOMemoryDescriptor *streamDesc, uint64_t streamBoOff,
                                   XringMaliAbiGroupSubmitReply *rep)
{
    if (!grp || !grp->active || !req || !rep) { if (streamDesc) streamDesc->release(); return kIOReturnBadArgument; }
    if (req->subqueue_idx >= grp->subqueueCount) { if (streamDesc) streamDesc->release(); return kIOReturnBadArgument; }
    if ((req->stream_size & 7u) != 0u) { if (streamDesc) streamDesc->release(); return kIOReturnBadArgument; }
    if ((req->flags & ~XRING_MALI_SUBMIT_FLAGS_MASK) != 0u) { if (streamDesc) streamDesc->release(); return kIOReturnUnsupported; }
    if (grp->groupState & XRING_MALI_GROUP_STATE_FATAL_FAULT) { if (streamDesc) streamDesc->release(); return kIOReturnIOError; }

    uint64_t t0 = nowUs();
    IOLockLock(lock_);
    if (shuttingDown_) {
        IOLockUnlock(lock_);
        if (streamDesc) streamDesc->release();
        return kIOReturnNotReady;
    }

    IOReturn rc = ensureGroupResidentLocked(clientId, pgdPa, grp);
    if (rc != kIOReturnSuccess) {
        IOLockUnlock(lock_);
        if (streamDesc) streamDesc->release();
        return rc;
    }

    MaliSubqueueState &sq = grp->subq[req->subqueue_idx];
    uint64_t nextFence = sq.lastSubmittedFence + 1ULL;
    uint64_t fenceAddr = grp->fenceGpuVa + static_cast<uint64_t>(req->subqueue_idx) * XRING_MALI_FENCE_SLOT_BYTES;
    uint64_t pkt[XRING_MALI_SUBMIT_PKT_QWORDS]{};
    /* Always pass flush_id=0 (unconditional pre-call L2/LSC/RO clean+invalidate) on COHERENCY_NONE
     * so a sibling subqueue's post-call FLUSH_CACHE2 incrementing LATEST_FLUSH never causes a batched
     * subqueue to skip invalidating stale GPU cache lines over WC CPU-written descriptors/CS. */
    if (xring_mali_cs_encode_submit_packet(
            pkt, devInfo_.cs_reg_count, req->stream_addr, req->stream_size,
            0u, fenceAddr, nextFence) != XRING_MALI_OK) {
        IOLockUnlock(lock_);
        if (streamDesc) streamDesc->release();
        return kIOReturnBadArgument;
    }

    sq.lastSubmittedFence = nextFence;
    sq.lastStreamAddr = req->stream_addr;
    sq.lastStreamSize = req->stream_size;
    IOMemoryDescriptor *oldStreamDesc = sq.lastStreamDesc;
    sq.lastStreamDesc = streamDesc;
    sq.lastStreamBoOff = streamBoOff;
    totalSubmissions_++;
    xring_mali_submits = static_cast<uint32_t>(totalSubmissions_);
    if (grp->isBackboardd) __atomic_fetch_add(&xring_mali_v26_bb_prio_subs, 1ULL, __ATOMIC_RELAXED);
    else                   __atomic_fetch_add(&xring_mali_v26_app_prio_subs, 1ULL, __ATOMIC_RELAXED);

    if (!hwLive_ || !hwReady_) {
        reinterpret_cast<volatile uint64_t *>(grp->fenceBuf.cpu)[req->subqueue_idx * XRING_MALI_FENCE_SLOT_QWORDS] = nextFence;
        dsbOshSt();
        totalCompletions_++;
        rep->fence = nextFence;
        rep->exec_us = nowUs() - t0;
        IOLockUnlock(lock_);
        if (oldStreamDesc) oldStreamDesc->release();
        return kIOReturnSuccess;
    }

    /* Wait if ring buffer is nearly full (leaves at least 1 slot headroom) */
    volatile uint32_t *uIn  = reinterpret_cast<volatile uint32_t *>(sq.userIn.cpu);
    volatile uint32_t *uOut = reinterpret_cast<volatile uint32_t *>(sq.userOut.cpu);
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        dmbOsh();
        uint64_t ext = static_cast<uint64_t>(uOut[MALI_CS_USER_EXTRACT_LO / 4u]) |
                       (static_cast<uint64_t>(uOut[MALI_CS_USER_EXTRACT_HI / 4u]) << 32);
        if ((sq.insertOff - ext) + XRING_MALI_SUBMIT_PKT_BYTES < grp->ringBytes) break;
        if (spin == 5000u || (spin > 0u && (spin % 20000u) == 0u)) {
            checkGroupFaultsLocked(grp, true);
            if (grp->groupState & XRING_MALI_GROUP_STATE_FATAL_FAULT) {
                IOLockUnlock(lock_);
                if (oldStreamDesc) oldStreamDesc->release();
                return kIOReturnIOError;
            }
        }
        IODelay(1u);
    }

    uint64_t ringOff = sq.insertOff & (static_cast<uint64_t>(grp->ringBytes) - 1ULL);
    memcpy(sq.ringBuf.cpu + ringOff, pkt, XRING_MALI_SUBMIT_PKT_BYTES);
    dsbOshSt();

    sq.insertOff += XRING_MALI_SUBMIT_PKT_BYTES;
    uIn[MALI_CS_USER_INSERT_LO / 4u] = static_cast<uint32_t>(sq.insertOff & 0xFFFFFFFFULL);
    uIn[MALI_CS_USER_INSERT_HI / 4u] = static_cast<uint32_t>(sq.insertOff >> 32);
    dmbOsh();

    uint32_t dbNr = csgSubqueueDoorbell(grp->hwCsgSlot, req->subqueue_idx);
    maliGpu_.wr32(MALI_REG_DOORBELL(dbNr), 1u);
    IOLockUnlock(lock_);
    if (oldStreamDesc) oldStreamDesc->release();

    if (req->flags & XRING_MALI_SUBMIT_FLAG_WAIT_SYNC) {
        XringMaliAbiGroupWaitReply wrep{};
        rc = waitGroup(grp, req->subqueue_idx, nextFence, 2000000000ULL, &wrep);
    }
    uint64_t dt = nowUs() - t0;
    xring_mali_exec_us = dt;
    rep->fence = nextFence;
    rep->exec_us = dt;
    return rc;
}


static uint32_t maliTpcMmioRd(void *ctx, uint32_t off)
{
    auto *win = static_cast<MaliMmioWindow *>(ctx);
    return (win && off < XRING_GPU_XCTRL_NS_SAFE_LIMIT) ? win->rd32(off) : 0u;
}

static void maliTpcMmioWr(void *ctx, uint32_t off, uint32_t val)
{
    auto *win = static_cast<MaliMmioWindow *>(ctx);
    if (win && off < XRING_GPU_XCTRL_NS_SAFE_LIMIT) {
        win->wr32(off, val);
    }
}

static void maliTpcMmioBar(void *)
{
    dmbOsh();
}

void XringMaliCsf::configureGpuTpcLocked()
{
    uint32_t tpcArg = 1u;
    uint32_t arwArg = 0u;
    (void)PE_parse_boot_argn("xring-mali-tpc", &tpcArg, sizeof(tpcArg));
    (void)PE_parse_boot_argn("xring-mali-tpc-arw", &arwArg, sizeof(arwArg));
    if (tpcArg == 0u || !gpuCtrl_.base) {
        kprintf("[XRING_MALI_TPC] skipped (xring-mali-tpc=%u mapped=%u)\n",
                tpcArg, gpuCtrl_.base ? 1u : 0u);
        return;
    }
    XringMaliTpcMmio io = { &gpuCtrl_, &maliTpcMmioRd, &maliTpcMmioWr, &maliTpcMmioBar };
    XringMaliTpcSnapshot snap = {};
    const bool ok = xring_mali_tpc_apply(&io, arwArg, &snap);
    __atomic_store_n(&xring_mali_tpc_applied, ok ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&xring_mali_tpc_cfg0, snap.post_cfg0, __ATOMIC_RELEASE);
    kprintf("[XRING_MALI_TPC] %s ports=%u cfg0=(0x%08x->0x%08x) cfg1=0x%x cfg2=0x%x cfg3=0x%x dyn=(0x%x,0x%x)\n",
            ok ? "READY" : "VERIFY_FAIL", snap.ports_programmed,
            snap.pre_cfg0, snap.post_cfg0, snap.post_cfg1, snap.post_cfg2, snap.post_cfg3,
            snap.post_dyn6, snap.post_dyn7);
}

void XringMaliCsf::attachMaliIrqsLocked()
{
    uint32_t irqArg = 1u;
    (void)PE_parse_boot_argn("violin-mali-irq", &irqArg, sizeof(irqArg));
    if (irqArg == 0u || !hwLive_ || !hwReady_ || !sharedCpu_ || !irqLock_) {
        kprintf("[XRING_MALI_IRQ] poll-only mode (violin-mali-irq=%u hw=%u)\n", irqArg, hwLive_ ? 1u : 0u);
        return;
    }

    uint64_t win50msTicks = 0ULL;
    nanoseconds_to_absolutetime(50000000ULL, &win50msTicks);
    xring_mali_irq_init(&irqState_, win50msTicks);

    /* Pre-cache CSG shared interface offsets so JOB ISR does zero parsing in IRQ context */
    irqGroupCount_ = (glbInfo_.group_num < XRING_MALI_HW_CSG_COUNT) ? glbInfo_.group_num : XRING_MALI_HW_CSG_COUNT;
    for (uint32_t g = 0u; g < XRING_MALI_HW_CSG_COUNT; ++g) {
        irqCsgValid_[g] = false;
        if (g < irqGroupCount_ &&
            xring_mali_csg_parse_info(sharedCpu_, sharedVa_, sharedSize_, &glbInfo_, g, &irqCsgInfo_[g]) == XRING_MALI_OK) {
            irqCsgValid_[g] = true;
        }
    }

    /* Mask all 3 GPU IRQ lines and clear stale status BEFORE attaching level-high SPIs */
    maliGpu_.wr32(MALI_REG_JOB_IRQ_MASK, 0u);
    maliGpu_.wr32(MALI_REG_MMU_IRQ_MASK, 0u);
    maliGpu_.wr32(MALI_REG_GPU_IRQ_MASK, 0u);
    maliGpu_.wr32(MALI_REG_JOB_IRQ_CLEAR, 0xFFFFFFFFu);
    maliGpu_.wr32(MALI_REG_MMU_IRQ_CLEAR, 0xFFFFFFFFu);
    maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, XRING_MALI_GPU_IRQ_SAFE_MASK);
    dmbOsh();

    uint32_t rdJ = 0u, rdM = 0u, rdG = 0u;
    uint64_t rtrJ = 0ULL, rtrM = 0ULL, rtrG = 0ULL;
    IOReturn rcJ = kIOReturnSuccess, rcM = kIOReturnSuccess, rcG = kIOReturnSuccess;
    if (!irqHandlersAttached_) {
        rcJ = armcpu_spi_attach(XRING_MALI_INTID_JOB, false, &XringMaliCsf::maliJobIsr, this, &rdJ, &rtrJ);
        rcM = armcpu_spi_attach(XRING_MALI_INTID_MMU, false, &XringMaliCsf::maliMmuIsr, this, &rdM, &rtrM);
        rcG = armcpu_spi_attach(XRING_MALI_INTID_GPU, false, &XringMaliCsf::maliGpuIsr, this, &rdG, &rtrG);
        if (rcJ == kIOReturnSuccess && rcM == kIOReturnSuccess && rcG == kIOReturnSuccess) {
            irqHandlersAttached_ = true;
        }
    }
    if (irqHandlersAttached_) {
        IOInterruptState istate = IOSimpleLockLockDisableInterrupt(irqLock_);
        maliGpu_.wr32(MALI_REG_JOB_IRQ_MASK, 0xFFFFFFFFu);
        maliGpu_.wr32(MALI_REG_MMU_IRQ_MASK, XRING_MALI_MMU_IRQ_FAULT_MASK); /* PRJ-066 */
        maliGpu_.wr32(MALI_REG_GPU_IRQ_MASK, XRING_MALI_GPU_IRQ_SAFE_MASK);  /* PRJ-064: never bit 18 */
        __atomic_store_n(&irqActive_, true, __ATOMIC_RELEASE);
        IOSimpleLockUnlockEnableInterrupt(irqLock_, istate);
        (void)armcpu_spi_mask(XRING_MALI_INTID_JOB, false);
        (void)armcpu_spi_mask(XRING_MALI_INTID_MMU, false);
        (void)armcpu_spi_mask(XRING_MALI_INTID_GPU, false);
        __atomic_store_n(&xring_mali_irq_attached, 1u, __ATOMIC_RELEASE);
        kprintf("[XRING_MALI_IRQ] ATTACHED INTID 470/471/472 rd=(0x%x,0x%x,0x%x) csg=%u\n",
                rdJ, rdM, rdG, irqGroupCount_);
    } else {
        (void)armcpu_spi_mask(XRING_MALI_INTID_JOB, true);
        (void)armcpu_spi_mask(XRING_MALI_INTID_MMU, true);
        (void)armcpu_spi_mask(XRING_MALI_INTID_GPU, true);
        maliGpu_.wr32(MALI_REG_JOB_IRQ_MASK, 0xFFFFFFFFu);
        maliGpu_.wr32(MALI_REG_MMU_IRQ_MASK, XRING_MALI_MMU_IRQ_FAULT_MASK);
        maliGpu_.wr32(MALI_REG_GPU_IRQ_MASK, XRING_MALI_GPU_IRQ_SAFE_MASK);
        kprintf("[XRING_MALI_IRQ] attach failed rc=(0x%x,0x%x,0x%x) -> poll fallback\n",
                static_cast<unsigned>(rcJ), static_cast<unsigned>(rcM), static_cast<unsigned>(rcG));
    }
}

void XringMaliCsf::detachMaliIrqsLocked()
{
    if (!irqLock_) return;
    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(irqLock_);
    const bool wasActive = __atomic_exchange_n(&irqActive_, false, __ATOMIC_ACQ_REL);
    if (hwLive_ && maliGpu_.base) {
        maliGpu_.wr32(MALI_REG_JOB_IRQ_MASK, 0u);
        maliGpu_.wr32(MALI_REG_MMU_IRQ_MASK, 0u);
        maliGpu_.wr32(MALI_REG_GPU_IRQ_MASK, 0u);
    }
    IOSimpleLockUnlockEnableInterrupt(irqLock_, istate);
    if (wasActive) {
        (void)armcpu_spi_mask(XRING_MALI_INTID_JOB, true);
        (void)armcpu_spi_mask(XRING_MALI_INTID_MMU, true);
        (void)armcpu_spi_mask(XRING_MALI_INTID_GPU, true);
        __atomic_store_n(&xring_mali_irq_attached, 0u, __ATOMIC_RELEASE);
        __asm__ volatile("sev" ::: "memory");
        thread_wakeup(static_cast<event_t>(&irqWaitEvent_));
    }
}

void XringMaliCsf::tripIrqStormLocked()
{
    maliGpu_.wr32(MALI_REG_JOB_IRQ_MASK, 0u);
    maliGpu_.wr32(MALI_REG_MMU_IRQ_MASK, 0u);
    maliGpu_.wr32(MALI_REG_GPU_IRQ_MASK, 0u);
    __atomic_store_n(&irqActive_, false, __ATOMIC_RELEASE);
}

void XringMaliCsf::maliJobIsr(void *ctx)
{
    auto *self = static_cast<XringMaliCsf *>(ctx);
    if (!self || !self->irqLock_ || !self->maliGpu_.base) return;
    const uint64_t nowTicks = mach_absolute_time();

    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(self->irqLock_);
    if (!__atomic_load_n(&self->irqActive_, __ATOMIC_RELAXED)) {
        IOSimpleLockUnlockEnableInterrupt(self->irqLock_, istate);
        return;
    }
    const uint32_t st = self->maliGpu_.rd32(MALI_REG_JOB_IRQ_STATUS);
    uint32_t clr = 0u, scanMask = 0u;
    bool glbEvt = false, storm = false;
    xring_mali_irq_process_job(&self->irqState_, st, self->irqGroupCount_, nowTicks,
                               &clr, &scanMask, &glbEvt, &storm);
    if (clr != 0u) {
        /* Strict avalon_r49p1 ordering: JOB_IRQ_CLEAR + dmb osh BEFORE reading CSG shared memory */
        self->maliGpu_.wr32(MALI_REG_JOB_IRQ_CLEAR, clr);
        dmbOsh();
    }
    bool shouldWake = glbEvt || (scanMask != 0u);
    if (storm) {
        self->tripIrqStormLocked();
    } else if (scanMask != 0u && self->sharedCpu_) {
        for (uint32_t g = 0u; g < self->irqGroupCount_ && g < XRING_MALI_HW_CSG_COUNT; ++g) {
            if ((scanMask & (1u << g)) == 0u || !self->irqCsgValid_[g]) continue;
            volatile uint32_t *csgIn  = reinterpret_cast<volatile uint32_t *>(self->sharedCpu_ + self->irqCsgInfo_[g].input_offset);
            volatile uint32_t *csgOut = reinterpret_cast<volatile uint32_t *>(self->sharedCpu_ + self->irqCsgInfo_[g].output_offset);
            const uint32_t csgReq = csgIn[MALI_CSG_IN_REQ / 4u];
            const uint32_t csgAck = csgOut[MALI_CSG_OUT_ACK / 4u];
            const uint32_t irqReq = csgOut[MALI_CSG_OUT_IRQ_REQ / 4u];
            const uint32_t irqAck = csgIn[MALI_CSG_IN_IRQ_ACK / 4u];
            uint32_t nextReq = csgReq, nextIack = irqAck;
            bool csgWake = false;
            xring_mali_csg_ack_events(&self->irqState_, csgReq, csgAck, irqReq, irqAck,
                                      &nextReq, &nextIack, &csgWake);
            if (nextIack != irqAck) {
                csgIn[MALI_CSG_IN_IRQ_ACK / 4u] = nextIack;
            }
            if (nextReq != csgReq) {
                csgIn[MALI_CSG_IN_REQ / 4u] = nextReq;
            }
            if (csgWake) shouldWake = true;
        }
        dmbOsh();
    }
    if (shouldWake) {
        self->irqState_.wake_signals++;
        __atomic_add_fetch(&self->irqSyncSeq_, 1ULL, __ATOMIC_RELEASE);
    }
    const uint64_t jCnt = self->irqState_.job_irqs;
    const uint64_t wCnt = self->irqState_.wake_signals;
    const uint32_t sCnt = self->irqState_.storm_fallbacks;
    IOSimpleLockUnlockEnableInterrupt(self->irqLock_, istate);

    __atomic_store_n(&xring_mali_job_irq_count, jCnt, __ATOMIC_RELAXED);
    __atomic_store_n(&xring_mali_irq_wakes, wCnt, __ATOMIC_RELAXED);
    if (storm) {
        __atomic_store_n(&xring_mali_irq_storm_trips, sCnt, __ATOMIC_RELAXED);
        __atomic_store_n(&xring_mali_irq_attached, 0u, __ATOMIC_RELAXED);
        (void)armcpu_spi_mask(XRING_MALI_INTID_JOB, true);
        (void)armcpu_spi_mask(XRING_MALI_INTID_MMU, true);
        (void)armcpu_spi_mask(XRING_MALI_INTID_GPU, true);
    }
    if (shouldWake || storm) {
        __asm__ volatile("sev" ::: "memory");
        thread_wakeup(static_cast<event_t>(&self->irqWaitEvent_));
    }
}

void XringMaliCsf::maliMmuIsr(void *ctx)
{
    auto *self = static_cast<XringMaliCsf *>(ctx);
    if (!self || !self->irqLock_ || !self->maliGpu_.base) return;
    const uint64_t nowTicks = mach_absolute_time();

    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(self->irqLock_);
    if (!__atomic_load_n(&self->irqActive_, __ATOMIC_RELAXED)) {
        IOSimpleLockUnlockEnableInterrupt(self->irqLock_, istate);
        return;
    }
    const uint32_t st = self->maliGpu_.rd32(MALI_REG_MMU_IRQ_STATUS);
    uint32_t unusedClr = 0u, unusedFaultAs = 0u;
    bool storm = false;
    /* Keep XringMaliIrqCore storm/telemetry accounting intact; IGNORE unusedClr! */
    xring_mali_irq_process_mmu(&self->irqState_, st, nowTicks, &unusedClr, &unusedFaultAs, &storm);

    /* Wave 3.0e P1 (Defect B1, avalon_r49p1/mmu/backend/mali_kbase_mmu_csf.c:421-494):
     * MASK active faulting AS bits out of MMU_IRQ_MASK and snapshot FAULTSTATUS/ADDRESS/EXTRA;
     * NEVER clear [7:0] in MMU_IRQ_CLEAR inside ISR! Clear ONLY non-fault bits [31:16]. */
    ViolinMaliMmuIsrPlan plan{};
    violin_mali_mmu_isr_plan_v26b(st, &plan);
    if (plan.mask_off_bits != 0u) {
        uint32_t curMask = self->maliGpu_.rd32(MALI_REG_MMU_IRQ_MASK);
        self->maliGpu_.wr32(MALI_REG_MMU_IRQ_MASK, curMask & ~plan.mask_off_bits);
        for (uint32_t as = 0u; as < 8u; ++as) {
            if ((plan.mask_off_bits & (1u << as)) == 0u) continue;
            self->irqFaultSnap_[as].fault_status = self->maliGpu_.rd32(MALI_AS_FAULTSTATUS(as));
            self->irqFaultSnap_[as].fault_addr   = self->maliGpu_.rd64(MALI_AS_FAULTADDRESS_LO(as));
            self->irqFaultSnap_[as].fault_extra  = self->maliGpu_.rd64(MALI_AS_FAULTEXTRA_LO(as));
            self->irqFaultSnap_[as].mmu_raw      = st;
            self->irqFaultSnap_[as].valid        = 1u;
        }
    }
    if (plan.clear_now != 0u) {
        self->maliGpu_.wr32(MALI_REG_MMU_IRQ_CLEAR, plan.clear_now);
    }
    if (storm) {
        self->tripIrqStormLocked();
    }
    if (plan.fault_as_bits != 0u) {
        __atomic_fetch_or(&self->irqMmuFaultMask_, plan.fault_as_bits, __ATOMIC_RELEASE);
        __atomic_add_fetch(&self->irqSyncSeq_, 1ULL, __ATOMIC_RELEASE);
    }
    const uint64_t mCnt = self->irqState_.mmu_irqs;
    const uint32_t sCnt = self->irqState_.storm_fallbacks;
    IOSimpleLockUnlockEnableInterrupt(self->irqLock_, istate);

    __atomic_store_n(&xring_mali_mmu_irq_count, mCnt, __ATOMIC_RELAXED);
    if (storm) {
        __atomic_store_n(&xring_mali_irq_storm_trips, sCnt, __ATOMIC_RELAXED);
        __atomic_store_n(&xring_mali_irq_attached, 0u, __ATOMIC_RELAXED);
        (void)armcpu_spi_mask(XRING_MALI_INTID_JOB, true);
        (void)armcpu_spi_mask(XRING_MALI_INTID_MMU, true);
        (void)armcpu_spi_mask(XRING_MALI_INTID_GPU, true);
    }
    if (plan.wake_waiters || storm) {
        __asm__ volatile("sev" ::: "memory");
        thread_wakeup(static_cast<event_t>(&self->irqWaitEvent_));
    }
}

void XringMaliCsf::maliGpuIsr(void *ctx)
{
    auto *self = static_cast<XringMaliCsf *>(ctx);
    if (!self || !self->irqLock_ || !self->maliGpu_.base) return;
    const uint64_t nowTicks = mach_absolute_time();

    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(self->irqLock_);
    if (!__atomic_load_n(&self->irqActive_, __ATOMIC_RELAXED)) {
        IOSimpleLockUnlockEnableInterrupt(self->irqLock_, istate);
        return;
    }
    const uint32_t st = self->maliGpu_.rd32(MALI_REG_GPU_IRQ_STATUS);
    uint32_t clr = 0u;
    bool storm = false;
    xring_mali_irq_process_gpu(&self->irqState_, st, nowTicks, &clr, &storm);
    if (clr != 0u) {
        self->maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, clr);
    }
    if (storm) {
        self->tripIrqStormLocked();
    }
    const uint64_t gCnt = self->irqState_.gpu_irqs;
    const uint32_t sCnt = self->irqState_.storm_fallbacks;
    IOSimpleLockUnlockEnableInterrupt(self->irqLock_, istate);

    __atomic_store_n(&xring_mali_gpu_irq_count, gCnt, __ATOMIC_RELAXED);
    if (storm) {
        __atomic_store_n(&xring_mali_irq_storm_trips, sCnt, __ATOMIC_RELAXED);
        __atomic_store_n(&xring_mali_irq_attached, 0u, __ATOMIC_RELAXED);
        (void)armcpu_spi_mask(XRING_MALI_INTID_JOB, true);
        (void)armcpu_spi_mask(XRING_MALI_INTID_MMU, true);
        (void)armcpu_spi_mask(XRING_MALI_INTID_GPU, true);
    }
}

struct MaliBusyTimeScope {
    uint64_t startUs;
    explicit MaliBusyTimeScope(uint64_t s) : startUs(s)
    {
        if (__atomic_fetch_add(&xring_mali_inflight_count, 1u, __ATOMIC_ACQ_REL) == 0u) {
            __atomic_store_n(&xring_mali_inflight_start_us, s, __ATOMIC_RELEASE);
        }
    }
    ~MaliBusyTimeScope()
    {
        const uint64_t cur = nowUs();
        uint64_t dt = (cur >= startUs) ? (cur - startUs) : 0ULL;
        if (dt > 2000000ULL) dt = 2000000ULL;
        __atomic_fetch_add(&xring_mali_busy_us_total, dt, __ATOMIC_RELAXED);
        if (__atomic_sub_fetch(&xring_mali_inflight_count, 1u, __ATOMIC_ACQ_REL) == 0u) {
            __atomic_store_n(&xring_mali_inflight_start_us, 0ULL, __ATOMIC_RELEASE);
        }
    }
};

/* Wait OUTSIDE provider_->lock_ so concurrent Metal clients never stall behind a single GPU job */
IOReturn XringMaliCsf::waitGroup(MaliClientGroup *grp, uint32_t subqIdx, uint64_t fence,
                                 uint64_t timeoutNs, XringMaliAbiGroupWaitReply *rep)
{
    if (!grp || !grp->active || subqIdx >= grp->subqueueCount || !rep) return kIOReturnBadArgument;

    uint64_t completed = grp->readCompletedFence(subqIdx);
    if (completed >= fence) {
        rep->completed_fence = completed;
        rep->group_state = grp->groupState;
        rep->reserved = 0u;
        return (grp->groupState & XRING_MALI_GROUP_STATE_FATAL_FAULT) ? kIOReturnIOError : kIOReturnSuccess;
    }

    uint64_t startUs = nowUs();
    MaliBusyTimeScope busyScope(startUs);
    uint64_t timeoutUs = timeoutNs / 1000ULL;
    uint32_t polls = 0u;
    const uint32_t startResetEpoch = __atomic_load_n(&gpuResetEpoch_, __ATOMIC_ACQUIRE);

    while (!shuttingDown_) {
        completed = grp->readCompletedFence(subqIdx);
        if (completed >= fence) {
            __atomic_add_fetch(&totalCompletions_, 1ULL, __ATOMIC_RELAXED);
            if (hwLive_ && hwReady_ && ((maliGpu_.rd32(MALI_REG_MMU_IRQ_RAWSTAT) & 0x000000FEu) != 0u)) {
                IOLockLock(lock_);
                checkGroupFaultsLocked(grp);
                IOLockUnlock(lock_);
            }
            rep->completed_fence = completed;
            rep->group_state = grp->groupState;
            rep->reserved = 0u;
            return (grp->groupState & XRING_MALI_GROUP_STATE_FATAL_FAULT) ? kIOReturnIOError : kIOReturnSuccess;
        }
        if (__atomic_load_n(&gpuResetEpoch_, __ATOMIC_ACQUIRE) != startResetEpoch) {
            rep->completed_fence = completed;
            rep->group_state = grp->groupState;
            rep->reserved = 0u;
            return kIOReturnAborted;
        }
        if (nowUs() - startUs >= timeoutUs) break;

        /* Plan C Module 2: Hybrid wait — <= 60 us spin for micro-submits, then IRQ-woken
         * thread_block on INTID 470 (4 ms safety slice); seamless fallback to 250 us poll. */
        const bool irqOn = __atomic_load_n(&irqActive_, __ATOMIC_ACQUIRE);
        const uint64_t elapsedUs = nowUs() - startUs;
        const xring_mali_wait_mode_t wmode = xring_mali_select_wait_mode(irqOn, elapsedUs);
        if (wmode == XRING_MALI_WAIT_SPIN) {
            IODelay(2u);
        } else if (wmode == XRING_MALI_WAIT_BLOCK) {
            const uint64_t seqBefore = __atomic_load_n(&irqSyncSeq_, __ATOMIC_ACQUIRE);
            uint64_t remUs = (timeoutUs > elapsedUs) ? (timeoutUs - elapsedUs) : 0ULL;
            uint64_t sliceUs = (remUs < (XRING_MALI_IRQ_SLICE_MS * 1000ULL)) ? remUs : (XRING_MALI_IRQ_SLICE_MS * 1000ULL);
            if (sliceUs < 50ULL) sliceUs = 50ULL;
            uint64_t dl = 0ULL;
            clock_interval_to_deadline(static_cast<uint32_t>(sliceUs), kMicrosecondScale, &dl);
            (void)assert_wait_deadline(static_cast<event_t>(&irqWaitEvent_), THREAD_UNINT, dl);
            const bool already = (grp->readCompletedFence(subqIdx) >= fence) ||
                                 (__atomic_load_n(&irqSyncSeq_, __ATOMIC_ACQUIRE) != seqBefore) ||
                                 (__atomic_load_n(&gpuResetEpoch_, __ATOMIC_ACQUIRE) != startResetEpoch) ||
                                 shuttingDown_;
            if (already) {
                clear_wait(current_thread(), THREAD_AWAKENED);
            } else {
                (void)thread_block(THREAD_CONTINUE_NULL);
            }
            const uint32_t mmuFltPeek = __atomic_load_n(&irqMmuFaultMask_, __ATOMIC_ACQUIRE);
            const bool doneNow = (grp->readCompletedFence(subqIdx) >= fence);
            const uint32_t knobV26 = (&violin_knob_perf120_v26_smooth != nullptr)
                ? __atomic_load_n(&violin_knob_perf120_v26_smooth, __ATOMIC_ACQUIRE) : 1u;
            if (violin_mali_wait_should_check_faults_v26(doneNow, mmuFltPeek, polls, knobV26)) {
                /* Wave 3.0e P2 (Defect B1): NEVER discard irqMmuFaultMask_ here!
                 * unblockAnyFaultedAsLocked() + checkGroupFaultsLocked() clear bits individually
                 * ONLY AFTER maliDisableAsLocked() + CSG terminate finish. */
                IOLockLock(lock_);
                if (mmuFltPeek != 0u) {
                    unblockAnyFaultedAsLocked();
                }
                if (grp->resident) {
                    checkGroupFaultsLocked(grp, true);
                }
                bool fatal = (grp->groupState & XRING_MALI_GROUP_STATE_FATAL_FAULT) != 0u;
                IOLockUnlock(lock_);
                if (fatal) {
                    rep->completed_fence = grp->readCompletedFence(subqIdx);
                    rep->group_state = grp->groupState;
                    rep->reserved = 0u;
                    return kIOReturnIOError;
                }
            }
        } else {
            xring_mali_wait_sleep_us(250u);
            if ((polls % 40u) == 0u) {
                IOLockLock(lock_);
                unblockAnyFaultedAsLocked();
                if (grp->resident) {
                    checkGroupFaultsLocked(grp, true);
                }
                bool fatal = (grp->groupState & XRING_MALI_GROUP_STATE_FATAL_FAULT) != 0u;
                IOLockUnlock(lock_);
                if (fatal) {
                    rep->completed_fence = grp->readCompletedFence(subqIdx);
                    rep->group_state = grp->groupState;
                    rep->reserved = 0u;
                    return kIOReturnIOError;
                }
            }
        }
        ++polls;
    }

    IOLockLock(lock_);
    unblockAnyFaultedAsLocked();
    if (grp->resident) {
        checkGroupFaultsLocked(grp, true);
    }
    if (timeoutUs >= 500000ULL) {
        grp->groupState |= XRING_MALI_GROUP_STATE_TIMEDOUT;
        if (hwLive_ && hwReady_) {
            uint32_t mcuSt  = maliGpu_.rd32(MALI_REG_MCU_STATUS);
            uint32_t as0Flt = maliGpu_.rd32(MALI_AS_FAULTSTATUS(0));
            uint32_t gFlt   = maliGpu_.rd32(MALI_REG_GPU_FAULTSTATUS);
            uint32_t asFlt  = (grp->resident && grp->hwAsNr >= 1u && grp->hwAsNr <= 7u)
                                  ? maliGpu_.rd32(MALI_AS_FAULTSTATUS(grp->hwAsNr))
                                  : 0u;
            uint64_t asAddr = (asFlt != 0u && grp->resident && grp->hwAsNr >= 1u && grp->hwAsNr <= 7u)
                                  ? maliGpu_.rd64(MALI_AS_FAULTADDRESS_LO(grp->hwAsNr))
                                  : 0ULL;
            uint64_t asExtra = (asFlt != 0u && grp->resident && grp->hwAsNr >= 1u && grp->hwAsNr <= 7u)
                                  ? maliGpu_.rd64(MALI_AS_FAULTEXTRA_LO(grp->hwAsNr))
                                  : 0ULL;
            const uint32_t latchedMask = __atomic_load_n(&irqMmuFaultMask_, __ATOMIC_ACQUIRE);
            const uint32_t mmuRawTm = maliGpu_.rd32(MALI_REG_MMU_IRQ_RAWSTAT);
            const uint32_t effTmMask = violin_mali_effective_fault_mask_v26b(latchedMask, mmuRawTm);
            /* Wave 3.0e Fix #1 (#272): MALI_AS_FAULTSTATUS(as) stays hardware-latched across
             * UNMAPPED/UNLOCK/MMU_IRQ_CLEAR until full GPU reset. Keep raw asFlt/as0Flt ONLY
             * for diagnostic logging; gate ALL recovery decisions strictly on effTmMask! */
            const uint32_t activeAs0Flt = violin_mali_active_as_fault_status_v26b(0u, as0Flt, effTmMask);
            const uint32_t activeAsFlt = (grp->resident && grp->hwAsNr >= 1u && grp->hwAsNr <= 7u)
                ? violin_mali_active_as_fault_status_v26b(grp->hwAsNr, asFlt, effTmMask)
                : 0u;
            uint32_t csReq = 0u, csAck = 0u, csgReq = 0u, csgAck = 0u;
            uint32_t waitSt = 0u, blkSt = 0u, fltSt = 0u, fatSt = 0u;
            uint64_t ext = 0ULL, cmdPc = 0ULL;
            if (grp->resident && grp->hwCsgSlot < kHwUserCsgSlots) {
                volatile uint32_t *csgIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->csgInfo.input_offset);
                volatile uint32_t *csgOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->csgInfo.output_offset);
                uint32_t stAck = csgOut[MALI_CSG_OUT_ACK / 4u];
                uint32_t stReq = (csgIn[MALI_CSG_IN_REQ / 4u] & ~MALI_CSG_REQ_STATUS_UPDATE_MASK) |
                                 ((~stAck) & MALI_CSG_REQ_STATUS_UPDATE_MASK);
                csgIn[MALI_CSG_IN_REQ / 4u] = stReq;
                dmbOsh();
                ringGlbCsgDoorbellLocked(grp->hwCsgSlot);
                for (uint32_t sp = 0; sp < 5000u; ++sp) {
                    dmbOsh();
                    if (((csgOut[MALI_CSG_OUT_ACK / 4u] ^ stReq) & MALI_CSG_REQ_STATUS_UPDATE_MASK) == 0u) break;
                    IODelay(1u);
                }
                csgReq = csgIn[MALI_CSG_IN_REQ / 4u];
                csgAck = csgOut[MALI_CSG_OUT_ACK / 4u];
                volatile uint32_t *csIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[subqIdx].csInfo.input_offset);
                volatile uint32_t *csOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[subqIdx].csInfo.output_offset);
                csReq  = csIn[MALI_CS_IN_REQ / 4u];
                csAck  = csOut[MALI_CS_OUT_ACK / 4u];
                waitSt = csOut[MALI_CS_OUT_STATUS_WAIT / 4u];
                blkSt  = csOut[MALI_CS_OUT_STATUS_BLOCKED_REASON / 4u];
                fltSt  = csOut[MALI_CS_OUT_FAULT / 4u];
                fatSt  = csOut[MALI_CS_OUT_FATAL / 4u];
                cmdPc  = static_cast<uint64_t>(csOut[MALI_CS_OUT_STATUS_CMD_PTR_LO / 4u]) |
                         (static_cast<uint64_t>(csOut[MALI_CS_OUT_STATUS_CMD_PTR_HI / 4u]) << 32);
                volatile uint32_t *uOut = reinterpret_cast<volatile uint32_t *>(grp->subq[subqIdx].userOut.cpu);
                if (uOut) {
                    ext = static_cast<uint64_t>(uOut[MALI_CS_USER_EXTRACT_LO / 4u]) |
                          (static_cast<uint64_t>(uOut[MALI_CS_USER_EXTRACT_HI / 4u]) << 32);
                }
            }
            if (activeAsFlt != 0u && grp->hwAsNr >= 1u && grp->hwAsNr <= 7u) {
                __atomic_store_n(&xring_mali_v26b_last_fault_as, grp->hwAsNr, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_mali_v26b_last_fault_status, activeAsFlt, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_mali_v26b_last_fault_addr, asAddr, __ATOMIC_RELAXED);
            }
            if ((grp->faultLoggedMask & 0x40000000u) == 0u) {
                grp->faultLoggedMask |= 0x40000000u;
                kprintf("[XRING_MALI] GROUP_TIMEOUT1 grp=%llu res=%u as=%u csg=%u q=%u done=%llu/%llu ins=%llu ext=%llu\n",
                        static_cast<unsigned long long>(grp->groupId), grp->resident ? 1u : 0u,
                        grp->hwAsNr, grp->hwCsgSlot, subqIdx,
                        static_cast<unsigned long long>(grp->readCompletedFence(subqIdx)),
                        static_cast<unsigned long long>(fence),
                        static_cast<unsigned long long>(grp->subq[subqIdx].insertOff),
                        static_cast<unsigned long long>(ext));
                kprintf("[XRING_MALI] GROUP_TIMEOUT2 mcu=%u csReq=0x%x csAck=0x%x csgReq=0x%x csgAck=0x%x wait=0x%x blk=0x%x asFlt=0x%x as0Flt=0x%x\n",
                        mcuSt, csReq, csAck, csgReq, csgAck, waitSt, blkSt, asFlt, as0Flt);
                kprintf("[XRING_MALI] GROUP_TIMEOUT3 pc=0x%llx saddr=0x%llx ssz=%u flt=0x%x fat=0x%x gFlt=0x%x ev=(%u,%u) asAddr=0x%llx asExtra=0x%llx mmuMask=0x%x\n",
                        static_cast<unsigned long long>(cmdPc),
                        static_cast<unsigned long long>(grp->subq[subqIdx].lastStreamAddr),
                        grp->subq[subqIdx].lastStreamSize, fltSt, fatSt, gFlt,
                        xring_mali_as_evictions, xring_mali_csg_evictions,
                        static_cast<unsigned long long>(asAddr),
                        static_cast<unsigned long long>(asExtra), effTmMask);
            }

            /* Wave 3.0e P4 (Defects B3 & B4 + #272 Fix #1): check peer active MMU fault mask
             * strictly via effTmMask (never unguarded hardware-latched AS_FAULTSTATUS). */
            bool anyOtherAsFaulted = false;
            uint32_t peerFaultSlot = ~0u;
            uint32_t peerFaultAs = 0u;
            for (uint32_t s = 0u; s < kHwUserCsgSlots; ++s) {
                MaliClientGroup *pg = csgBind_[s].group;
                uint32_t pas = csgBind_[s].asNr;
                if (pg && pg != grp && pas >= 1u && pas <= 7u) {
                    if ((effTmMask & (1u << pas)) != 0u) {
                        anyOtherAsFaulted = true;
                        peerFaultSlot = s;
                        peerFaultAs = pas;
                        break;
                    }
                }
            }
            const ViolinMaliRecoveryAction act = violin_mali_decide_timeout_recovery_v26b(
                activeAsFlt, activeAs0Flt, fltSt, fatSt, blkSt, effTmMask, anyOtherAsFaulted, false);
            if (act == VIOLIN_MALI_RECOV_ISOLATE_AS || act == VIOLIN_MALI_RECOV_EVICT_CSG) {
                unblockAnyFaultedAsLocked();
                if (hwReady_ && grp->resident && (activeAsFlt != 0u || fltSt != 0u || fatSt != 0u)) {
                    const uint32_t badAs = grp->hwAsNr;
                    const uint32_t badSlot = grp->hwCsgSlot;
                    const uint64_t badCid = (badSlot < kHwUserCsgSlots) ? csgBind_[badSlot].clientId : grp->clientId;
                    const uint64_t badGid = grp->groupId;
                    grp->groupState |= XRING_MALI_GROUP_STATE_FATAL_FAULT;
                    if (badAs >= 1u && badAs <= 7u) (void)maliDisableAsLocked(badAs);
                    bool termOk = (badSlot < kHwUserCsgSlots && csgBind_[badSlot].group == grp)
                                      ? evictCsgSlotLocked(badSlot, false, true) : true;
                    (void)xring_mali_lru_release(&csgLru_, badGid, 1, nullptr);
                    if (badCid != 0ULL && badAs >= 1u && badAs <= 7u && asBind_[badAs].clientId == badCid) {
                        (void)xring_mali_lru_release(&asLru_, badCid, 1, nullptr);
                        asBind_[badAs] = AsBinding{};
                    }
                    if (badAs >= 1u && badAs <= 7u) clearAndUnmaskFaultAsLocked(badAs);
                    if (activeAsFlt != 0u) __atomic_fetch_add(&xring_mali_v26b_as_isolations, 1ULL, __ATOMIC_RELAXED);
                    else                   __atomic_fetch_add(&xring_mali_v26b_csg_fault_evicts, 1ULL, __ATOMIC_RELAXED);
                    if (!termOk) {
                        (void)recoverGpuResetLocked("timeout_evict_fail");
                    }
                } else if (hwReady_ && anyOtherAsFaulted && peerFaultSlot < kHwUserCsgSlots &&
                           csgBind_[peerFaultSlot].group != nullptr) {
                    MaliClientGroup *pg = csgBind_[peerFaultSlot].group;
                    const uint64_t badCid = csgBind_[peerFaultSlot].clientId;
                    const uint64_t badGid = pg->groupId;
                    pg->groupState |= XRING_MALI_GROUP_STATE_FATAL_FAULT;
                    if (peerFaultAs >= 1u && peerFaultAs <= 7u) (void)maliDisableAsLocked(peerFaultAs);
                    bool termOk = evictCsgSlotLocked(peerFaultSlot, false, true);
                    (void)xring_mali_lru_release(&csgLru_, badGid, 1, nullptr);
                    if (badCid != 0ULL && peerFaultAs >= 1u && peerFaultAs <= 7u &&
                        asBind_[peerFaultAs].clientId == badCid) {
                        (void)xring_mali_lru_release(&asLru_, badCid, 1, nullptr);
                        asBind_[peerFaultAs] = AsBinding{};
                    }
                    if (peerFaultAs >= 1u && peerFaultAs <= 7u) clearAndUnmaskFaultAsLocked(peerFaultAs);
                    __atomic_fetch_add(&xring_mali_v26b_as_isolations, 1ULL, __ATOMIC_RELAXED);
                    if (!termOk) {
                        (void)recoverGpuResetLocked("timeout_peer_evict_fail");
                    }
                }
            } else if (act == VIOLIN_MALI_RECOV_GPU_RESET) {
                (void)recoverGpuResetLocked(activeAs0Flt != 0u ? "timeout_as0_fault" : "timeout_blk_resource");
            }
        }
    }
    IOLockUnlock(lock_);
    rep->completed_fence = grp->readCompletedFence(subqIdx);
    rep->group_state = grp->groupState;
    rep->reserved = 0u;
    return (grp->groupState & XRING_MALI_GROUP_STATE_FATAL_FAULT) ? kIOReturnIOError : kIOReturnTimeout;
}

IOReturn XringMaliCsf::getGroupState(MaliClientGroup *grp, XringMaliAbiGroupGetStateReply *rep)
{
    if (!grp || !grp->active || !rep) return kIOReturnBadArgument;
    IOLockLock(lock_);
    checkGroupFaultsLocked(grp);
    rep->state = grp->groupState;
    rep->fatal_queues = grp->fatalQueues;
    IOLockUnlock(lock_);
    return kIOReturnSuccess;
}

/* Legacy v1 single-queue methods (kept intact for Stage-9B-2 compatibility) */
IOReturn XringMaliCsf::createHwQueue(uint64_t clientId, uint64_t pgdPa, uint32_t ringBytes, uint32_t priority,
                                     uint64_t ringGpuVa, MaliClientQueue *q)
{
    if (!q || priority > 15u) return kIOReturnBadArgument;
    IOLockLock(lock_);
    if (shuttingDown_) { IOLockUnlock(lock_); return kIOReturnNotReady; }

    uint32_t asNr = 0u;
    IOReturn asRc = ensureClientAsLocked(clientId, pgdPa, &asNr);
    if (asRc != kIOReturnSuccess) { IOLockUnlock(lock_); return asRc; }

    uint32_t csgSlot = 7u, dbNr = 22u; /* Dedicated slot 7 + DB22 for legacy raw queues */
    q->csgSlot   = csgSlot;
    q->csSlot    = 0u;
    q->dbNr      = dbNr;
    q->asNr      = asNr;
    q->ringBytes = ringBytes;
    q->ringGpuVa = ringGpuVa;
    q->insertOff = 0u;
    q->lastFence = 0u;
    q->completedFence = 0u;

    if (hwLive_ && hwReady_) {
        if (!q->userIn.allocContigWc(XRING_MALI_PAGE_SIZE) ||
            !q->userOut.allocContigWc(XRING_MALI_PAGE_SIZE) ||
            !q->suspendBuf.allocScatter(kAs0SuspendPages * XRING_MALI_PAGE_SIZE) ||
            xring_mali_csg_parse_info(sharedCpu_, sharedVa_, sharedSize_, &glbInfo_, csgSlot, &q->csgInfo) != XRING_MALI_OK ||
            xring_mali_cs_parse_info(sharedCpu_, sharedVa_, sharedSize_, &q->csgInfo, 0u, &q->csInfo) != XRING_MALI_OK ||
            !mapAs0SingleQueuePagesLocked(csgSlot, q->userIn, q->userOut, q->suspendBuf)) {
            q->suspendBuf.release();
            q->userOut.release();
            q->userIn.release();
            IOLockUnlock(lock_);
            return kIOReturnNoResources;
        }
        uint64_t slotBaseVa = kAs0SlotBaseVa + static_cast<uint64_t>(csgSlot) * kAs0SlotStrideVa;
        volatile uint32_t *csIn   = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + q->csInfo.input_offset);
        volatile uint32_t *csOut  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + q->csInfo.output_offset);
        volatile uint32_t *csgIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + q->csgInfo.input_offset);
        volatile uint32_t *csgOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + q->csgInfo.output_offset);

        csIn[MALI_CS_IN_BASE_LO / 4u]        = static_cast<uint32_t>(ringGpuVa & 0xFFFFFFFFULL);
        csIn[MALI_CS_IN_BASE_HI / 4u]        = static_cast<uint32_t>(ringGpuVa >> 32);
        csIn[MALI_CS_IN_SIZE / 4u]           = ringBytes;
        csIn[MALI_CS_IN_USER_INPUT_LO / 4u]  = static_cast<uint32_t>((slotBaseVa + 0x0000ULL) & 0xFFFFFFFFULL);
        csIn[MALI_CS_IN_USER_INPUT_HI / 4u]  = static_cast<uint32_t>((slotBaseVa + 0x0000ULL) >> 32);
        csIn[MALI_CS_IN_USER_OUTPUT_LO / 4u] = static_cast<uint32_t>((slotBaseVa + 0x1000ULL) & 0xFFFFFFFFULL);
        csIn[MALI_CS_IN_USER_OUTPUT_HI / 4u] = static_cast<uint32_t>((slotBaseVa + 0x1000ULL) >> 32);
        csIn[MALI_CS_IN_CONFIG / 4u]         = (dbNr << 8u) | 0u;
        csIn[MALI_CS_IN_ACK_IRQ_MASK / 4u]   = 0xFFFFFFFFu;
        csIn[MALI_CS_IN_REQ / 4u]            = MALI_CS_STATE_START | MALI_CS_REQ_IDLE_EMPTY_MASK;
        dmbOsh();
        ringCsgCsDoorbellLocked(q->csgInfo, 0u);

        csgIn[MALI_CSG_IN_ALLOW_COMPUTE_LO / 4u]     = static_cast<uint32_t>(devInfo_.shader_present & 0xFFFFFFFFULL);
        csgIn[MALI_CSG_IN_ALLOW_COMPUTE_HI / 4u]     = static_cast<uint32_t>(devInfo_.shader_present >> 32);
        csgIn[MALI_CSG_IN_ALLOW_FRAGMENT_LO / 4u]    = static_cast<uint32_t>(devInfo_.shader_present & 0xFFFFFFFFULL);
        csgIn[MALI_CSG_IN_ALLOW_FRAGMENT_HI / 4u]    = static_cast<uint32_t>(devInfo_.shader_present >> 32);
        csgIn[MALI_CSG_IN_ALLOW_OTHER / 4u]          = static_cast<uint32_t>(devInfo_.tiler_present & 0xFFFFFFFFULL);
        csgIn[MALI_CSG_IN_EP_REQ_LO / 4u]            = xring_mali_csg_ep_req_lo(16u, 16u, 1u, static_cast<uint8_t>(priority));
        csgIn[MALI_CSG_IN_EP_REQ_HI / 4u]            = 0u;
        csgIn[MALI_CSG_IN_CONFIG / 4u]               = asNr;
        csgIn[MALI_CSG_IN_SUSPEND_BUF_LO / 4u]       = static_cast<uint32_t>((slotBaseVa + kAs0SuspendOffsetVa) & 0xFFFFFFFFULL);
        csgIn[MALI_CSG_IN_SUSPEND_BUF_HI / 4u]       = static_cast<uint32_t>((slotBaseVa + kAs0SuspendOffsetVa) >> 32);
        csgIn[MALI_CSG_IN_PROTM_SUSPEND_BUF_LO / 4u] = 0u;
        csgIn[MALI_CSG_IN_PROTM_SUSPEND_BUF_HI / 4u] = 0u;
        csgIn[MALI_CSG_IN_ACK_IRQ_MASK / 4u]         = 0xFFFFFFFFu;

        dmbOsh();
        uint32_t csgAck = csgOut[MALI_CSG_OUT_ACK / 4u];
        uint32_t csgReq = ((~csgAck) & MALI_CSG_REQ_EP_CFG_MASK) | MALI_CSG_STATE_START;
        csgIn[MALI_CSG_IN_REQ / 4u] = csgReq;
        dmbOsh();
        ringGlbCsgDoorbellLocked(csgSlot);

        bool started = false;
        for (uint32_t i = 0; i < 200000u; ++i) {
            dmbOsh();
            if ((csgOut[MALI_CSG_OUT_ACK / 4u] & MALI_CSG_STATE_MASK) == MALI_CSG_STATE_START &&
                ((csgOut[MALI_CSG_OUT_ACK / 4u] ^ csgReq) & MALI_CSG_REQ_EP_CFG_MASK) == 0u &&
                (csOut[MALI_CS_OUT_ACK / 4u] & MALI_CS_STATE_MASK) == MALI_CS_STATE_START) {
                started = true;
                break;
            }
            IODelay(1u);
        }
        if (!started) {
            unmapAs0SlotPagesLocked(csgSlot);
            q->suspendBuf.release();
            q->userOut.release();
            q->userIn.release();
            IOLockUnlock(lock_);
            return kIOReturnTimeout;
        }
        maliApplyPwrOverrideLocked(true);
    }

    q->queueId = nextQueueId_++;
    q->active = true;
    IOLockUnlock(lock_);
    return kIOReturnSuccess;
}

void XringMaliCsf::destroyHwQueue(MaliClientQueue *q)
{
    if (!q || !q->active) return;
    IOLockLock(lock_);
    if (hwLive_ && hwReady_) {
        volatile uint32_t *csIn   = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + q->csInfo.input_offset);
        volatile uint32_t *csOut  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + q->csInfo.output_offset);
        volatile uint32_t *csgIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + q->csgInfo.input_offset);
        volatile uint32_t *csgOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + q->csgInfo.output_offset);
        csIn[MALI_CS_IN_REQ / 4u] = MALI_CS_STATE_STOP;
        dmbOsh();
        ringCsgCsDoorbellLocked(q->csgInfo, 0u);
        ringGlbCsgDoorbellLocked(q->csgSlot);
        for (uint32_t i = 0; i < 50000u; ++i) {
            dmbOsh();
            if ((csOut[MALI_CS_OUT_ACK / 4u] & MALI_CS_STATE_MASK) == MALI_CS_STATE_STOP) break;
            IODelay(1u);
        }
        csgIn[MALI_CSG_IN_REQ / 4u] = (csgIn[MALI_CSG_IN_REQ / 4u] & ~MALI_CSG_STATE_MASK) | MALI_CSG_STATE_TERMINATE;
        dmbOsh();
        ringGlbCsgDoorbellLocked(q->csgSlot);
        for (uint32_t i = 0; i < 50000u; ++i) {
            dmbOsh();
            if ((csgOut[MALI_CSG_OUT_ACK / 4u] & MALI_CSG_STATE_MASK) == MALI_CSG_STATE_TERMINATE) break;
            IODelay(1u);
        }
        unmapAs0SlotPagesLocked(q->csgSlot);
    }
    q->suspendBuf.release();
    q->userOut.release();
    q->userIn.release();
    q->active = false;
    q->queueId = 0;
    IOLockUnlock(lock_);
}

IOReturn XringMaliCsf::submitHwQueue(MaliClientQueue *q, const XringMaliAbiSubmitCs *req, XringMaliAbiSubmitCsReply *rep)
{
    if (!q || !q->active || !req || !rep) return kIOReturnBadArgument;
    if (req->cmd_bytes == 0u || (req->cmd_bytes & 7u) != 0u || req->cmd_bytes > q->ringBytes) return kIOReturnBadArgument;
    if ((req->flags & ~XRING_MALI_SUBMIT_FLAGS_MASK) != 0u) return kIOReturnUnsupported;

    IOLockLock(lock_);
    uint64_t t0 = nowUs();
    q->insertOff += req->cmd_bytes;
    uint64_t targetInsert = q->insertOff;
    uint64_t fence = ++q->lastFence;
    totalSubmissions_++;
    xring_mali_submits = static_cast<uint32_t>(totalSubmissions_);

    if (!hwLive_ || !hwReady_) {
        q->completedFence = fence;
        totalCompletions_++;
        rep->fence = fence;
        rep->exec_us = nowUs() - t0;
        IOLockUnlock(lock_);
        return kIOReturnSuccess;
    }

    volatile uint32_t *uIn  = reinterpret_cast<volatile uint32_t *>(q->userIn.cpu);
    volatile uint32_t *uOut = reinterpret_cast<volatile uint32_t *>(q->userOut.cpu);
    uIn[MALI_CS_USER_INSERT_LO / 4u] = static_cast<uint32_t>(targetInsert & 0xFFFFFFFFULL);
    uIn[MALI_CS_USER_INSERT_HI / 4u] = static_cast<uint32_t>(targetInsert >> 32);
    dmbOsh();
    maliGpu_.wr32(MALI_REG_DOORBELL(q->dbNr), 1u);

    IOReturn rc = kIOReturnSuccess;
    if (req->flags & XRING_MALI_SUBMIT_FLAG_WAIT_SYNC) {
        bool done = false;
        for (uint32_t i = 0; i < 200000u; ++i) {
            dmbOsh();
            uint64_t ext = static_cast<uint64_t>(uOut[MALI_CS_USER_EXTRACT_LO / 4u]) |
                           (static_cast<uint64_t>(uOut[MALI_CS_USER_EXTRACT_HI / 4u]) << 32);
            if (ext >= targetInsert) { done = true; break; }
            IODelay(1u);
        }
        if (done) { q->completedFence = fence; totalCompletions_++; }
        else rc = kIOReturnTimeout;
    }
    uint64_t dt = nowUs() - t0;
    xring_mali_exec_us = dt;
    rep->fence = fence;
    rep->exec_us = dt;
    IOLockUnlock(lock_);
    return rc;
}

IOReturn XringMaliCsf::waitHwQueue(MaliClientQueue *q, uint64_t fence, uint64_t timeoutNs, uint64_t *completedOut)
{
    if (!q || !q->active) return kIOReturnNotFound;
    if (!hwLive_ || !hwReady_ || q->completedFence >= fence) {
        if (completedOut) *completedOut = q->completedFence;
        return kIOReturnSuccess;
    }
    uint64_t deadlineUs = nowUs() + (timeoutNs / 1000ULL);
    volatile uint32_t *uOut = reinterpret_cast<volatile uint32_t *>(q->userOut.cpu);
    bool done = false;
    while (!shuttingDown_) {
        dmbOsh();
        uint64_t ext = static_cast<uint64_t>(uOut[MALI_CS_USER_EXTRACT_LO / 4u]) |
                       (static_cast<uint64_t>(uOut[MALI_CS_USER_EXTRACT_HI / 4u]) << 32);
        if (ext >= q->insertOff) {
            q->completedFence = q->lastFence;
            done = true;
            break;
        }
        if (nowUs() >= deadlineUs) break;
        IOSleep(1u);
    }
    if (completedOut) *completedOut = q->completedFence;
    return done ? kIOReturnSuccess : kIOReturnTimeout;
}

/* =========================================================================
 * AGXDeviceUserClient — 22-Method ABI v2 + NTNL Sandbox Tunnel + View Cache
 * ========================================================================= */

bool AGXDeviceUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type,
                                       OSDictionary *properties)
{
    if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) return false;
    task_ = owningTask;
    if (handoffOnly_) return true;
    {
        char pname[32] = {};
        proc_selfname(pname, sizeof(pname));
        isBackboardd_ = (strcmp(pname, "backboardd") == 0);
    }

    cliLock_ = IOLockAlloc();
    kmd_ = IONewData(xring_mali_kmd_client_t, 1);
    boViews_ = IONewData(IOMemoryDescriptor *, XRING_MALI_KMD_MAX_BOS);
    groups_ = IONewData(MaliClientGroup, kMaxClientGroups);
    tilerHeaps_ = IONewData(MaliTilerHeap, kMaxClientTilerHeaps);
    if (!cliLock_ || !kmd_ || !boViews_ || !groups_ || !tilerHeaps_) return false;

    bzero(kmd_, sizeof(xring_mali_kmd_client_t));
    bzero(boViews_, sizeof(IOMemoryDescriptor *) * XRING_MALI_KMD_MAX_BOS);
    bzero(groups_, sizeof(MaliClientGroup) * kMaxClientGroups);
    bzero(tilerHeaps_, sizeof(MaliTilerHeap) * kMaxClientTilerHeaps);
    xring_mali_kmd_client_init(kmd_, XRING_MALI_USER_VA_MIN, XRING_MALI_USER_VA_MAX);

    if (xring_mali_lpae_init_dynamic(&asLpae_, &kMaliDynPtOps, &ptPool_,
                                     kClientPtMaxSlabs * kClientPtTablesPerSlab) != XRING_MALI_OK) {
        return false;
    }
    lpaeReady_ = true;
    if (provider_) {
        clientId_ = provider_->allocClientId();
    }
    return true;
}

bool AGXDeviceUserClient::mapPagesIntoClientLpae(uint64_t gpuVa, IOMemoryDescriptor *desc, uint64_t boOffset,
                                                 uint64_t size, xring_mali_map_attr_t attr)
{
    return mapPagesIntoClientLpaeRuns(gpuVa, desc, boOffset, size, attr, nullptr, 0u);
}

bool AGXDeviceUserClient::mapPagesIntoClientLpaeRuns(uint64_t gpuVa, IOMemoryDescriptor *desc, uint64_t boOffset,
                                                     uint64_t size, xring_mali_map_attr_t attr,
                                                     const ViolinMaliPhysRun *physRuns, uint32_t physRunCount)
{
    const size_t pages = static_cast<size_t>(size >> XRING_MALI_PAGE_SHIFT);
    size_t mapped = 0u;
    bool ok = true;
    ptPool_.beginBatchFlush();
    if (physRuns != nullptr && physRunCount > 0u) {
        uint64_t runOff = 0ULL;
        for (uint32_t r = 0u; r < physRunCount && mapped < pages && ok; ++r) {
            uint64_t segPa = 0ULL, segLen = 0ULL;
            if (violin_mali_phys_run_intersect_slice(runOff, &physRuns[r], boOffset, size, &segPa, &segLen)) {
                if (!segPa || (segPa & (XRING_MALI_PAGE_SIZE - 1u)) != 0u || segLen < XRING_MALI_PAGE_SIZE) {
                    ok = false;
                    break;
                }
                size_t segPages = static_cast<size_t>(segLen >> XRING_MALI_PAGE_SHIFT);
                const size_t rem = pages - mapped;
                if (segPages > rem) segPages = rem;
                for (size_t k = 0u; k < segPages; ++k) {
                    if (xring_mali_lpae_map_page(&asLpae_,
                                                 gpuVa + (mapped + k) * XRING_MALI_PAGE_SIZE,
                                                 segPa + k * XRING_MALI_PAGE_SIZE,
                                                 attr) != XRING_MALI_OK) {
                        ok = false;
                        mapped += k;
                        break;
                    }
                }
                if (ok) mapped += segPages;
            }
            runOff += physRuns[r].len;
        }
        if (ok && mapped == pages) {
            __atomic_fetch_add(&xring_mali_v25_run_hits, 1ULL, __ATOMIC_RELAXED);
        }
    } else {
        while (mapped < pages && ok) {
            IOByteCount segLen = 0u;
            const addr64_t segPa = desc->getPhysicalSegment(
                static_cast<IOByteCount>(boOffset + mapped * XRING_MALI_PAGE_SIZE),
                &segLen, kIOMemoryMapperNone);
            if (!segPa || (segPa & (XRING_MALI_PAGE_SIZE - 1u)) != 0u || segLen < XRING_MALI_PAGE_SIZE) {
                ok = false;
                break;
            }
            size_t segPages = static_cast<size_t>(segLen >> XRING_MALI_PAGE_SHIFT);
            const size_t rem = pages - mapped;
            if (segPages > rem) segPages = rem;
            for (size_t k = 0u; k < segPages; ++k) {
                if (xring_mali_lpae_map_page(&asLpae_,
                                             gpuVa + (mapped + k) * XRING_MALI_PAGE_SIZE,
                                             static_cast<uint64_t>(segPa) + k * XRING_MALI_PAGE_SIZE,
                                             attr) != XRING_MALI_OK) {
                    ok = false;
                    mapped += k;
                    break;
                }
            }
            if (ok) mapped += segPages;
        }
    }
    if (mapped != pages) {
        for (size_t u = 0u; u < mapped; ++u) {
            (void)xring_mali_lpae_unmap_page(&asLpae_, gpuVa + u * XRING_MALI_PAGE_SIZE);
        }
        ptPool_.endBatchFlush();
        return false;
    }
    ptPool_.endBatchFlush();
    return true;
}

void AGXDeviceUserClient::unmapPagesFromClientLpae(uint64_t gpuVa, uint64_t size)
{
    const size_t pages = static_cast<size_t>(size >> XRING_MALI_PAGE_SHIFT);
    ptPool_.beginBatchFlush();
    for (size_t p = 0u; p < pages; ++p) {
        (void)xring_mali_lpae_unmap_page(&asLpae_, gpuVa + p * XRING_MALI_PAGE_SIZE);
    }
    ptPool_.endBatchFlush();
}

void AGXDeviceUserClient::syncAllHostImportedBos(bool cleanOnly)
{
    if (hostImportedCount_ == 0u || !kmd_) return;
    const uint64_t t0 = nowUs();
    uint32_t nBos = 0u;
    uint32_t nSeedSkip = 0u;
    uint32_t nRoSkip = 0u;
    uint32_t nRoPostSkip = 0u;
    uint32_t nRunHits = 0u;
    uint64_t totalBytes = 0ULL;
    const uint64_t line = dcacheLineSize();
    IOMemoryDescriptor *localDescs[kMaliSyncMaxBos];
    uint64_t localSizes[kMaliSyncMaxBos];
    const ViolinMaliPhysRun *localRuns[kMaliSyncMaxBos];
    uint32_t localRunCounts[kMaliSyncMaxBos];
    uint32_t listCount = 0u;
    uint64_t listBytes = 0ULL;
    __asm__ volatile("dsb ish" ::: "memory");
    for (uint32_t i = 0; i < XRING_MALI_KMD_MAX_BOS; ++i) {
        if (!kmd_->bos[i].in_use) continue;
        if ((kmd_->bos[i].flags & XRING_MALI_BO_FLAG_HOST_IMPORTED) == 0u) continue;
        auto *obj = static_cast<MaliBoObj *>(kmd_->bos[i].os_cookie);
        if (!obj) continue;
        if (plane_mali_should_skip_ro_clean(
                obj->desc != nullptr, obj->isImported, obj->importCleaned,
                obj->isRealDisplayScanout, obj->isReadOnly,
                obj->hasMappedVma, obj->hasWritableVma, obj->cpuDirtied, cleanOnly)) {
            ++nRoSkip;
            continue;
        }
        if (violin_mali_should_skip_ro_post_v25(
                obj->desc != nullptr, obj->isImported, obj->isRealDisplayScanout,
                obj->hasMappedVma, obj->hasWritableVma, cleanOnly)) {
            ++nRoPostSkip;
            continue;
        }
        const p6_mali_sync_action_t syncAct = p6_mali_classify_fallback_sync(
            obj->desc != nullptr, obj->isRealDisplayScanout, obj->isReadOnly,
            obj->seedSynced, cleanOnly);
        if (syncAct == P6_MALI_SYNC_SKIP_SEED) {
            ++nSeedSkip;
            continue;
        }
        if (syncAct == P6_MALI_SYNC_DO) {
            if (obj->physRuns != nullptr && obj->physRunCount > 0u) {
                ++nRunHits;
            }
            if (listCount < kMaliSyncMaxBos) {
                localDescs[listCount] = obj->desc;
                localSizes[listCount] = obj->bytes;
                localRuns[listCount] = obj->physRuns;
                localRunCounts[listCount] = obj->physRunCount;
                ++listCount;
                listBytes += obj->bytes;
            } else if (obj->physRuns != nullptr && obj->physRunCount > 0u) {
                syncPhysRunsNoBarrier(obj->physRuns, obj->physRunCount, 0u, obj->bytes, line, cleanOnly);
            } else {
                syncDescriptorPhysCacheNoBarrier(obj->desc, 0u, obj->bytes, line, cleanOnly);
            }
            obj->importCleaned = true;
            obj->cpuDirtied = false;
            ++nBos;
            totalBytes += obj->bytes;
        }
    }
    if (nRoSkip > 0u) {
        __atomic_add_fetch(&xring_mali_ro_clean_skips, static_cast<uint64_t>(nRoSkip), __ATOMIC_RELAXED);
    }
    if (nRoPostSkip > 0u) {
        __atomic_add_fetch(&xring_mali_v25_ro_post_skips, static_cast<uint64_t>(nRoPostSkip), __ATOMIC_RELAXED);
    }
    if (nRunHits > 0u) {
        __atomic_add_fetch(&xring_mali_v25_run_hits, static_cast<uint64_t>(nRunHits), __ATOMIC_RELAXED);
    }
    if (listCount > 0u) {
        (void)xring_mali_sync_batch_ex(localDescs, localSizes, localRuns, localRunCounts,
                                       listCount, listBytes, line, cleanOnly, isBackboardd_);
    }
    if (nBos > 0u) {
        __asm__ volatile("dsb sy" ::: "memory");
    }
    const uint64_t t1 = nowUs();
    if (isBackboardd_) {
        uint64_t dt = t1 - t0;
        ++bbSyncCount_;
        bbSyncTotalUs_ += dt;
        if (dt > bbSyncMaxUs_) bbSyncMaxUs_ = dt;
        if (bbSyncCount_ <= 3u || (bbSyncCount_ % 1000u) == 0u) {
            kprintf("[XRING_MALI_SYNC] bb_sub=%u fb_bos=%u ss=%u fb_kb=%llu ds=(%llu,%llu,%llu,%llu) ws=%llu avg=%llu\n",
                    bbSyncCount_, nBos, nSeedSkip, static_cast<unsigned long long>(totalBytes >> 10),
                    static_cast<unsigned long long>(__atomic_load_n(&gMaliDirtySyncCalls, __ATOMIC_RELAXED)),
                    static_cast<unsigned long long>(__atomic_load_n(&gMaliDirtySyncBos, __ATOMIC_RELAXED)),
                    static_cast<unsigned long long>(__atomic_load_n(&gMaliDirtySyncKb, __ATOMIC_RELAXED)),
                    static_cast<unsigned long long>(__atomic_load_n(&gMaliDirtySyncUs, __ATOMIC_RELAXED)),
                    static_cast<unsigned long long>(__atomic_load_n(&gMaliWrittenAliasSyncBos, __ATOMIC_RELAXED)),
                    static_cast<unsigned long long>(bbSyncTotalUs_ / bbSyncCount_));
        }
    }
}

void AGXDeviceUserClient::dropBoViewLocked(uint32_t token)
{
    if (!boViews_ || token == 0u || token > XRING_MALI_KMD_MAX_BOS) return;
    IOMemoryDescriptor *d = boViews_[token - 1u];
    if (d) {
        boViews_[token - 1u] = nullptr;
        d->release();
    }
}

void AGXDeviceUserClient::destroyGroupLocked(MaliClientGroup &grp)
{
    if (!grp.active) return;
    if (provider_) {
        provider_->detachGroup(&grp);
    }
    for (uint32_t q = 0; q < grp.subqueueCount; ++q) {
        if (grp.subq[q].lastStreamDesc) {
            grp.subq[q].lastStreamDesc->release();
            grp.subq[q].lastStreamDesc = nullptr;
            grp.subq[q].lastStreamBoOff = 0ULL;
        }
        if (grp.subq[q].ringGpuVa != 0ULL) {
            unmapPagesFromClientLpae(grp.subq[q].ringGpuVa, grp.ringBytes);
            grp.subq[q].ringGpuVa = 0ULL;
        }
        grp.subq[q].ringBuf.release();
        grp.subq[q].userIn.release();
        grp.subq[q].userOut.release();
    }
    if (grp.fenceGpuVa != 0ULL) {
        unmapPagesFromClientLpae(grp.fenceGpuVa, grp.fenceBuf.bytes);
        grp.fenceGpuVa = 0ULL;
    }
    grp.fenceBuf.release();
    grp.suspendBuf.release();
    grp.active = false;
    grp.resident = false;
    grp.groupId = 0ULL;
    if (provider_) provider_->flushClientAsIfResident(clientId_, true);
}

void AGXDeviceUserClient::destroyTilerHeapLocked(MaliTilerHeap &heap)
{
    if (!heap.active) return;
    if (heap.ctxGpuVa != 0ULL && heap.ctxBuf.bytes > 0u) {
        unmapPagesFromClientLpae(heap.ctxGpuVa, heap.ctxBuf.bytes);
    }
    uint64_t baseVa = heap.firstChunkGpuVa;
    for (uint32_t i = 0; i < heap.chunkCount; ++i) {
        if (baseVa != 0ULL && heap.chunks[i].bytes > 0u) {
            unmapPagesFromClientLpae(baseVa + static_cast<uint64_t>(i) * heap.chunkSize, heap.chunks[i].bytes);
        }
        heap.chunks[i].release();
    }
    heap.ctxBuf.release();
    heap.active = false;
    heap.handle = 0ULL;
    heap.chunkCount = 0u;
    if (provider_) provider_->flushClientAsIfResident(clientId_, true);
}

void AGXDeviceUserClient::cleanupAllResources()
{
    if (!cliLock_) return;
    IOLockLock(cliLock_);
    if (groups_) {
        for (uint32_t i = 0; i < kMaxClientGroups; ++i) {
            if (groups_[i].active) destroyGroupLocked(groups_[i]);
        }
    }
    for (uint32_t i = 0; i < kMaxClientQueues; ++i) {
        if (queues_[i].active && provider_) provider_->destroyHwQueue(&queues_[i]);
    }
    if (tilerHeaps_) {
        for (uint32_t i = 0; i < kMaxClientTilerHeaps; ++i) {
            if (tilerHeaps_[i].active) destroyTilerHeapLocked(tilerHeaps_[i]);
        }
    }
    if (provider_ && clientId_ != 0ULL) {
        provider_->detachClientResources(clientId_);
    }
    if (boViews_) {
        for (uint32_t i = 0; i < XRING_MALI_KMD_MAX_BOS; ++i) {
            dropBoViewLocked(i + 1u);
        }
    }
    if (kmd_) {
        for (uint32_t i = 0; i < XRING_MALI_KMD_MAX_BOS; ++i) {
            if (!kmd_->bos[i].in_use) continue;
            uint64_t h = kmd_->bos[i].handle;
            void *cookie = nullptr;
            if (xring_mali_kmd_bo_unregister(kmd_, h, 1, &cookie) == XRING_MALI_OK && cookie) {
                auto *obj = static_cast<MaliBoObj *>(cookie);
                untrackScanoutImport(obj);
                freeMaliBoPhysRuns(obj);
                if (obj->desc) {
                    if (obj->prepared) obj->desc->complete();
                    obj->desc->release();
                }
                IODeleteData(obj, MaliBoObj, 1);
            }
        }
    }
    hostImportedCount_ = 0u;
    ptPool_.release();
    lpaeReady_ = false;
    IOLockUnlock(cliLock_);
}

IOReturn AGXDeviceUserClient::clientClose()
{
    if (gMaliScanoutLock) (void)endScanoutWrites(this, 0, false, scanoutClosing_);
    cleanupAllResources();
    if (!handoffOnly_) {
        xring_mali_metal_diag.closes = xring_mali_metal_diag.closes + 1u;
    }
    provider_ = nullptr;
    task_ = TASK_NULL;
    terminate();
    return kIOReturnSuccess;
}

void AGXDeviceUserClient::free()
{
    if (gMaliScanoutLock) (void)endScanoutWrites(this, 0, false, scanoutClosing_);
    cleanupAllResources();
    if (tilerHeaps_) { IODeleteData(tilerHeaps_, MaliTilerHeap, kMaxClientTilerHeaps); tilerHeaps_ = nullptr; }
    if (groups_)     { IODeleteData(groups_, MaliClientGroup, kMaxClientGroups); groups_ = nullptr; }
    if (boViews_)    { IODeleteData(boViews_, IOMemoryDescriptor *, XRING_MALI_KMD_MAX_BOS); boViews_ = nullptr; }
    if (kmd_)        { IODeleteData(kmd_, xring_mali_kmd_client_t, 1); kmd_ = nullptr; }
    if (cliLock_)    { IOLockFree(cliLock_); cliLock_ = nullptr; }
    IOUserClient::free();
}

IOReturn AGXDeviceUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
                                                  IOMemoryDescriptor **memory)
{
    if (memory) *memory = nullptr;
    if (options) *options = static_cast<IOOptionBits>(kIOMapAnywhere | kIOMapWriteCombineCache);
    if (!cliLock_ || !kmd_ || !memory || handoffOnly_) return kIOReturnBadArgument;

    IOLockLock(cliLock_);
    /* High tokens >= XRING_MALI_FENCE_TOKEN_BASE map a group's shared WC fence page */
    if (type >= XRING_MALI_FENCE_TOKEN_BASE && groups_) {
        uint32_t gidx = type - XRING_MALI_FENCE_TOKEN_BASE;
        if (gidx < kMaxClientGroups && groups_[gidx].active && groups_[gidx].fenceBuf.desc) {
            groups_[gidx].fenceBuf.desc->retain();
            *memory = groups_[gidx].fenceBuf.desc;
            IOLockUnlock(cliLock_);
            return kIOReturnSuccess;
        }
        IOLockUnlock(cliLock_);
        return kIOReturnNotFound;
    }

    /* Cached BO view: always return the EXACT SAME IOMemoryDescriptor* for map & unmap! */
    if (boViews_ && type >= 1u && type <= XRING_MALI_KMD_MAX_BOS && boViews_[type - 1u]) {
        boViews_[type - 1u]->retain();
        *memory = boViews_[type - 1u];
        IOLockUnlock(cliLock_);
        return kIOReturnSuccess;
    }

    xring_mali_kmd_bo_t *bo = xring_mali_kmd_bo_find_by_token(kmd_, type);
    if (!bo || bo->cpu_map_leases == 0u || !bo->os_cookie) {
        IOLockUnlock(cliLock_);
        return kIOReturnNotFound;
    }
    auto *obj = static_cast<MaliBoObj *>(bo->os_cookie);
    if (!obj->desc || obj->isImported) {
        IOLockUnlock(cliLock_);
        return kIOReturnUnsupported;
    }
    if (boViews_ && type >= 1u && type <= XRING_MALI_KMD_MAX_BOS) {
        obj->desc->retain();
        boViews_[type - 1u] = obj->desc;
    }
    obj->desc->retain();
    *memory = obj->desc;
    IOLockUnlock(cliLock_);
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doBoAlloc(const XringMaliAbiBoAlloc *req, XringMaliAbiBoAllocReply *rep)
{
    if (!req || !rep || req->bytes == 0u || (req->bytes & 4095u) != 0u ||
        req->bytes > XRING_MALI_MAX_BO_BYTES || req->align_log2 < 12u || req->align_log2 > 21u ||
        (req->flags & ~(XRING_MALI_BO_FLAGS_MASK & ~XRING_MALI_BO_FLAG_HOST_IMPORTED)) != 0u) {
        return kIOReturnBadArgument;
    }

    uint64_t allocBytes = xring_mali_align_wc_size(req->bytes);
    if (allocBytes == 0ULL) return kIOReturnBadArgument;

    IOBufferMemoryDescriptor *desc = nullptr;
    const bool isContig = (req->flags & XRING_MALI_BO_FLAG_CONTIGUOUS) != 0u;
    if (isContig) {
        IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                            static_cast<IOOptionBits>(kIOMapWriteCombineCache);
        desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, opts, static_cast<size_t>(allocBytes), kMaliPaMask16k);
    } else {
        IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                            static_cast<IOOptionBits>(kIOMemoryPageable) |
                            static_cast<IOOptionBits>(kIOMapWriteCombineCache);
        desc = IOBufferMemoryDescriptor::inTaskWithOptions(
            nullptr, opts, static_cast<size_t>(allocBytes), 4096);
    }
    if (!desc) return kIOReturnNoMemory;
    if (desc->prepare() != kIOReturnSuccess) {
        desc->release();
        return kIOReturnNoMemory;
    }

    for (size_t off = 0; off < static_cast<size_t>(allocBytes); off += 4096u) {
        IOByteCount segLen = 0;
        addr64_t pa = desc->getPhysicalSegment(off, &segLen, kIOMemoryMapperNone);
        if (!pa || (pa & 4095ULL) != 0ULL || segLen < 4096u || pa + 4096ULL > kMaliPaLimit) {
            desc->complete();
            desc->release();
            return kIOReturnUnsupported;
        }
    }

    if (isContig) {
        void *kcpu = desc->getBytesNoCopy();
        if (!kcpu) { desc->complete(); desc->release(); return kIOReturnNoMemory; }
        bzero(kcpu, static_cast<size_t>(allocBytes));
        dsbOshSt();
        if (xring_mali_sync_range(desc, 0ULL, allocBytes, dcacheLineSize(), false) != 0u) {
            __atomic_fetch_add(&xring_mali_v21_par_alloc_syncs, 1ULL, __ATOMIC_RELAXED);
        }
    } else {
        IOMemoryMap *kmap = desc->createMappingInTask(
            kernel_task, 0, static_cast<IOOptionBits>(kIOMapAnywhere | kIOMapWriteCombineCache));
        if (!kmap || !kmap->getVirtualAddress()) {
            if (kmap) kmap->release();
            desc->complete();
            desc->release();
            return kIOReturnNoMemory;
        }
        bzero(reinterpret_cast<void *>(kmap->getVirtualAddress()), static_cast<size_t>(allocBytes));
        dsbOshSt();
        kmap->release();
        /* Purge any lingering WB CPU D-cache lines from XNU's prior page zero-fill so they
         * can never evict later and clobber WC userspace writes on COHERENCY_NONE. */
        if (xring_mali_sync_range(desc, 0ULL, allocBytes, dcacheLineSize(), false) != 0u) {
            __atomic_fetch_add(&xring_mali_v21_par_alloc_syncs, 1ULL, __ATOMIC_RELAXED);
        }
    }

    auto *obj = IONewData(MaliBoObj, 1);
    if (!obj) { desc->complete(); desc->release(); return kIOReturnNoMemory; }
    *obj = {desc, allocBytes, false, false, true};

    uint64_t handle = 0;
    if (xring_mali_kmd_bo_register(kmd_, allocBytes, req->flags, obj, &handle) != XRING_MALI_OK) {
        IODeleteData(obj, MaliBoObj, 1);
        desc->complete();
        desc->release();
        return kIOReturnNoResources;
    }
    rep->handle = handle;
    rep->bytes = allocBytes;
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doBoImport(const XringMaliAbiBoImport *req, XringMaliAbiBoAllocReply *rep)
{
    if (!req || !rep || !task_ || req->reserved != 0u ||
        req->user_va == 0ULL || (req->user_va & 4095ULL) != 0ULL ||
        req->bytes == 0ULL || (req->bytes & 4095ULL) != 0ULL ||
        req->bytes > XRING_MALI_MAX_BO_BYTES) {
        return kIOReturnBadArgument;
    }

    bool readOnly = false;
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withAddressRange(
        static_cast<mach_vm_address_t>(req->user_va),
        static_cast<mach_vm_size_t>(req->bytes),
        static_cast<IOOptionBits>(kIODirectionInOut),
        task_);
    if (!desc) return kIOReturnNoMemory;
    if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        desc->release();
        /* Support read-only host-memory imports (UniXNU/metal2vulkan@87a869f7fc):
         * PROT_READ pages cannot be wired with kIODirectionInOut; fall back to
         * kIODirectionOut (RAM -> GPU read-only) and map GPU PTE read-only. */
        desc = IOMemoryDescriptor::withAddressRange(
            static_cast<mach_vm_address_t>(req->user_va),
            static_cast<mach_vm_size_t>(req->bytes),
            static_cast<IOOptionBits>(kIODirectionOut),
            task_);
        if (!desc) return kIOReturnNoMemory;
        if (desc->prepare(kIODirectionOut) != kIOReturnSuccess) {
            desc->release();
            return kIOReturnNotPermitted;
        }
        readOnly = true;
    }

    ViolinMaliPhysRun inlineRuns[32];
    uint32_t inlineCount = 0u;
    bool inlineFit = true;
    uint32_t totalRuns = 0u;
    uint64_t prevRunEnd = 0ULL;
    uint64_t prevRunLen = 0ULL;
    for (uint64_t off = 0ULL; off < req->bytes;) {
        IOByteCount segLen = 0;
        addr64_t pa = desc->getPhysicalSegment(static_cast<IOByteCount>(off), &segLen, kIOMemoryMapperNone);
        uint64_t step = 0ULL;
        if (!violin_mali_import_seg_step(off, req->bytes, static_cast<uint64_t>(pa),
                                         static_cast<uint64_t>(segLen), kMaliPaLimit, &step)) {
            desc->complete();
            desc->release();
            return kIOReturnUnsupported;
        }
        const uint64_t pa64 = static_cast<uint64_t>(pa);
        if (inlineFit) {
            if (!violin_mali_phys_run_append(inlineRuns, &inlineCount, 32u, pa64, step)) {
                inlineFit = false;
            }
        }
        if (totalRuns > 0u && prevRunEnd == pa64 &&
            step <= VIOLIN_MALI_V25_MAX_RUN_LEN &&
            prevRunLen <= (VIOLIN_MALI_V25_MAX_RUN_LEN - step)) {
            prevRunEnd += step;
            prevRunLen += step;
        } else {
            ++totalRuns;
            prevRunEnd = pa64 + step;
            prevRunLen = step;
        }
        off += step;
    }

    ViolinMaliPhysRun *cachedRuns = nullptr;
    uint32_t cachedRunCount = 0u;
    if (totalRuns > 0u && totalRuns <= VIOLIN_MALI_V25_MAX_CACHED_RUNS) {
        if (inlineFit && inlineCount == totalRuns) {
            cachedRuns = IONewData(ViolinMaliPhysRun, inlineCount);
            if (cachedRuns) {
                memcpy(cachedRuns, inlineRuns, sizeof(ViolinMaliPhysRun) * inlineCount);
                cachedRunCount = inlineCount;
            }
        } else {
            cachedRuns = IONewData(ViolinMaliPhysRun, totalRuns);
            if (cachedRuns) {
                uint32_t fillCnt = 0u;
                uint64_t fillSum = 0ULL;
                bool fillOk = true;
                for (uint64_t off = 0ULL; off < req->bytes && fillOk;) {
                    IOByteCount segLen = 0;
                    addr64_t pa = desc->getPhysicalSegment(static_cast<IOByteCount>(off), &segLen, kIOMemoryMapperNone);
                    uint64_t step = 0ULL;
                    if (!violin_mali_import_seg_step(off, req->bytes, static_cast<uint64_t>(pa),
                                                     static_cast<uint64_t>(segLen), kMaliPaLimit, &step) ||
                        !violin_mali_phys_run_append(cachedRuns, &fillCnt, totalRuns, static_cast<uint64_t>(pa), step)) {
                        fillOk = false;
                        break;
                    }
                    fillSum += step;
                    off += step;
                }
                if (fillOk && fillCnt == totalRuns && fillSum == req->bytes) {
                    cachedRunCount = fillCnt;
                } else {
                    IODeleteData(cachedRuns, ViolinMaliPhysRun, totalRuns);
                    cachedRuns = nullptr;
                    cachedRunCount = 0u;
                }
            }
        }
    }

    if (xring_mali_sync_range_ex(desc, 0ULL, req->bytes, dcacheLineSize(), false,
                                 cachedRuns, cachedRunCount, isBackboardd_) != 0u) {
        __atomic_fetch_add(&xring_mali_v21_par_import_syncs, 1ULL, __ATOMIC_RELAXED);
    }

    auto *obj = IONewData(MaliBoObj, 1);
    if (!obj) {
        if (cachedRuns && cachedRunCount > 0u) IODeleteData(cachedRuns, ViolinMaliPhysRun, cachedRunCount);
        desc->complete(); desc->release(); return kIOReturnNoMemory;
    }
    *obj = {desc, req->bytes, true, readOnly, true};
    obj->importCleaned = true;
    obj->isBackboarddOwner = isBackboardd_;
    {
        const uint32_t knobV26 = (&violin_knob_perf120_v26_smooth != nullptr)
            ? __atomic_load_n(&violin_knob_perf120_v26_smooth, __ATOMIC_ACQUIRE) : 1u;
        if (violin_mali_import_initial_seed_synced_v26(req->flags, obj->importCleaned, knobV26)) {
            obj->seedSynced = true;
            __atomic_fetch_add(&xring_mali_v26_seed_tracked_imports, 1ULL, __ATOMIC_RELAXED);
        }
    }
    obj->physRuns = cachedRuns;
    obj->physRunCount = cachedRunCount;

    uint32_t boFlags = (req->flags & XRING_MALI_BO_FLAGS_MASK) | XRING_MALI_BO_FLAG_HOST_IMPORTED;
    uint64_t handle = 0;
    if (xring_mali_kmd_bo_register(kmd_, req->bytes, boFlags, obj, &handle) != XRING_MALI_OK) {
        freeMaliBoPhysRuns(obj);
        IODeleteData(obj, MaliBoObj, 1);
        desc->complete();
        desc->release();
        return kIOReturnNoResources;
    }
    hostImportedCount_++;
    lastPreSyncUs_ = 0ULL;
    /* Plan E Track E4: Track imported IOSurface aliases across ALL Metal tasks
     * (SpringBoard, iconservicesagent, UIKit apps, backboardd) so selector 25/26
     * dirty-seed sync works everywhere and static RO textures skip redundant cleans. */
    trackScanoutImport(obj, task_, req->user_va);
    __atomic_add_fetch(&xring_mali_host_imports, 1u, __ATOMIC_RELAXED);
    rep->handle = handle;
    rep->bytes = req->bytes;
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doBoFree(const XringMaliAbiBoFree *req)
{
    if (!req || req->handle == 0u) return kIOReturnBadArgument;
    xring_mali_kmd_bo_t *bo = xring_mali_kmd_bo_find(kmd_, req->handle);
    if (!bo) return kIOReturnNotFound;
    uint32_t tok = bo->token;
    bool wasImported = (bo->flags & XRING_MALI_BO_FLAG_HOST_IMPORTED) != 0u;

    void *cookie = nullptr;
    xring_mali_err_t rc = xring_mali_kmd_bo_unregister(kmd_, req->handle, 0, &cookie);
    if (rc == XRING_MALI_ERR_NOT_MAPPED) return kIOReturnNotFound;
    if (rc != XRING_MALI_OK) return kIOReturnBusy;

    dropBoViewLocked(tok);
    if (wasImported && hostImportedCount_ > 0u) hostImportedCount_--;
    if (cookie) {
        auto *obj = static_cast<MaliBoObj *>(cookie);
        untrackScanoutImport(obj);
        freeMaliBoPhysRuns(obj);
        if (obj->desc) {
            if (obj->prepared) obj->desc->complete();
            obj->desc->release();
        }
        IODeleteData(obj, MaliBoObj, 1);
    }
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doBoCpuMap(const XringMaliAbiBoCpuMap *req, XringMaliAbiBoCpuMapReply *rep)
{
    if (!req || !rep) return kIOReturnBadArgument;
    uint32_t tok = 0;
    uint64_t bytes = 0;
    if (xring_mali_kmd_bo_cpu_map_acquire(kmd_, req->handle, &tok, &bytes) != XRING_MALI_OK) {
        return kIOReturnNotFound;
    }
    rep->token = tok;
    rep->reserved = 0u;
    rep->bytes = bytes;
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doBoCpuUnmap(const XringMaliAbiBoCpuUnmap *req)
{
    if (!req || req->reserved != 0u) return kIOReturnBadArgument;
    xring_mali_err_t rc = xring_mali_kmd_bo_cpu_map_release(kmd_, req->handle, req->token);
    if (rc != XRING_MALI_OK) return kIOReturnBadArgument;
    xring_mali_kmd_bo_t *bo = xring_mali_kmd_bo_find(kmd_, req->handle);
    if (bo && bo->cpu_map_leases == 0u) {
        dropBoViewLocked(req->token);
    }
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doBoCpuSync(const XringMaliAbiBoCpuSync *req)
{
    if (!req || req->reserved != 0u || req->direction > XRING_MALI_SYNC_FROM_DEVICE) return kIOReturnBadArgument;
    xring_mali_kmd_bo_t *bo = xring_mali_kmd_bo_find(kmd_, req->handle);
    if (!bo || !bo->os_cookie) return kIOReturnNotFound;
    auto *obj = static_cast<MaliBoObj *>(bo->os_cookie);
    violin_mali_sync_plan_t plan = {};
    if (!violin_mali_sync_plan_v21(obj->bytes, req->offset, req->size, req->direction, true, &plan)) {
        return kIOReturnBadArgument;
    }
    if (obj->physRuns != nullptr && obj->physRunCount > 0u) {
        __atomic_fetch_add(&xring_mali_v25_run_hits, 1ULL, __ATOMIC_RELAXED);
    }
    if (xring_mali_sync_range_ex(obj->desc, plan.offset, plan.size, dcacheLineSize(), plan.clean_only,
                                 obj->physRuns, obj->physRunCount, isBackboardd_) != 0u) {
        __atomic_fetch_add(&xring_mali_v21_par_cpu_syncs, 1ULL, __ATOMIC_RELAXED);
    }
    if (plan.offset == 0u && plan.size >= obj->bytes) {
        obj->importCleaned = true;
        obj->cpuDirtied = false;
    } else if (req->direction != XRING_MALI_SYNC_FROM_DEVICE) {
        obj->cpuDirtied = false;
    }
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doVmMap(const XringMaliAbiVmMap *req, XringMaliAbiVmMapReply *rep)
{
    lastPreSyncUs_ = 0ULL;
    if (!req || !rep || req->reserved != 0u) return kIOReturnBadArgument;
    xring_mali_kmd_bo_t *bo = xring_mali_kmd_bo_find(kmd_, req->handle);
    if (!bo || !bo->os_cookie) return kIOReturnNotFound;
    if (xring_mali_kmd_vma_add_ex(kmd_, req->handle, req->gpu_va, req->size, req->bo_offset, req->flags) != XRING_MALI_OK) {
        return kIOReturnBadArgument;
    }

    auto *obj = static_cast<MaliBoObj *>(bo->os_cookie);
    /* opt-pack-v16: match Android avalon_r49p1 (mali_kbase_mem.c:1171-1192) on COHERENCY_NONE:
     * map host-imported IOSurfaces GPU-cached (MALI_MEMATTR_IDX_IMPL_DEF + SH=3 Inner Shareable).
     * XringMaliCsfCore.c wraps every submit with pre+post FLUSH_CACHE2(L2+LSC CLEAN_AND_INV) + WAIT,
     * cutting multi-tap Gaussian blur / compositing DRAM traffic 5-25x and preventing DPU underflow. */
    bool forceNc = ((req->flags & XRING_MALI_VM_FLAG_NON_CACHEABLE) != 0u);
    bool allowWrite = ((req->flags & XRING_MALI_VM_FLAG_WRITE) != 0u) && !obj->isReadOnly;
    xring_mali_map_attr_t attr = {
        (req->flags & XRING_MALI_VM_FLAG_READ)  ? static_cast<uint8_t>(1u) : static_cast<uint8_t>(0u),
        allowWrite                              ? static_cast<uint8_t>(1u) : static_cast<uint8_t>(0u),
        (req->flags & XRING_MALI_VM_FLAG_EXEC)  ? static_cast<uint8_t>(1u) : static_cast<uint8_t>(0u),
        forceNc ? static_cast<uint8_t>(MALI_MEMATTR_IDX_NON_CACHEABLE)
                : static_cast<uint8_t>(MALI_MEMATTR_IDX_IMPL_DEF),
        forceNc ? static_cast<uint8_t>(0u) : static_cast<uint8_t>(1u), /* SH=3 Inner Shareable for GPU LSC<->L2<->Tiler */
    };

    if (!mapPagesIntoClientLpaeRuns(req->gpu_va, obj->desc, req->bo_offset, req->size, attr,
                                    obj->physRuns, obj->physRunCount)) {
        (void)xring_mali_kmd_vma_remove(kmd_, req->gpu_va, req->size, nullptr);
        return kIOReturnNoResources;
    }
    obj->hasMappedVma = true;
    if (violin_mali_vma_marks_writable_v26(req->flags, obj->isReadOnly)) {
        obj->hasWritableVma = true;
    } else if ((req->flags & XRING_MALI_VM_FLAG_WRITE) != 0u && obj->isReadOnly) {
        __atomic_fetch_add(&xring_mali_v26_ro_vma_fixes, 1ULL, __ATOMIC_RELAXED);
    }
    if (provider_) provider_->flushClientAsOnMapIfResident(clientId_, &ptPool_.dirtyPt, req->gpu_va, req->size);
    rep->gpu_va = req->gpu_va;
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doVmUnmap(const XringMaliAbiVmUnmap *req)
{
    if (!req) return kIOReturnBadArgument;
    uint64_t boHandle = 0ULL;
    uint64_t boOffset = 0ULL;
    const xring_mali_kmd_vma_t *vmaPre = xring_mali_kmd_vma_find(kmd_, req->gpu_va);
    const bool hasExactVma = (vmaPre != nullptr && vmaPre->gpu_va == req->gpu_va && vmaPre->size == req->size);
    if (hasExactVma) {
        boOffset = vmaPre->bo_offset;
    }
    if (xring_mali_kmd_vma_remove(kmd_, req->gpu_va, req->size, &boHandle) != XRING_MALI_OK) {
        return kIOReturnNotFound;
    }

    ViolinMaliPhysRun unmapRuns[VIOLIN_MALI_V26_MAX_UNMAP_PA_RUNS];
    uint32_t unmapRunCount = 0u;
    uint64_t unmapRunBytes = 0ULL;
    bool runsFit = hasExactVma;
    xring_mali_kmd_bo_t *bo = (boHandle != 0ULL) ? xring_mali_kmd_bo_find(kmd_, boHandle) : nullptr;
    auto *obj = (bo && bo->os_cookie) ? static_cast<MaliBoObj *>(bo->os_cookie) : nullptr;
    if (runsFit && obj && obj->desc && req->size > 0ULL && (req->size & 4095ULL) == 0ULL &&
        boOffset <= obj->bytes && req->size <= (obj->bytes - boOffset)) {
        if (obj->physRuns && obj->physRunCount > 0u) {
            uint64_t curOff = 0ULL;
            const uint64_t reqEnd = boOffset + req->size;
            for (uint32_t r = 0u; r < obj->physRunCount && curOff < reqEnd; ++r) {
                uint64_t pa = 0ULL, len = 0ULL;
                if (violin_mali_phys_run_intersect_slice(curOff, &obj->physRuns[r], boOffset, req->size, &pa, &len)) {
                    if (!violin_mali_phys_run_append(unmapRuns, &unmapRunCount, VIOLIN_MALI_V26_MAX_UNMAP_PA_RUNS, pa, len)) {
                        runsFit = false;
                        break;
                    }
                    unmapRunBytes += len;
                }
                curOff += obj->physRuns[r].len;
            }
        } else {
            uint64_t pos = boOffset;
            const uint64_t end = boOffset + req->size;
            while (pos < end) {
                IOByteCount segLen = 0;
                addr64_t pa = obj->desc->getPhysicalSegment(static_cast<IOByteCount>(pos), &segLen, kIOMemoryMapperNone);
                uint64_t step = 0ULL;
                if (!violin_mali_import_seg_step(pos, end, static_cast<uint64_t>(pa),
                                                 static_cast<uint64_t>(segLen), kMaliPaLimit, &step) ||
                    !violin_mali_phys_run_append(unmapRuns, &unmapRunCount, VIOLIN_MALI_V26_MAX_UNMAP_PA_RUNS,
                                                 static_cast<uint64_t>(pa), step)) {
                    runsFit = false;
                    break;
                }
                unmapRunBytes += step;
                pos += step;
            }
        }
    } else {
        runsFit = false;
    }

    unmapPagesFromClientLpae(req->gpu_va, req->size);
    if (provider_) {
        provider_->flushClientAsOnUnmapIfResident(
            clientId_, &ptPool_.dirtyPt, req->gpu_va, req->size,
            runsFit ? unmapRuns : nullptr,
            runsFit ? unmapRunCount : 0u,
            runsFit ? unmapRunBytes : 0ULL);
    }
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doGroupCreate(const XringMaliAbiGroupCreate *req, XringMaliAbiGroupCreateReply *rep)
{
    if (!req || !rep || !provider_ || !groups_) return kIOReturnBadArgument;
    if (req->subqueue_count == 0u || req->subqueue_count > XRING_MALI_GROUP_MAX_SUBQUEUES || req->priority > 15u) {
        return kIOReturnBadArgument;
    }
    uint32_t ringBytes = req->ring_bytes ? req->ring_bytes : 65536u;
    if (ringBytes < 4096u || ringBytes > 65536u || (ringBytes & (ringBytes - 1u)) != 0u) {
        return kIOReturnBadArgument;
    }

    int freeIdx = -1;
    for (uint32_t i = 0; i < kMaxClientGroups; ++i) {
        if (!groups_[i].active) { freeIdx = static_cast<int>(i); break; }
    }
    if (freeIdx < 0) return kIOReturnNoResources;

    MaliClientGroup &grp = groups_[freeIdx];
    bzero(&grp, sizeof(grp));
    grp.slotIdx       = static_cast<uint32_t>(freeIdx);
    grp.groupId       = provider_->allocGroupId();
    grp.clientId      = clientId_;
    grp.subqueueCount = req->subqueue_count;
    {
        const uint32_t knobV26 = (&violin_knob_perf120_v26_smooth != nullptr)
            ? __atomic_load_n(&violin_knob_perf120_v26_smooth, __ATOMIC_ACQUIRE) : 1u;
        grp.priority      = violin_mali_effective_group_priority_v26(isBackboardd_, req->priority, knobV26);
        grp.isBackboardd  = isBackboardd_;
    }
    grp.ringBytes     = ringBytes;
    grp.computeMask   = req->compute_core_mask;
    grp.fragmentMask  = req->fragment_core_mask;
    grp.tilerMask     = req->tiler_core_mask;
    grp.maxCompute    = static_cast<uint8_t>(req->max_compute_cores  ? req->max_compute_cores  : 16u);
    grp.maxFragment   = static_cast<uint8_t>(req->max_fragment_cores ? req->max_fragment_cores : 16u);
    grp.maxTiler      = static_cast<uint8_t>(req->max_tiler_cores    ? req->max_tiler_cores    : 1u);
    grp.hwCsgSlot     = ~0u;
    grp.hasSuspendedState = false;
    proc_selfname(grp.procName, sizeof(grp.procName));
    grp.fenceToken    = XRING_MALI_FENCE_TOKEN_BASE + static_cast<uint32_t>(freeIdx);

    if (!grp.fenceBuf.allocContigWc(XRING_MALI_PAGE_SIZE) ||
        !grp.suspendBuf.allocScatter(kAs0SuspendPages * XRING_MALI_PAGE_SIZE)) {
        grp.fenceBuf.release();
        grp.suspendBuf.release();
        return kIOReturnNoMemory;
    }

    uint64_t groupVaBase = XRING_MALI_KERN_GROUP_VA_BASE + static_cast<uint64_t>(freeIdx) * kClientGroupVaStride;
    xring_mali_map_attr_t ncRo = { 1, 0, 0, MALI_MEMATTR_IDX_NON_CACHEABLE, 0 };
    xring_mali_map_attr_t ncRw = { 1, 1, 0, MALI_MEMATTR_IDX_NON_CACHEABLE, 0 };

    grp.fenceGpuVa = groupVaBase;
    if (!mapPagesIntoClientLpae(grp.fenceGpuVa, grp.fenceBuf.desc, 0u, grp.fenceBuf.bytes, ncRw)) {
        grp.fenceGpuVa = 0ULL;
        grp.fenceBuf.release();
        grp.suspendBuf.release();
        return kIOReturnNoResources;
    }

    bool ok = true;
    for (uint32_t q = 0; q < grp.subqueueCount; ++q) {
        if (!grp.subq[q].ringBuf.allocContigWc(ringBytes) ||
            !grp.subq[q].userIn.allocContigWc(XRING_MALI_PAGE_SIZE) ||
            !grp.subq[q].userOut.allocContigWc(XRING_MALI_PAGE_SIZE)) {
            ok = false;
            break;
        }
        uint64_t rVa = groupVaBase + 0x10000ULL + static_cast<uint64_t>(q) * 0x20000ULL;
        if (!mapPagesIntoClientLpae(rVa, grp.subq[q].ringBuf.desc, 0u, ringBytes, ncRo)) {
            ok = false;
            break;
        }
        grp.subq[q].ringGpuVa = rVa;
    }

    grp.active = true;
    if (!ok) {
        destroyGroupLocked(grp);
        return kIOReturnNoMemory;
    }

    provider_->flushClientAsIfResident(clientId_, false);
    rep->group_id       = grp.groupId;
    rep->fence_gpu_va   = grp.fenceGpuVa;
    rep->fence_bytes    = grp.fenceBuf.bytes;
    rep->fence_token    = grp.fenceToken;
    rep->subqueue_count = grp.subqueueCount;
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doGroupDestroy(const XringMaliAbiGroupDestroy *req)
{
    if (!req || !groups_) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < kMaxClientGroups; ++i) {
        if (groups_[i].active && groups_[i].groupId == req->group_id) {
            destroyGroupLocked(groups_[i]);
            return kIOReturnSuccess;
        }
    }
    return kIOReturnNotFound;
}

IOReturn AGXDeviceUserClient::doGroupSubmit(const XringMaliAbiGroupSubmit *req, XringMaliAbiGroupSubmitReply *rep)
{
    if (!req || !rep || !provider_ || !groups_) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < kMaxClientGroups; ++i) {
        if (groups_[i].active && groups_[i].groupId == req->group_id) {
            /* Clean CPU caches (dc cvac, single dsb sy) for host-imported WB buffers before GPU reads them */
            syncAllHostImportedBos(true);
            MaliClientGroup *grp = &groups_[i];
            IOMemoryDescriptor *streamDesc = nullptr;
            uint64_t streamBoOff = 0ULL;
            if (req->subqueue_idx < grp->subqueueCount && req->stream_size > 0u) {
                const xring_mali_kmd_vma_t *vma = xring_mali_kmd_vma_find(kmd_, req->stream_addr);
                if (vma) {
                    xring_mali_kmd_bo_t *bo = xring_mali_kmd_bo_find(kmd_, vma->bo_handle);
                    if (bo && bo->os_cookie) {
                        auto *obj = static_cast<MaliBoObj *>(bo->os_cookie);
                        if (obj->desc) {
                            streamDesc = obj->desc;
                            streamDesc->retain();
                            streamBoOff = vma->bo_offset + (req->stream_addr - vma->gpu_va);
                        }
                    }
                }
            }
            uint64_t pgd = xring_mali_lpae_pgd_pa(&asLpae_);
            /* Unlock cliLock_ across submitGroup so a parallel waitGroup never deadlocks on cliLock_ */
            IOLockUnlock(cliLock_);
            IOReturn rc = provider_->submitGroup(clientId_, pgd, grp, req, streamDesc, streamBoOff, rep);
            IOLockLock(cliLock_);
            if (rc == kIOReturnSuccess && (req->flags & XRING_MALI_SUBMIT_FLAG_WAIT_SYNC) && !isBackboardd_) {
                syncAllHostImportedBos(false);
            }
            return rc;
        }
    }
    return kIOReturnNotFound;
}

IOReturn AGXDeviceUserClient::doGroupWait(const XringMaliAbiGroupWait *req, XringMaliAbiGroupWaitReply *rep)
{
    if (!req || !rep || !provider_ || !groups_ || req->reserved != 0u) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < kMaxClientGroups; ++i) {
        if (groups_[i].active && groups_[i].groupId == req->group_id) {
            MaliClientGroup *grp = &groups_[i];
            IOLockUnlock(cliLock_);
            IOReturn rc = provider_->waitGroup(grp, req->subqueue_idx, req->fence, req->timeout_ns, rep);
            IOLockLock(cliLock_);
            lastPreSyncUs_ = 0ULL;
            if (rc == kIOReturnSuccess && !isBackboardd_) {
                syncAllHostImportedBos(false);
            }
            return rc;
        }
    }
    return kIOReturnNotFound;
}

IOReturn AGXDeviceUserClient::doGroupGetState(const XringMaliAbiGroupGetState *req, XringMaliAbiGroupGetStateReply *rep)
{
    if (!req || !rep || !provider_ || !groups_) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < kMaxClientGroups; ++i) {
        if (groups_[i].active && groups_[i].groupId == req->group_id) {
            return provider_->getGroupState(&groups_[i], rep);
        }
    }
    return kIOReturnNotFound;
}

IOReturn AGXDeviceUserClient::doTilerHeapCreate(const XringMaliAbiTilerHeapCreate *req, XringMaliAbiTilerHeapCreateReply *rep)
{
    if (!req || !rep || !tilerHeaps_) return kIOReturnBadArgument;
    if (req->chunk_size < MALI_TILER_HEAP_CHUNK_MIN_SIZE ||
        req->chunk_size > MALI_TILER_HEAP_CHUNK_MAX_SIZE ||
        (req->chunk_size & 4095u) != 0u ||
        req->initial_chunks == 0u || req->max_chunks < req->initial_chunks) {
        return kIOReturnBadArgument;
    }

    int freeIdx = -1;
    for (uint32_t i = 0; i < kMaxClientTilerHeaps; ++i) {
        if (!tilerHeaps_[i].active) { freeIdx = static_cast<int>(i); break; }
    }
    if (freeIdx < 0) return kIOReturnNoResources;

    /* Pre-allocate enough chunks (min(max(initial, 8), max_chunks, 16)) so PanVK renders never hit Tiler OOM */
    uint32_t count = req->initial_chunks;
    if (count < 8u) count = 8u;
    if (count > req->max_chunks) count = req->max_chunks;
    if (count > 16u) count = 16u;
    if (count > MALI_TILER_HEAP_MAX_CHUNKS) count = MALI_TILER_HEAP_MAX_CHUNKS;

    MaliTilerHeap &heap = tilerHeaps_[freeIdx];
    bzero(&heap, sizeof(heap));
    heap.slotIdx   = static_cast<uint32_t>(freeIdx);
    heap.handle    = nextTilerHandle_++;
    heap.chunkSize = req->chunk_size;

    uint64_t baseVa = XRING_MALI_KERN_TILER_VA_BASE + static_cast<uint64_t>(freeIdx) * kClientTilerVaStride;
    heap.ctxGpuVa        = baseVa;
    heap.firstChunkGpuVa = baseVa + 0x10000ULL;

    xring_mali_map_attr_t ncRw = { 1, 1, 0, MALI_MEMATTR_IDX_NON_CACHEABLE, 0 };
    xring_mali_map_attr_t wbRw = { 1, 1, 0, MALI_MEMATTR_IDX_IMPL_DEF, 1 };

    if (!heap.ctxBuf.allocContigWc(XRING_MALI_PAGE_SIZE) ||
        !mapPagesIntoClientLpae(heap.ctxGpuVa, heap.ctxBuf.desc, 0u, heap.ctxBuf.bytes, ncRw)) {
        heap.ctxBuf.release();
        return kIOReturnNoMemory;
    }

    bool ok = true;
    for (uint32_t i = 0; i < count; ++i) {
        if (!heap.chunks[i].allocScatterWc(req->chunk_size)) {
            ok = false;
            break;
        }
        uint64_t chunkVa = heap.firstChunkGpuVa + static_cast<uint64_t>(i) * req->chunk_size;
        if (!mapPagesIntoClientLpae(chunkVa, heap.chunks[i].desc, 0u, heap.chunks[i].bytes, wbRw)) {
            heap.chunks[i].release();
            ok = false;
            break;
        }
        heap.chunkCount = i + 1u;
    }

    heap.active = true;
    if (!ok) {
        destroyTilerHeapLocked(heap);
        return kIOReturnNoMemory;
    }

    /* Link chunk headers: word 0 of chunk[i] = encode_chunk_ptr(chunk[i+1].va, chunk_size); last = 0 */
    for (uint32_t i = 0; i < heap.chunkCount; ++i) {
        uint64_t nextVa = (i + 1u < heap.chunkCount)
                              ? (heap.firstChunkGpuVa + static_cast<uint64_t>(i + 1u) * req->chunk_size)
                              : 0ULL;
        uint64_t hdrWord0 = xring_mali_tiler_encode_chunk_ptr(nextVa, req->chunk_size);
        IOMemoryMap *kmap = heap.chunks[i].desc->createMappingInTask(
            kernel_task, 0, static_cast<IOOptionBits>(kIOMapAnywhere | kIOMapWriteCombineCache));
        if (!kmap || !kmap->getVirtualAddress()) {
            if (kmap) kmap->release();
            destroyTilerHeapLocked(heap);
            return kIOReturnNoMemory;
        }
        auto *hdr = reinterpret_cast<volatile uint64_t *>(kmap->getVirtualAddress());
        bzero(const_cast<uint64_t *>(hdr), MALI_TILER_HEAP_CHUNK_HDR_SIZE);
        hdr[0] = hdrWord0;
        dsbOshSt();
        kmap->release();
    }

    if (provider_) provider_->flushClientAsIfResident(clientId_, false);
    rep->handle = heap.handle;
    rep->tiler_heap_ctx_gpu_va = heap.ctxGpuVa;
    rep->first_heap_chunk_gpu_va = heap.firstChunkGpuVa;
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doTilerHeapDestroy(const XringMaliAbiTilerHeapDestroy *req)
{
    if (!req || !tilerHeaps_) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < kMaxClientTilerHeaps; ++i) {
        if (tilerHeaps_[i].active && tilerHeaps_[i].handle == req->handle) {
            destroyTilerHeapLocked(tilerHeaps_[i]);
            return kIOReturnSuccess;
        }
    }
    return kIOReturnNotFound;
}

IOReturn AGXDeviceUserClient::doQueueCreate(const XringMaliAbiQueueCreate *req, XringMaliAbiQueueCreateReply *rep)
{
    if (!req || !rep || !provider_) return kIOReturnBadArgument;
    if (req->ring_bytes < 4096u || req->ring_bytes > 65536u ||
        (req->ring_bytes & (req->ring_bytes - 1u)) != 0u ||
        req->priority > 15u || (req->ring_gpu_va & 4095ULL) != 0ULL) {
        return kIOReturnBadArgument;
    }
    if (!xring_mali_kmd_vma_find(kmd_, req->ring_gpu_va)) return kIOReturnNotFound;

    MaliClientQueue *slot = nullptr;
    for (uint32_t i = 0; i < kMaxClientQueues; ++i) {
        if (!queues_[i].active) { slot = &queues_[i]; break; }
    }
    if (!slot) return kIOReturnNoResources;

    IOReturn rc = provider_->createHwQueue(clientId_, xring_mali_lpae_pgd_pa(&asLpae_),
                                           req->ring_bytes, req->priority, req->ring_gpu_va, slot);
    if (rc != kIOReturnSuccess) return rc;

    rep->queue_id    = slot->queueId;
    rep->csg_slot    = slot->csgSlot;
    rep->cs_slot     = slot->csSlot;
    rep->doorbell_nr = slot->dbNr;
    rep->as_nr       = slot->asNr;
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doQueueDestroy(const XringMaliAbiQueueDestroy *req)
{
    if (!req || !provider_) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < kMaxClientQueues; ++i) {
        if (queues_[i].active && queues_[i].queueId == req->queue_id) {
            provider_->destroyHwQueue(&queues_[i]);
            return kIOReturnSuccess;
        }
    }
    return kIOReturnNotFound;
}

IOReturn AGXDeviceUserClient::doSubmitCs(const XringMaliAbiSubmitCs *req, XringMaliAbiSubmitCsReply *rep)
{
    if (!req || !rep || !provider_) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < kMaxClientQueues; ++i) {
        if (queues_[i].active && queues_[i].queueId == req->queue_id) {
            return provider_->submitHwQueue(&queues_[i], req, rep);
        }
    }
    return kIOReturnNotFound;
}

IOReturn AGXDeviceUserClient::doWaitSync(const XringMaliAbiWaitSync *req, XringMaliAbiWaitSyncReply *rep)
{
    if (!req || !rep || !provider_) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < kMaxClientQueues; ++i) {
        if (queues_[i].active && queues_[i].lastFence >= req->fence) {
            MaliClientQueue *q = &queues_[i];
            IOLockUnlock(cliLock_);
            IOReturn rc = provider_->waitHwQueue(q, req->fence, req->timeout_ns, &rep->completed_fence);
            IOLockLock(cliLock_);
            return rc;
        }
    }
    return kIOReturnNotFound;
}

IOReturn AGXDeviceUserClient::handleMethod(uint32_t selector, const void *inBuf, size_t inSize,
                                           void *outBuf, size_t outSize)
{
    if (handoffOnly_) return kIOReturnUnsupported;
    if (!provider_ || !cliLock_ || !kmd_) return kIOReturnNotReady;
    IOLockLock(cliLock_);
    IOReturn rc = kIOReturnUnsupported;
    switch (selector) {
        case XRING_MALI_METHOD_QUERY_DEVICE_INFO:
            if (outSize == sizeof(XringMaliAbiDeviceInfo))
                rc = provider_->queryDeviceInfo(static_cast<XringMaliAbiDeviceInfo *>(outBuf));
            break;
        case XRING_MALI_METHOD_BO_ALLOC:
            if (inSize == sizeof(XringMaliAbiBoAlloc) && outSize == sizeof(XringMaliAbiBoAllocReply))
                rc = doBoAlloc(static_cast<const XringMaliAbiBoAlloc *>(inBuf),
                               static_cast<XringMaliAbiBoAllocReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_BO_FREE:
            if (inSize == sizeof(XringMaliAbiBoFree))
                rc = doBoFree(static_cast<const XringMaliAbiBoFree *>(inBuf));
            break;
        case XRING_MALI_METHOD_BO_CPU_MAP:
            if (inSize == sizeof(XringMaliAbiBoCpuMap) && outSize == sizeof(XringMaliAbiBoCpuMapReply))
                rc = doBoCpuMap(static_cast<const XringMaliAbiBoCpuMap *>(inBuf),
                                static_cast<XringMaliAbiBoCpuMapReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_BO_CPU_UNMAP:
            if (inSize == sizeof(XringMaliAbiBoCpuUnmap))
                rc = doBoCpuUnmap(static_cast<const XringMaliAbiBoCpuUnmap *>(inBuf));
            break;
        case XRING_MALI_METHOD_VM_MAP:
            if (inSize == sizeof(XringMaliAbiVmMap) && outSize == sizeof(XringMaliAbiVmMapReply))
                rc = doVmMap(static_cast<const XringMaliAbiVmMap *>(inBuf),
                             static_cast<XringMaliAbiVmMapReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_VM_UNMAP:
            if (inSize == sizeof(XringMaliAbiVmUnmap))
                rc = doVmUnmap(static_cast<const XringMaliAbiVmUnmap *>(inBuf));
            break;
        case XRING_MALI_METHOD_QUEUE_CREATE:
            if (inSize == sizeof(XringMaliAbiQueueCreate) && outSize == sizeof(XringMaliAbiQueueCreateReply))
                rc = doQueueCreate(static_cast<const XringMaliAbiQueueCreate *>(inBuf),
                                   static_cast<XringMaliAbiQueueCreateReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_QUEUE_DESTROY:
            if (inSize == sizeof(XringMaliAbiQueueDestroy))
                rc = doQueueDestroy(static_cast<const XringMaliAbiQueueDestroy *>(inBuf));
            break;
        case XRING_MALI_METHOD_SUBMIT_CS:
            if (inSize == sizeof(XringMaliAbiSubmitCs) && outSize == sizeof(XringMaliAbiSubmitCsReply))
                rc = doSubmitCs(static_cast<const XringMaliAbiSubmitCs *>(inBuf),
                                static_cast<XringMaliAbiSubmitCsReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_WAIT_SYNC:
            if (inSize == sizeof(XringMaliAbiWaitSync) && outSize == sizeof(XringMaliAbiWaitSyncReply))
                rc = doWaitSync(static_cast<const XringMaliAbiWaitSync *>(inBuf),
                                static_cast<XringMaliAbiWaitSyncReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_GET_STATUS:
            if (outSize == sizeof(XringMaliAbiStatus))
                rc = provider_->getStatus(static_cast<XringMaliAbiStatus *>(outBuf));
            break;
        case XRING_MALI_METHOD_BO_IMPORT:
            if (inSize == sizeof(XringMaliAbiBoImport) && outSize == sizeof(XringMaliAbiBoAllocReply))
                rc = doBoImport(static_cast<const XringMaliAbiBoImport *>(inBuf),
                                static_cast<XringMaliAbiBoAllocReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_GROUP_CREATE:
            if (inSize == sizeof(XringMaliAbiGroupCreate) && outSize == sizeof(XringMaliAbiGroupCreateReply))
                rc = doGroupCreate(static_cast<const XringMaliAbiGroupCreate *>(inBuf),
                                   static_cast<XringMaliAbiGroupCreateReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_GROUP_DESTROY:
            if (inSize == sizeof(XringMaliAbiGroupDestroy))
                rc = doGroupDestroy(static_cast<const XringMaliAbiGroupDestroy *>(inBuf));
            break;
        case XRING_MALI_METHOD_GROUP_SUBMIT:
            if (inSize == sizeof(XringMaliAbiGroupSubmit) && outSize == sizeof(XringMaliAbiGroupSubmitReply))
                rc = doGroupSubmit(static_cast<const XringMaliAbiGroupSubmit *>(inBuf),
                                   static_cast<XringMaliAbiGroupSubmitReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_GROUP_WAIT:
            if (inSize == sizeof(XringMaliAbiGroupWait) && outSize == sizeof(XringMaliAbiGroupWaitReply))
                rc = doGroupWait(static_cast<const XringMaliAbiGroupWait *>(inBuf),
                                 static_cast<XringMaliAbiGroupWaitReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_GROUP_GET_STATE:
            if (inSize == sizeof(XringMaliAbiGroupGetState) && outSize == sizeof(XringMaliAbiGroupGetStateReply))
                rc = doGroupGetState(static_cast<const XringMaliAbiGroupGetState *>(inBuf),
                                     static_cast<XringMaliAbiGroupGetStateReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_TILER_HEAP_CREATE:
            if (inSize == sizeof(XringMaliAbiTilerHeapCreate) && outSize == sizeof(XringMaliAbiTilerHeapCreateReply))
                rc = doTilerHeapCreate(static_cast<const XringMaliAbiTilerHeapCreate *>(inBuf),
                                       static_cast<XringMaliAbiTilerHeapCreateReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_TILER_HEAP_DESTROY:
            if (inSize == sizeof(XringMaliAbiTilerHeapDestroy))
                rc = doTilerHeapDestroy(static_cast<const XringMaliAbiTilerHeapDestroy *>(inBuf));
            break;
        case XRING_MALI_METHOD_GET_TIMESTAMP:
            if (outSize == sizeof(XringMaliAbiTimestampReply))
                rc = provider_->getTimestamp(static_cast<XringMaliAbiTimestampReply *>(outBuf));
            break;
        case XRING_MALI_METHOD_BO_CPU_SYNC:
            if (inSize == sizeof(XringMaliAbiBoCpuSync))
                rc = doBoCpuSync(static_cast<const XringMaliAbiBoCpuSync *>(inBuf));
            break;
        default:
            rc = kIOReturnUnsupported;
            break;
    }
    IOLockUnlock(cliLock_);
    return rc;
}

IOReturn AGXDeviceUserClient::dispatchAction(OSObject *target, void *, IOExternalMethodArguments *args)
{
    auto *cli = OSDynamicCast(AGXDeviceUserClient, target);
    if (!cli || !args) return kIOReturnBadArgument;
    return cli->handleMethod(args->selector, args->structureInput, args->structureInputSize,
                             args->structureOutput, args->structureOutputSize);
}

IOReturn AGXDeviceUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
                                             IOExternalMethodDispatch *, OSObject *target, void *reference)
{
    if (selector == XRING_MALI_METHOD_SCANOUT_WRITE_BEGIN || selector == XRING_MALI_METHOD_SCANOUT_WRITE_END || selector == 25u || selector == 26u) {
        if (!gMaliScanoutLock || handoffOnly_ || !task_ || task_ != current_task())
            return kIOReturnNotPermitted;
        if (!arguments || !arguments->structureInput || arguments->structureOutputSize)
            return kIOReturnBadArgument;
        const size_t size = arguments->structureInputSize;
        if (selector == 25u) {
            if (size < sizeof(uint64_t) || (size % sizeof(uint64_t)) != 0u) return kIOReturnBadArgument;
            const auto *words = static_cast<const uint64_t *>(arguments->structureInput);
            const uint64_t count = words[0];
            if (count == 0u || count > 32u || size != (1u + count) * sizeof(uint64_t)) return kIOReturnBadArgument;
            return syncWrittenNonScanoutAliases(task_, words + 1u, static_cast<uint32_t>(count));
        }
        if (selector == 26u) {
            if (size < sizeof(uint64_t) || (size % sizeof(uint64_t)) != 0u) return kIOReturnBadArgument;
            const auto *words = static_cast<const uint64_t *>(arguments->structureInput);
            const uint64_t count = words[0];
            if (count == 0u || count > 64u || size != (1u + count) * sizeof(uint64_t)) return kIOReturnBadArgument;
            return syncDirtyAliases(task_, words + 1u, static_cast<uint32_t>(count));
        }
        if (selector == XRING_MALI_METHOD_SCANOUT_WRITE_BEGIN) {
            if (size <= sizeof(XringMaliAbiScanoutWriteBegin)) return kIOReturnBadArgument;
            const auto *begin = static_cast<const XringMaliAbiScanoutWriteBegin *>(arguments->structureInput);
            const size_t listSize = size - sizeof(*begin);
            if (begin->reserved || !begin->command || listSize % sizeof(uint64_t) ||
                begin->alias_count != listSize / sizeof(uint64_t))
                return kIOReturnBadArgument;
            const auto *aliases = reinterpret_cast<const uint64_t *>(begin + 1);
            return beginScanoutWrite(this, task_, begin->command, aliases, begin->alias_count, scanoutClosing_);
        }
        if (size != sizeof(XringMaliAbiScanoutWriteEnd)) return kIOReturnBadArgument;
        const auto *end = static_cast<const XringMaliAbiScanoutWriteEnd *>(arguments->structureInput);
        if (end->reserved || !end->command) return kIOReturnBadArgument;
        return endScanoutWrites(this, end->command, end->gpu_status == 4u, scanoutClosing_);
    }
    /* Sandbox-resilient 'NTNL' tunnel: {0x4E544E4C, method, payload...} over any admitted selector */
    if (arguments && arguments->structureInput && arguments->structureInputSize >= 8u &&
        static_cast<const uint32_t *>(arguments->structureInput)[0] == XRING_MALI_TUNNEL_MAGIC) {
        const uint32_t *hdr = static_cast<const uint32_t *>(arguments->structureInput);
        if (hdr[1] == XRING_MALI_TUNNEL_PROBE) {
            xring_mali_metal_diag.probes = xring_mali_metal_diag.probes + 1u;
            return kIOReturnSuccess;
        }
        xring_mali_metal_diag.tunnel_calls = xring_mali_metal_diag.tunnel_calls + 1u;
        return handleMethod(hdr[1],
                            reinterpret_cast<const uint8_t *>(arguments->structureInput) + 8u,
                            arguments->structureInputSize - 8u,
                            arguments->structureOutput,
                            arguments->structureOutputSize);
    }

    static const IOExternalMethodDispatch kDispatchTable[XRING_MALI_METHOD_BO_CPU_SYNC] = {
        { &dispatchAction, 0, 0,                                    0, sizeof(XringMaliAbiDeviceInfo) },        /* 1 */
        { &dispatchAction, 0, sizeof(XringMaliAbiBoAlloc),          0, sizeof(XringMaliAbiBoAllocReply) },      /* 2 */
        { &dispatchAction, 0, sizeof(XringMaliAbiBoFree),           0, 0 },                                     /* 3 */
        { &dispatchAction, 0, sizeof(XringMaliAbiBoCpuMap),         0, sizeof(XringMaliAbiBoCpuMapReply) },     /* 4 */
        { &dispatchAction, 0, sizeof(XringMaliAbiBoCpuUnmap),       0, 0 },                                     /* 5 */
        { &dispatchAction, 0, sizeof(XringMaliAbiVmMap),            0, sizeof(XringMaliAbiVmMapReply) },        /* 6 */
        { &dispatchAction, 0, sizeof(XringMaliAbiVmUnmap),          0, 0 },                                     /* 7 */
        { &dispatchAction, 0, sizeof(XringMaliAbiQueueCreate),      0, sizeof(XringMaliAbiQueueCreateReply) },  /* 8 */
        { &dispatchAction, 0, sizeof(XringMaliAbiQueueDestroy),     0, 0 },                                     /* 9 */
        { &dispatchAction, 0, sizeof(XringMaliAbiSubmitCs),         0, sizeof(XringMaliAbiSubmitCsReply) },     /* 10 */
        { &dispatchAction, 0, sizeof(XringMaliAbiWaitSync),         0, sizeof(XringMaliAbiWaitSyncReply) },     /* 11 */
        { &dispatchAction, 0, 0,                                    0, sizeof(XringMaliAbiStatus) },            /* 12 */
        { &dispatchAction, 0, sizeof(XringMaliAbiBoImport),         0, sizeof(XringMaliAbiBoAllocReply) },      /* 13 */
        { &dispatchAction, 0, sizeof(XringMaliAbiGroupCreate),      0, sizeof(XringMaliAbiGroupCreateReply) },  /* 14 */
        { &dispatchAction, 0, sizeof(XringMaliAbiGroupDestroy),     0, 0 },                                     /* 15 */
        { &dispatchAction, 0, sizeof(XringMaliAbiGroupSubmit),      0, sizeof(XringMaliAbiGroupSubmitReply) },  /* 16 */
        { &dispatchAction, 0, sizeof(XringMaliAbiGroupWait),        0, sizeof(XringMaliAbiGroupWaitReply) },    /* 17 */
        { &dispatchAction, 0, sizeof(XringMaliAbiGroupGetState),    0, sizeof(XringMaliAbiGroupGetStateReply) },/* 18 */
        { &dispatchAction, 0, sizeof(XringMaliAbiTilerHeapCreate),  0, sizeof(XringMaliAbiTilerHeapCreateReply)},/* 19 */
        { &dispatchAction, 0, sizeof(XringMaliAbiTilerHeapDestroy), 0, 0 },                                     /* 20 */
        { &dispatchAction, 0, 0,                                    0, sizeof(XringMaliAbiTimestampReply) },    /* 21 */
        { &dispatchAction, 0, sizeof(XringMaliAbiBoCpuSync),        0, 0 },                                     /* 22 */
    };
    if (selector < 1u || selector > XRING_MALI_METHOD_BO_CPU_SYNC) return kIOReturnUnsupported;
    return IOUserClient::externalMethod(
        selector, arguments, const_cast<IOExternalMethodDispatch *>(&kDispatchTable[selector - 1u]),
        target ? target : this, reference);
}

/* =========================================================================
 * AGXAccelerator Callbacks & Telemetry Markers (called by XringMaliAccelerator.cpp)
 * ========================================================================= */

extern "C" bool xring_mali_scanout_init()
{
    gMaliScanoutLock = IOLockAlloc();
    gMaliDpuFenceLock = IOSimpleLockAlloc();
    violin_dpu_fence_v3_init(&gMaliDpuFence);
    return gMaliScanoutLock != nullptr && gMaliDpuFenceLock != nullptr;
}

extern "C" void xring_mali_dpu_pre_arm(uint64_t next_pa)
{
    if (!gMaliDpuFenceLock || next_pa == 0ULL) return;
    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gMaliDpuFenceLock);
    (void)violin_dpu_fence_v3_pre_arm(&gMaliDpuFence, next_pa);
    const uint64_t preArms = gMaliDpuFence.pre_arm_count;
    IOSimpleLockUnlockEnableInterrupt(gMaliDpuFenceLock, istate);
    __atomic_store_n(&xring_mali_dpu_fence_pre_arms, preArms, __ATOMIC_RELAXED);
}

extern "C" void xring_mali_dpu_cancel_pre_arm(void)
{
    if (!gMaliDpuFenceLock) return;
    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gMaliDpuFenceLock);
    const bool cleared = violin_dpu_fence_v3_cancel_offered(&gMaliDpuFence);
    IOSimpleLockUnlockEnableInterrupt(gMaliDpuFenceLock, istate);
    if (cleared) {
        __asm__ volatile("sev" ::: "memory");
        thread_wakeup(static_cast<event_t>(&gMaliDpuFenceEvent));
    }
}

extern "C" void xring_mali_dpu_arm_pending(uint64_t next_pa, uint64_t arm_seq)
{
    if (!gMaliDpuFenceLock) return;
    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gMaliDpuFenceLock);
    const bool promoted = violin_dpu_fence_v3_arm_pending(&gMaliDpuFence, next_pa, arm_seq);
    const uint64_t arms = gMaliDpuFence.arm_count;
    const uint64_t latches = gMaliDpuFence.latch_count;
    IOSimpleLockUnlockEnableInterrupt(gMaliDpuFenceLock, istate);
    __atomic_store_n(&xring_mali_dpu_fence_arms, arms, __ATOMIC_RELAXED);
    if (promoted) {
        __atomic_store_n(&xring_mali_dpu_fence_latches, latches, __ATOMIC_RELAXED);
        __asm__ volatile("sev" ::: "memory");
        thread_wakeup(static_cast<event_t>(&gMaliDpuFenceEvent));
    }
}

extern "C" void xring_mali_dpu_on_latch(uint64_t latched_seq)
{
    if (!gMaliDpuFenceLock) return;
    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gMaliDpuFenceLock);
    const bool latched = violin_dpu_fence_v3_on_latch(&gMaliDpuFence, latched_seq);
    const uint64_t latches = gMaliDpuFence.latch_count;
    IOSimpleLockUnlockEnableInterrupt(gMaliDpuFenceLock, istate);
    if (latched) {
        __atomic_store_n(&xring_mali_dpu_fence_latches, latches, __ATOMIC_RELAXED);
        __asm__ volatile("sev" ::: "memory");
        thread_wakeup(static_cast<event_t>(&gMaliDpuFenceEvent));
    }
}

extern "C" void xring_mali_dpu_clear_pins(void)
{
    if (!gMaliDpuFenceLock) return;
    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gMaliDpuFenceLock);
    violin_dpu_fence_v3_clear(&gMaliDpuFence);
    IOSimpleLockUnlockEnableInterrupt(gMaliDpuFenceLock, istate);
    __asm__ volatile("sev" ::: "memory");
    thread_wakeup(static_cast<event_t>(&gMaliDpuFenceEvent));
}

extern "C" uint64_t xring_mali_inflight_elapsed_us(void)
{
    if (__atomic_load_n(&xring_mali_inflight_count, __ATOMIC_ACQUIRE) == 0u) {
        return 0ULL;
    }
    const uint64_t start = __atomic_load_n(&xring_mali_inflight_start_us, __ATOMIC_ACQUIRE);
    if (start == 0ULL) return 0ULL;
    const uint64_t cur = nowUs();
    if (cur <= start) return 0ULL;
    const uint64_t diff = cur - start;
    return (diff > 2000000ULL) ? 2000000ULL : diff;
}

extern "C" void xring_mali_scanout_read_begin(IOMemoryDescriptor *memory)
{
    IOByteCount segmentLength = 0;
    const auto page = memory->getPhysicalSegment(0, &segmentLength, kIOMemoryMapperNone);
    IOLockLock(gMaliScanoutLock);
    gMaliScanoutReader = page;
    for (auto *bo = gMaliScanoutImports; bo; bo = bo->scanoutNext) {
        if (bo->scanoutPage == page &&
            p6_mali_can_participate_in_write_or_scanout(bo->isReadOnly)) {
            bo->isRealDisplayScanout = true;
        }
    }
    IOLockUnlock(gMaliScanoutLock);
}

static volatile uint64_t gMaliScanoutLastSeq = 0ULL;
static volatile uint32_t gMaliScanoutLastBackboarddGpu = 0u;
static volatile uint32_t gMaliScanoutLastCpuDirtied = 0u;

extern "C" uint64_t xring_mali_scanout_last_seq(void)
{
    return __atomic_load_n(&gMaliScanoutLastSeq, __ATOMIC_ACQUIRE);
}

extern "C" bool xring_mali_scanout_last_is_backboardd_gpu(void)
{
    return __atomic_load_n(&gMaliScanoutLastBackboarddGpu, __ATOMIC_ACQUIRE) != 0u;
}

extern "C" bool xring_mali_scanout_last_cpu_dirtied(void)
{
    return __atomic_load_n(&gMaliScanoutLastCpuDirtied, __ATOMIC_ACQUIRE) != 0u;
}

extern "C" bool xring_mali_scanout_read_wait()
{
    IOLockLock(gMaliScanoutLock);
    while (pendingScanoutWrite(gMaliScanoutReader))
        IOLockSleep(gMaliScanoutLock, &gMaliScanoutWrites, THREAD_UNINT);
    bool ready = true;
    uint64_t sequence = 0;
    bool anyCpuDirtied = false;
    for (auto *bo = gMaliScanoutImports; bo; bo = bo->scanoutNext) {
        if (bo->scanoutPage == gMaliScanoutReader) {
            if (bo->cpuDirtied) anyCpuDirtied = true;
            if (bo->scanoutSequence > sequence) {
                sequence = bo->scanoutSequence;
                ready = !bo->scanoutFailed;
            }
        }
    }
    bool hasBbOwner = false;
    if (ready && sequence > 0ULL && !anyCpuDirtied) {
        for (auto *bo = gMaliScanoutImports; bo; bo = bo->scanoutNext) {
            if (bo->scanoutPage == gMaliScanoutReader && bo->scanoutSequence == sequence &&
                bo->isBackboarddOwner && bo->isRealDisplayScanout && !bo->scanoutFailed) {
                hasBbOwner = true;
                break;
            }
        }
    }
    if (ready && sequence > 0ULL && !hasBbOwner) {
        if (anyCpuDirtied) {
            __atomic_fetch_add(&xring_mali_v24_cd_blocks, 1ULL, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&xring_mali_v24_nb_blocks, 1ULL, __ATOMIC_RELAXED);
        }
    }
    __atomic_store_n(&gMaliScanoutLastSeq, ready ? sequence : 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&gMaliScanoutLastBackboarddGpu, hasBbOwner ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gMaliScanoutLastCpuDirtied, anyCpuDirtied ? 1u : 0u, __ATOMIC_RELEASE);
    gMaliScanoutReading = ready;
    if (!ready) {
        IOLockWakeup(gMaliScanoutLock, &gMaliScanoutReader, false);
    }
    IOLockUnlock(gMaliScanoutLock);
    return ready;
}

extern "C" void xring_mali_scanout_read_end()
{
    IOLockLock(gMaliScanoutLock);
    gMaliScanoutReading = false;
    gMaliScanoutReader = 0;
    IOLockWakeup(gMaliScanoutLock, &gMaliScanoutReader, false);
    IOLockUnlock(gMaliScanoutLock);
}

extern "C" void xring_mali_note_property_read(const char *key)
{
    xring_mali_metal_diag.prop_reads = xring_mali_metal_diag.prop_reads + 1u;
    if (key && strcmp(key, "MetalPluginName") == 0) {
        xring_mali_metal_diag.name_reads = xring_mali_metal_diag.name_reads + 1u;
        proc_selfname(xring_mali_metal_diag.last_asker, sizeof(xring_mali_metal_diag.last_asker));
    }
}

extern "C" IOReturn xring_mali_accel_new_user_client(
    IOService *provider, task_t owningTask, void *securityID,
    UInt32 type, OSDictionary *properties, IOUserClient **handler)
{
    if (handler) *handler = nullptr;
    if (!handler || !gMaliService || gMaliService->isShuttingDown()) return kIOReturnNotReady;

    /* Progress markers & text telemetry rows (0x4147xxxx, xxxx != 0) */
    if ((type >> 16u) == XRING_MALI_PLUGIN_OPEN_TYPE && (type & 0xFFFFu) != 0u) {
        const uint32_t value = type & 0xFFFFu;
        if (value >= 0x8000u) {
            static uint32_t row = 32u, len = 0u;
            if (value >= 0xC000u) {
                row = value & 0x3Fu;
                len = 0u;
                if (row < 32u) bzero(xring_mali_metal_rows[row], sizeof(xring_mali_metal_rows[row]));
                xring_mali_metal_rows_seq = xring_mali_metal_rows_seq + 1u;
            } else if (row < 32u) {
                const char pair[2] = { static_cast<char>((value >> 7u) & 0x7Fu), static_cast<char>(value & 0x7Fu) };
                for (unsigned i = 0; i < 2u; ++i) {
                    if (pair[i] && len < sizeof(xring_mali_metal_rows[row]) - 1u) {
                        xring_mali_metal_rows[row][len++] = pair[i];
                    }
                }
            }
            return kIOReturnUnsupported;
        }
        if (value >= 0x7000u && value < 0x8000u) {
            static uint32_t lineLen = 0u;
            static char *linePtr = xring_mali_metal_diag.report2;
            if (value == 0x7FFFu || value == 0x7FFEu) {
                if (lineLen > 0u && linePtr) {
                    char who[20] = {};
                    proc_selfname(who, sizeof(who));
                    kprintf("[VIOLIN_METAL_MSG] %s: %s\n", who, linePtr);
                }
                linePtr = (value == 0x7FFFu) ? xring_mali_metal_diag.report2 : xring_mali_metal_diag.report;
                bzero(linePtr, sizeof(xring_mali_metal_diag.report));
                lineLen = 0u;
            } else if (value < 0x7100u && lineLen < sizeof(xring_mali_metal_diag.report) - 1u) {
                linePtr[lineLen++] = static_cast<char>(value & 0xFFu);
                linePtr[lineLen] = '\0';
            }
            return kIOReturnUnsupported;
        }
        uint32_t slot = xring_mali_metal_diag.marks_total & 15u;
        xring_mali_metal_diag.marks[slot] = value;
        xring_mali_metal_diag.last_mark = value;
        xring_mali_metal_diag.marks_total = xring_mali_metal_diag.marks_total + 1u;
        if (value == 1u) {
            proc_selfname(xring_mali_metal_diag.last_starter, sizeof(xring_mali_metal_diag.last_starter));
        }
        return kIOReturnUnsupported;
    }

    if (type == XRING_MALI_HANDOFF_OPEN_TYPE) {
        auto *cli = new AGXDeviceUserClient;
        if (!cli) return kIOReturnNoMemory;
        cli->setHandoffOnly();
        if (!cli->initWithTask(owningTask, securityID, type, properties) ||
            !cli->attach(provider) || !cli->start(provider)) {
            cli->detach(provider);
            cli->release();
            return kIOReturnNoResources;
        }
        *handler = cli;
        return kIOReturnSuccess;
    }

    if (type != XRING_MALI_PLUGIN_OPEN_TYPE) {
        xring_mali_metal_diag.foreign_opens = xring_mali_metal_diag.foreign_opens + 1u;
        xring_mali_metal_diag.foreign_type = type;
        return kIOReturnUnsupported;
    }

    proc_selfname(xring_mali_metal_diag.last_opener, sizeof(xring_mali_metal_diag.last_opener));
    auto *cli = new AGXDeviceUserClient;
    if (!cli) return kIOReturnNoMemory;
    cli->setMaliProvider(gMaliService);
    if (!cli->initWithTask(owningTask, securityID, type, properties)) {
        cli->release();
        xring_mali_metal_diag.busy = xring_mali_metal_diag.busy + 1u;
        return kIOReturnNoResources;
    }
    if (!cli->attach(provider) || !cli->start(provider)) {
        cli->detach(provider);
        cli->release();
        xring_mali_metal_diag.busy = xring_mali_metal_diag.busy + 1u;
        return kIOReturnNoResources;
    }
    cli->setProperty("NativeSandboxGrant", kOSBooleanTrue);
    xring_mali_metal_diag.grants = xring_mali_metal_diag.grants + 1u;
    xring_mali_metal_diag.opens = xring_mali_metal_diag.opens + 1u;
    __atomic_add_fetch(&xring_mali_clients, 1u, __ATOMIC_RELAXED);
    *handler = cli;
    return kIOReturnSuccess;
}

/* =========================================================================
 * Public C Entry Points (called from ViolinStage9BCoordinator)
 * ========================================================================= */

extern "C" void xring_mali_csf_start(IOService *nub)
{
    if (gMaliService != nullptr) return;

    IOService *parent = nub ? nub->getProvider() : nullptr;
    if (!parent) parent = IOService::getPlatform();
    if (!parent) {
        kprintf("[XRING_MALI] FAIL: no parent IOService for XringMaliCsf\n");
        return;
    }

    auto *svc = new XringMaliCsf;
    if (!svc) {
        kprintf("[XRING_MALI] FAIL: alloc XringMaliCsf failed\n");
        return;
    }
    if (!svc->init() || !svc->attach(parent) || !svc->start(parent)) {
        svc->detach(parent);
        svc->release();
        kprintf("[XRING_MALI] FAIL: XringMaliCsf attach/start failed\n");
        return;
    }
    gMaliService = svc;
    svc->launchLiveHwBringup();
}

extern "C" void xring_mali_csf_prepare_reboot(void)
{
    if (gMaliService != nullptr) {
        gMaliService->prepareReboot();
    }
}
