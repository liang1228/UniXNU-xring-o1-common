// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringMaliCsf.cpp — XNU arm64e IOKit KMD v2 for Xiaomi Pad 7S Pro (violin / XRING O1)
 * Immortalis-G925 MC16 (Mali CSF Arch v13 / Krake).
 *
 * Stage-9B-3 Capabilities:
 *   - Reuses freestanding Host-TDD-tested pure C11 cores:
 *       XringMaliCsfRegs.h, XringMaliCsfCore.c, XringMaliCsfKmdCore.c, XringMaliCsfABI.h
 *   - OEM firmware (mali_csffw.bin) is NEVER stored in Git; linked from build-local
 *     /opt/unixnu-out/ via strong MaliCsfFwBlob.o overriding weak 0-byte fallback symbols.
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
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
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

extern "C" {
void kprintf(const char *fmt, ...);
void proc_selfname(char *buf, int size);
void flush_dcache64(addr64_t addr, unsigned count, int phys);

/* Late-initialized AGXAccelerator symbols from XringMaliAccelerator.late.o */
void xring_mali_accelerator_static_init(void) __asm__("__GLOBAL__sub_I_XringMaliAccelerator.cpp");
IOService *xring_mali_accelerator_allocate(void);
unsigned xring_mali_accelerator_instance_size(void);

/* Weak OEM CSF firmware fallback overridden by build-local MaliCsfFwBlob.o in /opt/unixnu-out/ */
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

    static void flushPageCb(void *, uint8_t *cpu)
    {
        dcacheCivacRange(cpu, XRING_MALI_PAGE_SIZE);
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
};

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

static void trackScanoutImport(MaliBoObj *bo, task_t task, uint64_t alias)
{
    if (!gMaliScanoutLock || bo->isReadOnly) return;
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
    while (*slot != bo) slot = &(*slot)->scanoutNext;
    *slot = bo->scanoutNext;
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
            if (bo->scanoutTask == task && bo->scanoutAlias == aliases[i]) break;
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
        while (!closing && gMaliScanoutReading && writesScanoutPage(write, gMaliScanoutReader)) {
            if (IOLockSleep(gMaliScanoutLock, &gMaliScanoutReader, THREAD_ABORTSAFE) != THREAD_AWAKENED) {
                result = kIOReturnAborted;
                break;
            }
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
    if (!command) {
        closing = true;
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
                bo->scanoutSequence = write->sequence;
                bo->scanoutFailed = !completed;
            }
        }
        *slot = write->next;
        IODeleteData(write->pages, uint64_t, write->count);
        IODeleteData(write, MaliScanoutWrite, 1);
    }
    if (found) IOLockWakeup(gMaliScanoutLock, &gMaliScanoutWrites, false);
    IOLockUnlock(gMaliScanoutLock);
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
    void evictCsgSlotLocked(uint32_t csgSlot, bool waitDrain);
    IOReturn ensureClientAsLocked(uint64_t clientId, uint64_t pgdPa, uint32_t *asNrOut);
    IOReturn ensureGroupResidentLocked(uint64_t clientId, uint64_t pgdPa, MaliClientGroup *grp);
    void checkGroupFaultsLocked(MaliClientGroup *grp);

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
    void unmapPagesFromClientLpae(uint64_t gpuVa, uint64_t size);
    void syncAllHostImportedBos();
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
    maliGpu_.wr64(MALI_AS_LOCKADDR_LO(asNr), 0x2FULL);
    maliGpu_.wr32(MALI_AS_COMMAND(asNr), MALI_AS_CMD_LOCK);
    int rcLock = maliWaitAsIdleLocked(asNr, false);
    if (rcLock != 0) return rcLock;

    maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED);
    uint32_t gpuCmd = flushMem ? MALI_GPU_CMD_CACHE_CLN_INV_L2_LSC : MALI_GPU_CMD_CACHE_CLN_INV_L2;
    maliGpu_.wr32(MALI_REG_GPU_COMMAND, gpuCmd);

    int rcFlush = -3;
    for (uint32_t i = 0; i < 50000u; ++i) {
        if (maliGpu_.rd32(MALI_REG_GPU_IRQ_RAWSTAT) & MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED) {
            maliGpu_.wr32(MALI_REG_GPU_IRQ_CLEAR, MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED);
            rcFlush = 0;
            break;
        }
        IODelay(1u);
    }

    maliGpu_.wr32(MALI_AS_COMMAND(asNr), MALI_AS_CMD_UNLOCK);
    int rcUnlock = maliWaitAsIdleLocked(asNr, false);
    return (rcFlush != 0) ? rcFlush : rcUnlock;
}

int XringMaliCsf::maliDisableAsLocked(uint32_t asNr)
{
    maliGpu_.wr64(MALI_AS_TRANSTAB_LO(asNr), 0ULL);
    maliGpu_.wr64(MALI_AS_TRANSCFG_LO(asNr), MALI_AS_TRANSCFG_UNMAPPED);
    maliGpu_.wr32(MALI_AS_COMMAND(asNr), MALI_AS_CMD_UPDATE);
    return maliWaitAsIdleLocked(asNr, false);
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
    if (as0On_) (void)maliFlushAsLocked(0u, false);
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

void XringMaliCsf::checkGroupFaultsLocked(MaliClientGroup *grp)
{
    if (!hwLive_ || !hwReady_ || !grp || !grp->resident) return;
    dmbOsh();
    uint32_t asFault = (grp->hwAsNr >= 1u && grp->hwAsNr <= 7u) ? maliGpu_.rd32(MALI_AS_FAULTSTATUS(grp->hwAsNr)) : 0u;
    uint64_t asAddr  = (asFault != 0u && grp->hwAsNr >= 1u && grp->hwAsNr <= 7u)
                           ? maliGpu_.rd64(MALI_AS_FAULTADDRESS_LO(grp->hwAsNr))
                           : 0ULL;
    if (asFault != 0u) {
        grp->groupState |= XRING_MALI_GROUP_STATE_FATAL_FAULT;
        uint64_t asExtra  = maliGpu_.rd64(MALI_AS_FAULTEXTRA_LO(grp->hwAsNr));
        uint32_t mmuRaw   = maliGpu_.rd32(MALI_REG_MMU_IRQ_RAWSTAT);
        uint32_t gpuFlt   = maliGpu_.rd32(MALI_REG_GPU_FAULTSTATUS);
        uint64_t gpuFaddr = gpuFlt ? maliGpu_.rd64(MALI_REG_GPU_FAULTADDRESS_LO) : 0ULL;
        maliGpu_.wr32(MALI_REG_MMU_IRQ_CLEAR, (1u << grp->hwAsNr));
        if ((grp->faultLoggedMask & 0x80000000u) == 0u) {
            grp->faultLoggedMask |= 0x80000000u;
            totalFaults_++;
            xring_mali_faults = static_cast<uint32_t>(totalFaults_);
            kprintf("[XRING_MALI] GROUP_AS_FAULT grp=%llu as=%u csg=%u as_flt=0x%x as_addr=0x%llx extra=0x%llx mmu=0x%x gflt=0x%x gaddr=0x%llx\n",
                    static_cast<unsigned long long>(grp->groupId), grp->hwAsNr, grp->hwCsgSlot,
                    asFault, static_cast<unsigned long long>(asAddr),
                    static_cast<unsigned long long>(asExtra), mmuRaw,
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
    }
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
            grp->fatalQueues |= (1u << q);
            grp->groupState |= XRING_MALI_GROUP_STATE_FATAL_FAULT;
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
}

void XringMaliCsf::evictCsgSlotLocked(uint32_t csgSlot, bool waitDrain)
{
    if (csgSlot >= kHwUserCsgSlots) return;
    CsgBinding &cb = csgBind_[csgSlot];
    MaliClientGroup *grp = cb.group;
    if (!grp) return;

    if (hwLive_ && hwReady_ && grp->resident) {
        if (waitDrain && !grp->isIdle()) {
            for (uint32_t i = 0; i < 200000u && !grp->isIdle(); ++i) {
                IODelay(1u);
            }
        }
        bool drained = grp->isIdle();
        checkGroupFaultsLocked(grp);
        bool csAllStopped = true;
        for (uint32_t q = 0; q < grp->subqueueCount; ++q) {
            volatile uint32_t *csIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[q].csInfo.input_offset);
            volatile uint32_t *csOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->subq[q].csInfo.output_offset);
            /* Preserve CS_REQ event/toggle bits [31:3] per avalon_r49p1 kbase_csf_firmware_cs_input_mask */
            csIn[MALI_CS_IN_REQ / 4u] = (csIn[MALI_CS_IN_REQ / 4u] & ~MALI_CS_STATE_MASK) | MALI_CS_STATE_STOP;
            dmbOsh();
            ringCsgCsDoorbellLocked(grp->csgInfo, q);
            ringGlbCsgDoorbellLocked(csgSlot);
            bool stopped = false;
            for (uint32_t i = 0; i < 50000u; ++i) {
                dmbOsh();
                if ((csOut[MALI_CS_OUT_ACK / 4u] & MALI_CS_STATE_MASK) == MALI_CS_STATE_STOP) {
                    stopped = true;
                    break;
                }
                IODelay(1u);
            }
            if (!stopped) csAllStopped = false;
        }
        volatile uint32_t *csgIn  = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->csgInfo.input_offset);
        volatile uint32_t *csgOut = reinterpret_cast<volatile uint32_t *>(sharedCpu_ + grp->csgInfo.output_offset);
        csgIn[MALI_CSG_IN_REQ / 4u] = (csgIn[MALI_CSG_IN_REQ / 4u] & ~MALI_CSG_STATE_MASK) | MALI_CSG_STATE_TERMINATE;
        dmbOsh();
        ringGlbCsgDoorbellLocked(csgSlot);
        bool csgTerminated = false;
        uint32_t csgAckEnd = 0u;
        for (uint32_t i = 0; i < 100000u; ++i) {
            dmbOsh();
            csgAckEnd = csgOut[MALI_CSG_OUT_ACK / 4u];
            if ((csgAckEnd & MALI_CSG_STATE_MASK) == MALI_CSG_STATE_TERMINATE) {
                csgTerminated = true;
                break;
            }
            IODelay(1u);
        }
        if (!drained || !csAllStopped || !csgTerminated) {
            kprintf("[XRING_MALI] CSG_EVICT_TIMEOUT grp=%llu csg=%u idle=%u csStop=%u csgTerm=%u csgAck=0x%x mcu=%u as0Flt=0x%x\n",
                    static_cast<unsigned long long>(grp->groupId), csgSlot,
                    drained ? 1u : 0u, csAllStopped ? 1u : 0u, csgTerminated ? 1u : 0u,
                    csgAckEnd, maliGpu_.rd32(MALI_REG_MCU_STATUS), maliGpu_.rd32(MALI_AS_FAULTSTATUS(0)));
        }
        if (csgTerminated) {
            unmapAs0SlotPagesLocked(csgSlot);
        }
    }

    grp->resident = false;
    grp->hwCsgSlot = ~0u;
    grp->hwAsNr = 0u;
    for (uint32_t q = 0; q < grp->subqueueCount; ++q) {
        grp->subq[q].insertOff = 0ULL;
    }
    cb = CsgBinding{};
}

IOReturn XringMaliCsf::ensureClientAsLocked(uint64_t clientId, uint64_t pgdPa, uint32_t *asNrOut)
{
    if (!asNrOut || clientId == 0ULL) return kIOReturnBadArgument;
    uint32_t hwAs = 0u;
    int resident = 0;
    uint64_t evictedClient = 0ULL;
    if (xring_mali_lru_acquire(&asLru_, clientId, &hwAs, &resident, &evictedClient) != XRING_MALI_OK) {
        return kIOReturnNoResources;
    }
    if (resident) {
        *asNrOut = hwAs;
        return kIOReturnSuccess;
    }
    if (evictedClient != 0ULL) {
        __atomic_add_fetch(&xring_mali_as_evictions, 1u, __ATOMIC_RELAXED);
        /* First evict any CSGs bound to the evicted AS so hardware never references a swapped AS */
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
    if (hwLive_ && hwReady_) {
        if (maliLoadAsLocked(hwAs, pgdPa) != 0) {
            (void)xring_mali_lru_release(&asLru_, clientId, 1, nullptr);
            return kIOReturnIOError;
        }
    }
    asBind_[hwAs].clientId = clientId;
    asBind_[hwAs].pgdPa = pgdPa;
    *asNrOut = hwAs;
    return kIOReturnSuccess;
}

IOReturn XringMaliCsf::ensureGroupResidentLocked(uint64_t clientId, uint64_t pgdPa, MaliClientGroup *grp)
{
    uint32_t asNr = 0u;
    IOReturn rc = ensureClientAsLocked(clientId, pgdPa, &asNr);
    if (rc != kIOReturnSuccess) return rc;

    /* Fast path: group already resident on this exact AS */
    if (grp->resident && grp->hwAsNr == asNr && grp->hwCsgSlot < kHwUserCsgSlots) {
        uint32_t tmpSlot = 0u;
        int res = 0;
        (void)xring_mali_lru_acquire(&csgLru_, grp->groupId, &tmpSlot, &res, nullptr);
        return kIOReturnSuccess;
    }

    uint32_t csgSlot = 0u;
    int resident = 0;
    uint64_t evictedGrp = 0ULL;
    if (xring_mali_lru_acquire(&csgLru_, grp->groupId, &csgSlot, &resident, &evictedGrp) != XRING_MALI_OK) {
        return kIOReturnNoResources;
    }
    if (evictedGrp != 0ULL) {
        __atomic_add_fetch(&xring_mali_csg_evictions, 1u, __ATOMIC_RELAXED);
        evictCsgSlotLocked(csgSlot, true);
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
    for (uint32_t q = 0; q < grp->subqueueCount; ++q) {
        if (xring_mali_cs_parse_info(sharedCpu_, sharedVa_, sharedSize_, &grp->csgInfo, q, &grp->subq[q].csInfo) != XRING_MALI_OK) {
            (void)xring_mali_lru_release(&csgLru_, grp->groupId, 1, nullptr);
            return kIOReturnIOError;
        }
        /* Reset ring cursors cleanly on every fresh CSG bind */
        grp->subq[q].insertOff = 0ULL;
        volatile uint32_t *uIn = reinterpret_cast<volatile uint32_t *>(grp->subq[q].userIn.cpu);
        volatile uint32_t *uOut = reinterpret_cast<volatile uint32_t *>(grp->subq[q].userOut.cpu);
        uIn[MALI_CS_USER_EXTRACT_INIT_LO / 4u] = 0u;
        uIn[MALI_CS_USER_EXTRACT_INIT_HI / 4u] = 0u;
        uIn[MALI_CS_USER_INSERT_LO / 4u]       = 0u;
        uIn[MALI_CS_USER_INSERT_HI / 4u]       = 0u;
        uOut[MALI_CS_USER_EXTRACT_LO / 4u]     = 0u;
        uOut[MALI_CS_USER_EXTRACT_HI / 4u]     = 0u;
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
    uint32_t csgReq = (csgAck & ~(MALI_CSG_STATE_MASK | MALI_CSG_REQ_EP_CFG_MASK)) |
                      ((~csgAck) & MALI_CSG_REQ_EP_CFG_MASK) |
                      MALI_CSG_STATE_START;
    csgIn[MALI_CSG_IN_REQ / 4u] = csgReq;
    dmbOsh();
    ringGlbCsgDoorbellLocked(csgSlot);

    bool started = false;
    for (uint32_t i = 0; i < 200000u; ++i) {
        dmbOsh();
        csgAck = csgOut[MALI_CSG_OUT_ACK / 4u];
        if ((csgAck & MALI_CSG_STATE_MASK) == MALI_CSG_STATE_START &&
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
        kprintf("[XRING_MALI] CSG_START_TIMEOUT grp=%llu as=%u csg=%u req=0x%x ack=0x%x cs0Ack=0x%x mcu=%u as0Flt=0x%x\n",
                static_cast<unsigned long long>(grp->groupId), asNr, csgSlot,
                csgReq, csgAck, cs0Out[MALI_CS_OUT_ACK / 4u],
                maliGpu_.rd32(MALI_REG_MCU_STATUS), maliGpu_.rd32(MALI_AS_FAULTSTATUS(0)));
        unmapAs0SlotPagesLocked(csgSlot);
        (void)xring_mali_lru_release(&csgLru_, grp->groupId, 1, nullptr);
        grp->hwCsgSlot = ~0u;
        grp->hwAsNr = 0u;
        return kIOReturnTimeout;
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
    if (!lock_) {
        IOService::stop(provider);
        return false;
    }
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
        (void)maliFlushAsLocked(hwAs, flushMem);
    }
    IOLockUnlock(lock_);
}

void XringMaliCsf::detachGroup(MaliClientGroup *grp)
{
    if (!grp || !grp->active) return;
    IOLockLock(lock_);
    if (grp->resident && grp->hwCsgSlot < kHwUserCsgSlots) {
        evictCsgSlotLocked(grp->hwCsgSlot, true);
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
            evictCsgSlotLocked(s, true);
            (void)xring_mali_lru_release(&csgLru_, gid, 1, nullptr);
        }
    }
    uint32_t hwAs = 0u;
    if (xring_mali_lru_release(&asLru_, clientId, 1, &hwAs) == XRING_MALI_OK) {
        if (hwLive_ && hwReady_ && hwAs >= 1u && hwAs <= 7u) {
            (void)maliDisableAsLocked(hwAs);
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
    uint64_t timeoutUs = timeoutNs / 1000ULL;
    uint32_t polls = 0u;

    while (!shuttingDown_) {
        completed = grp->readCompletedFence(subqIdx);
        if (completed >= fence) {
            IOLockLock(lock_);
            totalCompletions_++;
            checkGroupFaultsLocked(grp);
            IOLockUnlock(lock_);
            rep->completed_fence = completed;
            rep->group_state = grp->groupState;
            rep->reserved = 0u;
            return (grp->groupState & XRING_MALI_GROUP_STATE_FATAL_FAULT) ? kIOReturnIOError : kIOReturnSuccess;
        }
        if (nowUs() - startUs >= timeoutUs) break;

        /* Fast spin first 200 us for low-latency micro-submits, then yield cleanly with IOSleep(1) */
        if (polls < 20u) {
            IODelay(10u);
        } else {
            IOSleep(1u);
            if ((polls % 50u) == 0u) {
                IOLockLock(lock_);
                checkGroupFaultsLocked(grp);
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
    checkGroupFaultsLocked(grp);
    if (timeoutUs >= 500000ULL) {
        grp->groupState |= XRING_MALI_GROUP_STATE_TIMEDOUT;
        if (hwLive_ && hwReady_ && (grp->faultLoggedMask & 0x40000000u) == 0u) {
            grp->faultLoggedMask |= 0x40000000u;
            uint32_t mcuSt  = maliGpu_.rd32(MALI_REG_MCU_STATUS);
            uint32_t as0Flt = maliGpu_.rd32(MALI_AS_FAULTSTATUS(0));
            uint32_t gFlt   = maliGpu_.rd32(MALI_REG_GPU_FAULTSTATUS);
            uint32_t asFlt  = (grp->resident && grp->hwAsNr >= 1u && grp->hwAsNr <= 7u)
                                  ? maliGpu_.rd32(MALI_AS_FAULTSTATUS(grp->hwAsNr))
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
            kprintf("[XRING_MALI] GROUP_TIMEOUT1 grp=%llu res=%u as=%u csg=%u q=%u done=%llu/%llu ins=%llu ext=%llu\n",
                    static_cast<unsigned long long>(grp->groupId), grp->resident ? 1u : 0u,
                    grp->hwAsNr, grp->hwCsgSlot, subqIdx,
                    static_cast<unsigned long long>(grp->readCompletedFence(subqIdx)),
                    static_cast<unsigned long long>(fence),
                    static_cast<unsigned long long>(grp->subq[subqIdx].insertOff),
                    static_cast<unsigned long long>(ext));
            kprintf("[XRING_MALI] GROUP_TIMEOUT2 mcu=%u csReq=0x%x csAck=0x%x csgReq=0x%x csgAck=0x%x wait=0x%x blk=0x%x asFlt=0x%x as0Flt=0x%x\n",
                    mcuSt, csReq, csAck, csgReq, csgAck, waitSt, blkSt, asFlt, as0Flt);
            kprintf("[XRING_MALI] GROUP_TIMEOUT3 pc=0x%llx saddr=0x%llx ssz=%u flt=0x%x fat=0x%x gFlt=0x%x ev=(%u,%u)\n",
                    static_cast<unsigned long long>(cmdPc),
                    static_cast<unsigned long long>(grp->subq[subqIdx].lastStreamAddr),
                    grp->subq[subqIdx].lastStreamSize, fltSt, fatSt, gFlt,
                    xring_mali_as_evictions, xring_mali_csg_evictions);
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
    size_t pages = static_cast<size_t>(size >> XRING_MALI_PAGE_SHIFT);
    size_t mapped = 0;
    for (; mapped < pages; ++mapped) {
        IOByteCount segLen = 0;
        addr64_t pa = desc->getPhysicalSegment(
            static_cast<IOByteCount>(boOffset + mapped * XRING_MALI_PAGE_SIZE),
            &segLen, kIOMemoryMapperNone);
        if (!pa || xring_mali_lpae_map_page(&asLpae_, gpuVa + mapped * XRING_MALI_PAGE_SIZE,
                                            static_cast<uint64_t>(pa), attr) != XRING_MALI_OK) {
            break;
        }
    }
    if (mapped != pages) {
        for (size_t u = 0; u < mapped; ++u) {
            (void)xring_mali_lpae_unmap_page(&asLpae_, gpuVa + u * XRING_MALI_PAGE_SIZE);
        }
        return false;
    }
    return true;
}

void AGXDeviceUserClient::unmapPagesFromClientLpae(uint64_t gpuVa, uint64_t size)
{
    size_t pages = static_cast<size_t>(size >> XRING_MALI_PAGE_SHIFT);
    for (size_t p = 0; p < pages; ++p) {
        (void)xring_mali_lpae_unmap_page(&asLpae_, gpuVa + p * XRING_MALI_PAGE_SIZE);
    }
}

void AGXDeviceUserClient::syncAllHostImportedBos()
{
    if (hostImportedCount_ == 0u || !kmd_) return;
    for (uint32_t i = 0; i < XRING_MALI_KMD_MAX_BOS; ++i) {
        if (!kmd_->bos[i].in_use) continue;
        if ((kmd_->bos[i].flags & XRING_MALI_BO_FLAG_HOST_IMPORTED) == 0u) continue;
        auto *obj = static_cast<MaliBoObj *>(kmd_->bos[i].os_cookie);
        if (obj && obj->desc && !obj->isReadOnly) {
            flushDescriptorPhysCache(obj->desc, 0u, obj->bytes);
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
        flushDescriptorPhysCache(desc, 0u, allocBytes);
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
        flushDescriptorPhysCache(desc, 0u, allocBytes);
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

    for (size_t off = 0; off < static_cast<size_t>(req->bytes); off += 4096u) {
        IOByteCount segLen = 0;
        addr64_t pa = desc->getPhysicalSegment(off, &segLen, kIOMemoryMapperNone);
        if (!pa || (pa & 4095ULL) != 0ULL || segLen < 4096u || pa + 4096ULL > kMaliPaLimit) {
            desc->complete();
            desc->release();
            return kIOReturnUnsupported;
        }
    }

    flushDescriptorPhysCache(desc, 0u, req->bytes);

    auto *obj = IONewData(MaliBoObj, 1);
    if (!obj) { desc->complete(); desc->release(); return kIOReturnNoMemory; }
    *obj = {desc, req->bytes, true, readOnly, true};

    uint32_t boFlags = (req->flags & XRING_MALI_BO_FLAGS_MASK) | XRING_MALI_BO_FLAG_HOST_IMPORTED;
    uint64_t handle = 0;
    if (xring_mali_kmd_bo_register(kmd_, req->bytes, boFlags, obj, &handle) != XRING_MALI_OK) {
        IODeleteData(obj, MaliBoObj, 1);
        desc->complete();
        desc->release();
        return kIOReturnNoResources;
    }
    hostImportedCount_++;
    if (req->bytes >= 3200u * 2136u * 4u) {
        char process[32] = {};
        proc_selfname(process, sizeof(process));
        if (!strcmp(process, "backboardd")) trackScanoutImport(obj, task_, req->user_va);
    }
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
    uint64_t sz = req->size ? req->size : (obj->bytes - req->offset);
    if (req->offset > obj->bytes || sz > obj->bytes - req->offset) return kIOReturnBadArgument;
    flushDescriptorPhysCache(obj->desc, req->offset, sz);
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doVmMap(const XringMaliAbiVmMap *req, XringMaliAbiVmMapReply *rep)
{
    if (!req || !rep || req->reserved != 0u) return kIOReturnBadArgument;
    xring_mali_kmd_bo_t *bo = xring_mali_kmd_bo_find(kmd_, req->handle);
    if (!bo || !bo->os_cookie) return kIOReturnNotFound;
    if (xring_mali_kmd_vma_add_ex(kmd_, req->handle, req->gpu_va, req->size, req->bo_offset, req->flags) != XRING_MALI_OK) {
        return kIOReturnBadArgument;
    }

    auto *obj = static_cast<MaliBoObj *>(bo->os_cookie);
    /* Force NON_CACHEABLE on host-imported WB buffers & WC buffers on COHERENCY_NONE SoC */
    bool forceNc = obj->isImported || ((req->flags & XRING_MALI_VM_FLAG_NON_CACHEABLE) != 0u);
    bool allowWrite = ((req->flags & XRING_MALI_VM_FLAG_WRITE) != 0u) && !obj->isReadOnly;
    xring_mali_map_attr_t attr = {
        (req->flags & XRING_MALI_VM_FLAG_READ)  ? static_cast<uint8_t>(1u) : static_cast<uint8_t>(0u),
        allowWrite                              ? static_cast<uint8_t>(1u) : static_cast<uint8_t>(0u),
        (req->flags & XRING_MALI_VM_FLAG_EXEC)  ? static_cast<uint8_t>(1u) : static_cast<uint8_t>(0u),
        forceNc ? static_cast<uint8_t>(MALI_MEMATTR_IDX_NON_CACHEABLE)
                : static_cast<uint8_t>(MALI_MEMATTR_IDX_IMPL_DEF),
        forceNc ? static_cast<uint8_t>(0u) : static_cast<uint8_t>(1u), /* SH=3 Inner Shareable for GPU LSC<->L2<->Tiler */
    };

    if (!mapPagesIntoClientLpae(req->gpu_va, obj->desc, req->bo_offset, req->size, attr)) {
        (void)xring_mali_kmd_vma_remove(kmd_, req->gpu_va, req->size, nullptr);
        return kIOReturnNoResources;
    }
    if (provider_) provider_->flushClientAsIfResident(clientId_, false);
    rep->gpu_va = req->gpu_va;
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doVmUnmap(const XringMaliAbiVmUnmap *req)
{
    if (!req) return kIOReturnBadArgument;
    if (xring_mali_kmd_vma_remove(kmd_, req->gpu_va, req->size, nullptr) != XRING_MALI_OK) {
        return kIOReturnNotFound;
    }
    unmapPagesFromClientLpae(req->gpu_va, req->size);
    if (provider_) provider_->flushClientAsIfResident(clientId_, true);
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
    grp.priority      = req->priority;
    grp.ringBytes     = ringBytes;
    grp.computeMask   = req->compute_core_mask;
    grp.fragmentMask  = req->fragment_core_mask;
    grp.tilerMask     = req->tiler_core_mask;
    grp.maxCompute    = static_cast<uint8_t>(req->max_compute_cores  ? req->max_compute_cores  : 16u);
    grp.maxFragment   = static_cast<uint8_t>(req->max_fragment_cores ? req->max_fragment_cores : 16u);
    grp.maxTiler      = static_cast<uint8_t>(req->max_tiler_cores    ? req->max_tiler_cores    : 1u);
    grp.hwCsgSlot     = ~0u;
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
            /* Flush CPU caches for any host-imported WB buffers before GPU reads them */
            syncAllHostImportedBos();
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
            if (rc == kIOReturnSuccess && (req->flags & XRING_MALI_SUBMIT_FLAG_WAIT_SYNC)) {
                syncAllHostImportedBos();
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
            if (rc == kIOReturnSuccess) {
                syncAllHostImportedBos();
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
    if (selector == XRING_MALI_METHOD_SCANOUT_WRITE_BEGIN || selector == XRING_MALI_METHOD_SCANOUT_WRITE_END) {
        if (!gMaliScanoutLock || handoffOnly_ || !task_ || task_ != current_task())
            return kIOReturnNotPermitted;
        if (!arguments || !arguments->structureInput || arguments->structureOutputSize)
            return kIOReturnBadArgument;
        const size_t size = arguments->structureInputSize;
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
    return gMaliScanoutLock != nullptr;
}

extern "C" void xring_mali_scanout_read_begin(IOMemoryDescriptor *memory)
{
    IOByteCount segmentLength = 0;
    const auto page = memory->getPhysicalSegment(0, &segmentLength, kIOMemoryMapperNone);
    IOLockLock(gMaliScanoutLock);
    gMaliScanoutReader = page;
    IOLockUnlock(gMaliScanoutLock);
}

extern "C" bool xring_mali_scanout_read_wait()
{
    IOLockLock(gMaliScanoutLock);
    while (pendingScanoutWrite(gMaliScanoutReader))
        IOLockSleep(gMaliScanoutLock, &gMaliScanoutWrites, THREAD_UNINT);
    bool ready = true;
    uint64_t sequence = 0;
    for (auto *bo = gMaliScanoutImports; bo; bo = bo->scanoutNext) {
        if (bo->scanoutPage == gMaliScanoutReader && bo->scanoutSequence > sequence) {
            sequence = bo->scanoutSequence;
            ready = !bo->scanoutFailed;
        }
    }
    gMaliScanoutReading = ready;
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
