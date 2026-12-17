// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringAppleD5500.cpp — Clean-room AppleD5500 / AppleD5500UserClient IOKit
 * H.264 + HEVC (Main 8-bit NV12 & Main10 10-bit P010LE) Hardware Video Decoder
 * for iPadOS 27.0.1 (24A446 / xnu-12377.121.6) on Xiaomi Pad 7S Pro
 * (violin / O81A / XRING O1 VC9000D H264HIGH10 + HEVC).
 *
 * Hard Safety & Zero-Regression Invariants (vcodec@2.6 / wave3.0):
 *   - Safe boot-default ON on real silicon (`!isQemu`, `vcodec.d5500=1`):
 *     publishes `AppleD5500` (`HEVCSupported=true`) at boot with ZERO MMIO and
 *     ZERO DMA until first `DecodeFrame`; `vcodec-d5500=0` boot-arg and runtime
 *     COM4 `knob.set vcodec.d5500 0` kill-switch cleanly disable it.
 *   - QEMU bypass (`violin_qemu=1`): ALWAYS clamps `vcodec.d5500=0`, NEVER
 *     publishes `AppleD5500`, and NEVER touches VDEC/SMMU MMIO.
 *   - Supports H.264 (Baseline/Main/High I+P+B B-pyramid, codec=2) and HEVC
 *     (Main 8-bit NV12 + Main10 10-bit P010LE I+P+B B-pyramid, codec=3) with
 *     24A446 H264H8 immediate 1-to-1 decode-order async completion (PTS carried
 *     by H264H8 frameRefRing for upper-layer display-order presentation).
 *   - Uses Red Line 5 proven cross-process IOSurface lookup (`sel 0x23` ->
 *     `sel 0x22` -> unconditional `mach_port_deallocate`) + driver-side
 *     `dc civac + dsb sy` WC coherency defense-in-depth.
 *   - Clean+invalidate only (`dc cvac`/`dc civac`), zero `SMC 0xC3000C00`, zero `__ubsan`, zero `__mod_init_func`.
 */

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "XringVencWave4Core.h"
#include "XringVcodecCore.h"
#include "XringD5500AbiCore.h"
#include "XringVdecH264Core.h"
#include "XringVdecHevcCore.h"

extern "C" {
void kprintf(const char *fmt, ...);
int snprintf(char *buf, size_t size, const char *fmt, ...);
task_t current_task(void);
int proc_selfpid(void);
void proc_selfname(char *buf, int size);
typedef struct ipc_space *ipc_space_t;
ipc_space_t get_task_ipcspace(task_t task);
kern_return_t mach_port_deallocate(ipc_space_t space, mach_port_name_t name);

/* Hardware bridge functions implemented in XringVcodecHw.cpp (libXringVcodec.a) */
int xring_vcodec_d5500_hw_acquire(uint32_t *out_vcd_id, uint32_t *out_vcd_bld);
int xring_vcodec_d5500_hw_exec_vcmd(uint64_t cmd_pa, uint32_t cmd_bytes,
                                    uint64_t status_pa, uint32_t *status_va,
                                    uint32_t *out_sw1, uint32_t *out_irq,
                                    uint32_t *out_cycles, uint32_t *out_dt_us);
int xring_vcodec_d5500_hw_release(void);
uint32_t xring_vcodec_is_qemu(void);

/* Runtime knob symbol (default OFF = 0) & plugin apply hook */
volatile uint32_t violin_knob_vcodec_d5500 = 0u;
int xring_vcodec_apply_d5500_knob(void);
void xring_vcodec_d5500_boot_hook(uint32_t arg_enable, uint32_t is_qemu);
void xring_vcodec_d5500_get_stats(uint32_t *out_enabled, uint32_t *out_published,
                                  uint32_t *out_sessions, uint32_t *out_frames_ok,
                                  uint32_t *out_frames_err, int32_t *out_last_err);
}

/* Forward declaration of late-init OSMetaClass static initializer */
extern "C" void xring_apple_d5500_static_init(void) __asm__("__GLOBAL__sub_I_XringAppleD5500.cpp");

namespace {

constexpr uint32_t kD5500MaxMappedSurfaces = 64u;
constexpr uint32_t kD5500JobQueueCap       = 16u;
constexpr size_t   kD5500InitStreamBytes   = 256u * 1024u;  /* 256 KiB initial DMA stream buf (avoids zone_gc stall) */
constexpr uint32_t kD5500MaxStreamBytes    = 2048u * 1024u; /* 2 MiB max per frame AU (grows on demand for 4K IDR) */
constexpr uint32_t kD5500CmdBufBytes       = 32u * 1024u;
constexpr uint32_t kD5500StatusOff         = 4096u;
constexpr uint32_t kD5500QtableOff         = 8192u;         /* H.264 QTABLE (4048B) or HEVC tile_info */
constexpr uint32_t kD5500ScaleListOff      = 12288u;        /* HEVC scaling_list DMA (1008B) */
constexpr uint32_t kD5500AuxEdgeBytes      = 64u * 1024u;
constexpr uint32_t kD5500VertMvBytes       = 64u * 1024u;
constexpr uint32_t kD5500VertFiltBytes     = 256u * 1024u;
constexpr uint32_t kD5500SaoFiltBytes      = 256u * 1024u;
constexpr uint32_t kD5500BsdCtrlBytes      = 64u * 1024u;

static IOLock *gD5500Lock = nullptr;
static bool gD5500MetaRegistered = false;
static bool gD5500Published = false;
static IOService *gD5500Service = nullptr;
static uint32_t gD5500NextSessionId = 1u;
static uint32_t gD5500ActiveSessions = 0u;
static uint32_t gD5500FramesOk = 0u;
static uint32_t gD5500FramesErr = 0u;
static int32_t gD5500LastErr = 0;
static uint32_t gD5500OpenLogCount = 0u;
static uint32_t gD5500ErrLogCount = 0u;
static uint32_t gD5500CbLogCount = 0u;
static uint32_t gD5500JobErrLogCount = 0u;
static struct XringIoSurfaceLookupStats gD5500SurfStats;

static inline IOLock *ensureD5500Lock(void)
{
    IOLock *lk = __atomic_load_n(&gD5500Lock, __ATOMIC_ACQUIRE);
    if (lk) return lk;
    IOLock *created = IOLockAlloc();
    if (!created) return nullptr;
    IOLock *expected = nullptr;
    if (__atomic_compare_exchange_n(&gD5500Lock, &expected, created, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return created;
    }
    IOLockFree(created);
    return expected;
}

/* ============================================================================
 * ARM64 Safe PoC Cache Maintenance (dc cvac / dc civac only)
 * ============================================================================ */

static void d5500CacheCleanPoC(const void *va, size_t len)
{
    if (!va || len == 0u) return;
    uintptr_t p = reinterpret_cast<uintptr_t>(va) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = (reinterpret_cast<uintptr_t>(va) + len + 63u) & ~static_cast<uintptr_t>(63u);
    __asm__ volatile("dsb sy" ::: "memory");
    for (; p < end; p += 64u) {
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void d5500CacheCleanInvalPoC(const void *va, size_t len)
{
    if (!va || len == 0u) return;
    uintptr_t p = reinterpret_cast<uintptr_t>(va) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = (reinterpret_cast<uintptr_t>(va) + len + 63u) & ~static_cast<uintptr_t>(63u);
    __asm__ volatile("dsb sy" ::: "memory");
    for (; p < end; p += 64u) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

/* ============================================================================
 * Contiguous <8 GiB / <40-bit DMA Buffer Helper (WC + Clean/Inval)
 * ============================================================================ */

struct D5500DmaBuf {
    IOBufferMemoryDescriptor *md;
    uint8_t *va;
    uint64_t pa;
    size_t   size;
};

static bool d5500DmaAlloc(D5500DmaBuf *buf, size_t sizeBytes)
{
    if (!buf || sizeBytes == 0u) return false;
    memset(buf, 0, sizeof(*buf));
    size_t allocSz = (sizeBytes + 0x3FFFu) & ~static_cast<size_t>(0x3FFFu);
    IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                        static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                        static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                        static_cast<IOOptionBits>(kIOMapWriteCombineCache);
    /* Allocate directly within <40-bit SMMU OAS: VC9000D + media1_smmu Global Bypass
     * support full 40-bit PAs, and skipping the legacy <8 GiB (33-bit) attempt eliminates
     * XNU vm_page_find_contiguous / double zone_gc stall spam during CreateDecoder. */
    IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, opts, allocSz, ((1ULL << 40) - 1ULL) & ~0x3FFFULL);
    if (!md) return false;
    if (md->prepare() != kIOReturnSuccess) {
        md->release();
        return false;
    }
    IOByteCount segLen = 0u;
    uint64_t pa = static_cast<uint64_t>(md->getPhysicalSegment(0u, &segLen, kIOMemoryMapperNone));
    uint8_t *va = reinterpret_cast<uint8_t *>(md->getBytesNoCopy());
    if (!va || pa == 0ULL || segLen < allocSz || (pa & 0x3FFFULL) != 0ULL || pa >= (1ULL << 40)) {
        md->complete();
        md->release();
        return false;
    }
    memset(va, 0, allocSz);
    d5500CacheCleanInvalPoC(va, allocSz);
    buf->md = md;
    buf->va = va;
    buf->pa = pa;
    buf->size = allocSz;
    return true;
}

static void d5500DmaFree(D5500DmaBuf *buf)
{
    if (!buf) return;
    if (buf->md) {
        buf->md->complete();
        buf->md->release();
        buf->md = nullptr;
    }
    buf->va = nullptr;
    buf->pa = 0ULL;
    buf->size = 0u;
}

/* ============================================================================
 * Red Line 5 Cross-Process IOSurface Lookup & Kernel Mapping
 * ============================================================================ */

struct D5500IoSurfCtx {
    int clientPid;
    IOUserClient2022 *holderUc2022;
    IOUserClient2022 *kernelUc2022;
    IOService *surfaceRoot;
    bool ownsKernelUc;
};

static bool d5500CreatorStartsWithPid(const char *creator, int pid)
{
    char prefix[32];
    if (!creator || pid <= 0) return false;
    int n = snprintf(prefix, sizeof(prefix), "pid %d,", pid);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(prefix)) return false;
    return strncmp(creator, prefix, static_cast<size_t>(n)) == 0;
}

static IOService *d5500CopyIoSurfaceRoot(void)
{
    OSDictionary *matching = IOService::serviceMatching("IOSurfaceRoot");
    if (!matching) return nullptr;
    IOService *root = IOService::copyMatchingService(matching);
    matching->release();
    return root;
}

static IOUserClient2022 *d5500CopyHolderClientForPid(IOService *root, int pid)
{
    if (!root || pid <= 0) return nullptr;
    OSIterator *iter = root->getClientIterator();
    if (!iter) return nullptr;
    IOUserClient2022 *found = nullptr;
    while (OSObject *obj = iter->getNextObject()) {
        IOUserClient2022 *uc22 = OSDynamicCast(IOUserClient2022, obj);
        if (!uc22) continue;
        OSObject *prop = uc22->copyProperty("IOUserClientCreator");
        OSString *str = OSDynamicCast(OSString, prop);
        if (str && d5500CreatorStartsWithPid(str->getCStringNoCopy(), pid)) {
            uc22->retain();
            found = uc22;
        }
        if (prop) prop->release();
        if (found) break;
    }
    iter->release();
    return found;
}

static int d5500IoSurfSel23(void *ctx, uint32_t surface_id, uint64_t flags, uint32_t *port_out)
{
    auto *k = reinterpret_cast<D5500IoSurfCtx *>(ctx);
    if (!k || !k->holderUc2022 || !port_out) return -1;
    uint64_t scIn[2] = { static_cast<uint64_t>(surface_id), flags };
    uint64_t scOut[1] = { 0ULL };
    IOExternalMethodArguments args;
    memset(&args, 0, sizeof(args));
    args.version = kIOExternalMethodArgumentsCurrentVersion;
    args.selector = XRING_IOSURFACE_SEL_CREATE_PORT;
    args.scalarInput = scIn;
    args.scalarInputCount = 2u;
    args.scalarOutput = scOut;
    args.scalarOutputCount = 1u;
    IOReturn kr = k->holderUc2022->externalMethod(
        XRING_IOSURFACE_SEL_CREATE_PORT,
        reinterpret_cast<IOExternalMethodArgumentsOpaque *>(&args));
    if (kr != kIOReturnSuccess || scOut[0] == 0ULL) return -2;
    *port_out = static_cast<uint32_t>(scOut[0] & 0xFFFFFFFFULL);
    return 0;
}

static int d5500IoSurfSel22(void *ctx, uint32_t port, uint8_t *lock_buf, uint32_t lock_buf_size)
{
    auto *k = reinterpret_cast<D5500IoSurfCtx *>(ctx);
    if (!k || !k->kernelUc2022 || !lock_buf || lock_buf_size < XRING_IOSURFACE_LOCK_RESULT_BYTES) {
        return -1;
    }
    uint64_t scIn[1] = { static_cast<uint64_t>(port) };
    IOExternalMethodArguments args;
    memset(&args, 0, sizeof(args));
    args.version = kIOExternalMethodArgumentsCurrentVersion;
    args.selector = XRING_IOSURFACE_SEL_LOOKUP_FROM_PORT;
    args.scalarInput = scIn;
    args.scalarInputCount = 1u;
    args.structureOutput = lock_buf;
    args.structureOutputSize = XRING_IOSURFACE_LOCK_RESULT_BYTES;
    IOReturn kr = k->kernelUc2022->externalMethod(
        XRING_IOSURFACE_SEL_LOOKUP_FROM_PORT,
        reinterpret_cast<IOExternalMethodArgumentsOpaque *>(&args));
    return (kr == kIOReturnSuccess) ? 0 : -3;
}

static int d5500IoSurfDeallocPort(void *, uint32_t port)
{
    if (port == 0u) return 0;
    ipc_space_t space = get_task_ipcspace(current_task());
    if (!space) return -1;
    kern_return_t kr = mach_port_deallocate(space, static_cast<mach_port_name_t>(port));
    return (kr == KERN_SUCCESS) ? 0 : -4;
}

struct D5500MappedSurface {
    bool                 inUse;
    uint32_t             bufferIndex;
    uint32_t             surfaceId;
    uint32_t             refCount;
    IOMemoryDescriptor  *md;
    IOMemoryMap         *map;
    uint8_t             *kva;
    size_t               size;
    struct XringIoSurfaceView view;
};

static bool d5500MapClientSurface(task_t clientTask,
                                  int clientPid,
                                  uint32_t surfaceId,
                                  D5500MappedSurface *out)
{
    if (!clientTask || clientPid <= 0 || surfaceId == 0u || !out) return false;
    uint8_t *scratch = reinterpret_cast<uint8_t *>(IOMallocZeroData(XRING_IOSURFACE_LOCK_RESULT_BYTES));
    if (!scratch) return false;

    D5500IoSurfCtx kctx;
    memset(&kctx, 0, sizeof(kctx));
    kctx.clientPid = clientPid;
    kctx.surfaceRoot = d5500CopyIoSurfaceRoot();
    if (!kctx.surfaceRoot) {
        IOFreeData(scratch, XRING_IOSURFACE_LOCK_RESULT_BYTES);
        return false;
    }
    kctx.holderUc2022 = d5500CopyHolderClientForPid(kctx.surfaceRoot, clientPid);
    if (!kctx.holderUc2022) {
        kctx.surfaceRoot->release();
        IOFreeData(scratch, XRING_IOSURFACE_LOCK_RESULT_BYTES);
        return false;
    }

    IOUserClient *openedUc = nullptr;
    IOReturn openKr = kctx.surfaceRoot->newUserClient(current_task(), nullptr, 0u, nullptr, &openedUc);
    if (openKr == kIOReturnSuccess && openedUc != nullptr) {
        kctx.kernelUc2022 = OSDynamicCast(IOUserClient2022, openedUc);
        if (kctx.kernelUc2022) {
            kctx.ownsKernelUc = true;
        } else {
            openedUc->release();
        }
    }
    if (!kctx.kernelUc2022) {
        kctx.kernelUc2022 = kctx.holderUc2022;
        kctx.ownsKernelUc = false;
    }

    struct XringIoSurfaceView view;
    memset(&view, 0, sizeof(view));
    uint32_t port = 0u;
    int rc = d5500IoSurfSel23(&kctx, surfaceId, 0ULL, &port);
    if (rc == 0 && port != 0u) {
        rc = d5500IoSurfSel22(&kctx, port, scratch, XRING_IOSURFACE_LOCK_RESULT_BYTES);
        /* Unconditional port deallocation (Red Line 5: zero Mach port leaks) */
        (void)d5500IoSurfDeallocPort(&kctx, port);
    }

    if (rc == 0) {
        /* Parse both flat 1-D ring IOSurfaces (plane_count == 0) and 2-plane NV12/P010 IOSurfaces */
        view.base         = xring_vt_le64(scratch + XRING_IOSURFACE_OFF_BASE);
        view.id           = xring_vt_le32(scratch + XRING_IOSURFACE_OFF_ID);
        view.size         = xring_vt_le64(scratch + XRING_IOSURFACE_OFF_ALLOC_SIZE);
        view.pixel_format = xring_vt_le32(scratch + XRING_IOSURFACE_OFF_PIXEL_FORMAT);
        view.plane_count  = xring_vt_le32(scratch + XRING_IOSURFACE_OFF_PLANE_COUNT);
        if (view.id == 0u || view.id != surfaceId || view.base == 0ULL ||
            view.size == 0ULL || view.plane_count > 4u) {
            rc = XRING_IOSURF_ERR_MALFORMED;
        } else {
            for (uint32_t p = 0u; p < 2u && p < view.plane_count; ++p) {
                uint32_t at = XRING_IOSURFACE_OFF_PLANES_BASE + p * XRING_IOSURFACE_PLANE_STRIDE;
                view.plane[p].width         = xring_vt_le64(scratch + at + XRING_IOSURFACE_PLANE_OFF_WIDTH);
                view.plane[p].height        = xring_vt_le64(scratch + at + XRING_IOSURFACE_PLANE_OFF_HEIGHT);
                view.plane[p].offset        = xring_vt_le64(scratch + at + XRING_IOSURFACE_PLANE_OFF_OFFSET);
                view.plane[p].bytes_per_row = xring_vt_le64(scratch + at + XRING_IOSURFACE_PLANE_OFF_BPR);
            }
        }
    }
    IOLock *glk = ensureD5500Lock();
    if (glk) IOLockLock(glk);
    gD5500SurfStats.used_uc2022_only = true;
    gD5500SurfStats.sel23_calls++;
    if (port != 0u) {
        gD5500SurfStats.sel22_calls++;
        gD5500SurfStats.port_deallocs++;
    }
    if (rc == 0) gD5500SurfStats.lookups_ok++;
    else gD5500SurfStats.lookups_failed++;
    if (glk) IOLockUnlock(glk);

    IOFreeData(scratch, XRING_IOSURFACE_LOCK_RESULT_BYTES);

    IOMemoryDescriptor *md = nullptr;
    IOMemoryMap *map = nullptr;
    uint8_t *kva = nullptr;
    int mapStage = 0;

    if (rc == 0 && view.base != 0ULL && view.size != 0ULL && view.size <= (64ULL * 1024ULL * 1024ULL)) {
        /* Keep kernelUc2022 alive until md->prepare()+md->map() finishes wiring pages,
         * so temporary clientTask mappings stay valid during cross-process IOSurface handoff. */
        md = IOMemoryDescriptor::withAddressRange(
            static_cast<mach_vm_address_t>(view.base),
            static_cast<mach_vm_size_t>(view.size),
            kIODirectionInOut,
            clientTask);
        if (!md) {
            mapStage = 1;
        } else if (md->prepare(kIODirectionInOut) != kIOReturnSuccess) {
            md->release();
            md = nullptr;
            mapStage = 2;
        } else {
            map = md->map();
            if (!map) {
                md->complete(kIODirectionInOut);
                md->release();
                md = nullptr;
                mapStage = 3;
            } else {
                kva = reinterpret_cast<uint8_t *>(map->getVirtualAddress());
                if (!kva) {
                    map->release();
                    map = nullptr;
                    md->complete(kIODirectionInOut);
                    md->release();
                    md = nullptr;
                    mapStage = 4;
                }
            }
        }
    } else {
        mapStage = -1;
    }

    if (kctx.ownsKernelUc && kctx.kernelUc2022) {
        kctx.kernelUc2022->clientClose();
        kctx.kernelUc2022->release();
    }
    kctx.holderUc2022->release();
    kctx.surfaceRoot->release();

    if (!kva) {
        if (__atomic_add_fetch(&gD5500ErrLogCount, 1u, __ATOMIC_RELAXED) <= 32u) {
            kprintf("[XRING_D5500] mapSurf FAIL sid=%u pid=%d rc=%d stage=%d base=0x%llx sz=0x%llx\n",
                    surfaceId, clientPid, rc, mapStage,
                    static_cast<unsigned long long>(view.base),
                    static_cast<unsigned long long>(view.size));
        }
        return false;
    }
    /* Defense-in-depth WC cache flush on first map (paired with pmap_wc_fix.o) */
    d5500CacheCleanInvalPoC(kva, static_cast<size_t>(view.size));

    out->inUse = true;
    out->surfaceId = surfaceId;
    out->refCount = 1u;
    out->md = md;
    out->map = map;
    out->kva = kva;
    out->size = static_cast<size_t>(view.size);
    out->view = view;
    return true;
}

static void d5500UnmapClientSurface(D5500MappedSurface *s)
{
    if (!s || !s->inUse) return;
    if (s->map) { s->map->release(); s->map = nullptr; }
    if (s->md) {
        s->md->complete(kIODirectionInOut);
        s->md->release();
        s->md = nullptr;
    }
    s->kva = nullptr;
    s->size = 0u;
    s->bufferIndex = XRING_D5500_INVALID_BUF_INDEX;
    s->surfaceId = 0u;
    s->refCount = 0u;
    s->inUse = false;
}

/* ============================================================================
 * Per-Session H.264 Decoder State & DMA Pool (Heap-Allocated, Zero Stack Bloat)
 * ============================================================================ */

struct D5500DecodeJob {
    uint32_t sessionId;
    uint32_t frameNum;
    uint32_t outputBufIndex;
    uint32_t bitstreamSize;
    uint32_t ringOffset;
    uint32_t resultRingOffset;
    uint32_t resultSlot;
    uint8_t  dropOutput;
    uint32_t nalCount;
    uint32_t nalOffsets[XRING_D5500_MAX_NALS_PER_FRAME];
    uint32_t nalSizes[XRING_D5500_MAX_NALS_PER_FRAME];
};

struct D5500Session {
    bool     active;
    uint32_t sessionId;
    uint8_t  codec;          /* XRING_D5500_CODEC_H264 (2) or XRING_D5500_CODEC_HEVC (3) */
    uint32_t initWidth;
    uint32_t initHeight;
    uint32_t ringSurfaceId;
    uint8_t  naluLenSize;
    uint32_t resultSlots;
    uint32_t nextResultSlot;
    bool     hwAcquired;
    bool     firstFrameLogged;

    /* H.264 parser & DPB state */
    struct XringH264Sps sps[XRING_H264_MAX_SPS];
    struct XringH264Pps pps[XRING_H264_MAX_PPS];
    struct XringH264Dpb dpb;
    struct XringH264SliceHeader curSh;
    struct XringVdecH264FrameBuffers curFb;
    uint8_t  rbspScratch[XRING_H264_RBSP_SCRATCH_BYTES];

    /* HEVC Main/Main10 parser & DPB state (heap-resident -> zero stack bloat) */
    struct XringHevcVps hevcVps[XRING_HEVC_MAX_VPS];
    struct XringHevcSps hevcSps[XRING_HEVC_MAX_SPS];
    struct XringHevcPps hevcPps[XRING_HEVC_MAX_PPS];
    struct XringHevcDpb hevcDpb;
    struct XringHevcSliceHeader curHevcSh;
    struct XringVdecHevcFrameBuffers curHevcFb;
    struct XringHevcScanScratch hevcScratch;

    uint32_t swregs[XRING_VC9000D_SWREG_COUNT];

    /* Session DMA pool (< 8 GiB / < 40b contiguous) */
    D5500DmaBuf cmdBuf;       /* 32 KiB: +0x0000 VCMD, +0x1000 status, +0x2000 QTABLE/tile, +0x3000 scale */
    D5500DmaBuf streamBuf;    /* 2 MiB Annex-B stream buffer */
    D5500DmaBuf vertMvBuf;    /* 64 KiB */
    D5500DmaBuf auxEdgeBuf;   /* 64 KiB */
    D5500DmaBuf vertFiltBuf;  /* 256 KiB */
    D5500DmaBuf saoFiltBuf;   /* 256 KiB (HEVC SAO line buffer) */
    D5500DmaBuf bsdCtrlBuf;   /* 64 KiB (HEVC BSD control buffer) */
    D5500DmaBuf ppuBuf;       /* Raster NV12 (8b) or P010LE (10b) staging */
    uint32_t    dpbPoolW;
    uint32_t    dpbPoolH;
    uint32_t    dpbPoolCount;
    uint8_t     dpbPoolBitDepth;
    bool        dpbPoolPpuP010;
    D5500DmaBuf dpbPool[XRING_H264_MAX_DPB_POOL];
    size_t      dpbUvOff;
    size_t      dpbDmvOff;
    size_t      ppuUvOff;

    /* Linear scratch buffers for ring copy & Annex-B normalization */
    uint8_t *ringCopyBuf;
    uint8_t *annexbBuf;
    size_t   scratchCap;
};

static void d5500FreeDpbPool(D5500Session *s)
{
    if (!s) return;
    for (uint32_t i = 0u; i < XRING_H264_MAX_DPB_POOL; ++i) {
        d5500DmaFree(&s->dpbPool[i]);
    }
    d5500DmaFree(&s->ppuBuf);
    s->dpbPoolW = 0u;
    s->dpbPoolH = 0u;
    s->dpbPoolCount = 0u;
    s->dpbPoolBitDepth = 0u;
    s->dpbPoolPpuP010 = false;
}

static bool d5500EnsureDpbPool(D5500Session *s,
                               uint32_t codedW,
                               uint32_t codedH,
                               uint32_t maxRefs,
                               uint8_t bitDepth,
                               bool ppuIsP010)
{
    if (!s || codedW < 16u || codedH < 16u ||
        codedW > XRING_D5500_MAX_WIDTH || codedH > XRING_D5500_MAX_HEIGHT) {
        return false;
    }
    if (bitDepth != 8u && bitDepth != 10u) bitDepth = 8u;
    uint32_t wantSlots = maxRefs + 1u;
    if (wantSlots < 2u) wantSlots = 2u;
    if (wantSlots > XRING_H264_MAX_DPB_POOL) wantSlots = XRING_H264_MAX_DPB_POOL;

    if (s->dpbPoolW == codedW && s->dpbPoolH == codedH &&
        s->dpbPoolCount >= wantSlots && s->dpbPoolBitDepth == bitDepth &&
        s->dpbPoolPpuP010 == ppuIsP010) {
        return true;
    }
    d5500FreeDpbPool(s);

    uint32_t decStride = xring_vdec_hevc_dec_stride(static_cast<uint16_t>(codedW), bitDepth);
    size_t yRows4    = (static_cast<size_t>(codedH) + 3u) / 4u;
    size_t uvRows4   = (static_cast<size_t>(codedH / 2u) + 3u) / 4u;
    size_t dpbYBytes = ((yRows4 * static_cast<size_t>(decStride)) + 0xFFFu) & ~static_cast<size_t>(0xFFFu);
    size_t dpbUvBytes = ((uvRows4 * static_cast<size_t>(decStride)) + 0xFFFu) & ~static_cast<size_t>(0xFFFu);
    size_t blk16Total = static_cast<size_t>((codedW + 15u) / 16u) * static_cast<size_t>((codedH + 15u) / 16u);
    size_t dmvBytes  = ((blk16Total * 64u + 4096u) + 0xFFFu) & ~static_cast<size_t>(0xFFFu);
    size_t slotBytes = dpbYBytes + dpbUvBytes + dmvBytes;

    size_t ppuRowBytes = ppuIsP010 ? (static_cast<size_t>(codedW) * 2u) : static_cast<size_t>(codedW);
    size_t ppuYBytes   = ((ppuRowBytes * static_cast<size_t>(codedH)) + 0xFFFu) & ~static_cast<size_t>(0xFFFu);
    size_t ppuUvBytes  = ((ppuRowBytes * static_cast<size_t>(codedH / 2u)) + 0xFFFu) & ~static_cast<size_t>(0xFFFu);

    s->dpbUvOff = dpbYBytes;
    s->dpbDmvOff = dpbYBytes + dpbUvBytes;
    s->ppuUvOff = ppuYBytes;

    if (!d5500DmaAlloc(&s->ppuBuf, ppuYBytes + ppuUvBytes)) {
        return false;
    }
    for (uint32_t i = 0u; i < wantSlots; ++i) {
        if (!d5500DmaAlloc(&s->dpbPool[i], slotBytes)) {
            d5500FreeDpbPool(s);
            return false;
        }
    }
    s->dpbPoolW = codedW;
    s->dpbPoolH = codedH;
    s->dpbPoolCount = wantSlots;
    s->dpbPoolBitDepth = bitDepth;
    s->dpbPoolPpuP010 = ppuIsP010;
    xring_h264_dpb_reset(&s->dpb, maxRefs, wantSlots);
    xring_hevc_dpb_reset(&s->hevcDpb, wantSlots);
    return true;
}

static bool d5500EnsureStreamBuf(D5500Session *s, size_t needBytes)
{
    if (!s || needBytes == 0u || needBytes > kD5500MaxStreamBytes) return false;
    if (s->streamBuf.va != nullptr && s->streamBuf.size >= needBytes) return true;
    size_t growSz = (needBytes + (256u * 1024u) - 1u) & ~static_cast<size_t>((256u * 1024u) - 1u);
    if (growSz > kD5500MaxStreamBytes) growSz = kD5500MaxStreamBytes;
    D5500DmaBuf nextBuf;
    if (!d5500DmaAlloc(&nextBuf, growSz)) return false;
    d5500DmaFree(&s->streamBuf);
    s->streamBuf = nextBuf;
    return true;
}

static bool d5500SessionAllocBase(D5500Session *s)
{
    if (!d5500DmaAlloc(&s->cmdBuf, kD5500CmdBufBytes)) return false;
    if (!d5500DmaAlloc(&s->streamBuf, kD5500InitStreamBytes)) return false;
    if (!d5500DmaAlloc(&s->vertMvBuf, kD5500VertMvBytes)) return false;
    if (!d5500DmaAlloc(&s->auxEdgeBuf, kD5500AuxEdgeBytes)) return false;
    if (!d5500DmaAlloc(&s->vertFiltBuf, kD5500VertFiltBytes)) return false;
    if (!d5500DmaAlloc(&s->saoFiltBuf, kD5500SaoFiltBytes)) return false;
    if (!d5500DmaAlloc(&s->bsdCtrlBuf, kD5500BsdCtrlBytes)) return false;
    s->ringCopyBuf = reinterpret_cast<uint8_t *>(IOMallocZeroData(kD5500MaxStreamBytes));
    s->annexbBuf = reinterpret_cast<uint8_t *>(IOMallocZeroData(kD5500MaxStreamBytes));
    if (!s->ringCopyBuf || !s->annexbBuf) return false;
    s->scratchCap = kD5500MaxStreamBytes;
    return true;
}

static void d5500SessionFreeAll(D5500Session *s)
{
    if (!s) return;
    d5500FreeDpbPool(s);
    d5500DmaFree(&s->cmdBuf);
    d5500DmaFree(&s->streamBuf);
    d5500DmaFree(&s->vertMvBuf);
    d5500DmaFree(&s->auxEdgeBuf);
    d5500DmaFree(&s->vertFiltBuf);
    d5500DmaFree(&s->saoFiltBuf);
    d5500DmaFree(&s->bsdCtrlBuf);
    if (s->ringCopyBuf) { IOFreeData(s->ringCopyBuf, s->scratchCap); s->ringCopyBuf = nullptr; }
    if (s->annexbBuf)   { IOFreeData(s->annexbBuf, s->scratchCap); s->annexbBuf = nullptr; }
    if (s->hwAcquired) {
        (void)xring_vcodec_d5500_hw_release();
        s->hwAcquired = false;
    }
    s->active = false;
}

} // namespace

/* ============================================================================
 * IOKit Classes: AppleD5500 (IOService) & AppleD5500UserClient (IOUserClient)
 * ============================================================================ */

class AppleD5500UserClient;

class AppleD5500 : public IOService {
    OSDeclareDefaultStructors(AppleD5500)
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask,
                           void *securityID,
                           UInt32 type,
                           OSDictionary *properties,
                           IOUserClient **handler) override;
};

class AppleD5500UserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleD5500UserClient)
public:
    bool initWithTask(task_t owningTask,
                      void *securityToken,
                      UInt32 type,
                      OSDictionary *properties) override;
    bool start(IOService *provider) override;
    IOReturn clientClose(void) override;
    void stop(IOService *provider) override;
    void free(void) override;
    IOReturn externalMethod(uint32_t selector,
                            IOExternalMethodArguments *arguments,
                            IOExternalMethodDispatch *dispatch,
                            OSObject *target,
                            void *reference) override;

    static void workerEntry(void *param, wait_result_t wr);

private:
    IOReturn handleCreateDecoder(IOExternalMethodArguments *args);
    IOReturn handleDestroyDecoder(IOExternalMethodArguments *args);
    IOReturn handleDecodeFrame(IOExternalMethodArguments *args);
    IOReturn handleMapPixelBuffer(IOExternalMethodArguments *args);
    IOReturn handleUnmapPixelBuffer(IOExternalMethodArguments *args);
    IOReturn handleSetCryptSession(IOExternalMethodArguments *args);
    IOReturn handleSetCallback(IOExternalMethodArguments *args);

    D5500MappedSurface *findSurfaceByIndexLocked(uint32_t bufferIndex);
    D5500MappedSurface *mapSurfaceByIndexLocked(uint32_t bufferIndex, uint32_t surfaceId);
    void unmapSurfaceByIndexLocked(uint32_t bufferIndex);
    void unmapAllSurfacesLocked(void);
    void startWorkerLocked(void);
    void stopWorkerAndDrain(void);
    void processJob(const D5500DecodeJob &job);

    AppleD5500         *fProvider;
    task_t              fTask;
    int                 fClientPid;
    IOLock             *fLock;
    D5500Session       *fSession;
    D5500MappedSurface *fSurfaces; /* array[kD5500MaxMappedSurfaces] */

    /* Async callback state (Selector 7) */
    bool                fAsyncRegistered;
    OSAsyncReference64  fAsyncRef;
    uint64_t            fAsyncCbFn;
    uint64_t            fAsyncRefcon;

    /* Serialized worker thread + bounded job queue */
    D5500DecodeJob     *fJobs;     /* array[kD5500JobQueueCap] */
    D5500DecodeJob     *fActiveJob;/* heap-resident active job (keeps stack < 512 B) */
    uint32_t            fJobHead;
    uint32_t            fJobTail;
    uint32_t            fJobCount;
    bool                fWorkerRunning;
    bool                fWorkerStop;
    bool                fWorkerExited;
};

OSDefineMetaClassAndStructors(AppleD5500, IOService)
OSDefineMetaClassAndStructors(AppleD5500UserClient, IOUserClient)

/* ============================================================================
 * AppleD5500 IOService Implementation
 * ============================================================================ */

bool AppleD5500::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    setProperty("IOUserClientClass", "AppleD5500UserClient");
    /* 24A446 MACF sandbox grant (includes videocodecd + 15-char BSD p_comm prefixes) */
    setProperty("NativeSandboxGrantProcess",
                "videocodecd,VTDecoderXPCSer,VTDecoderXPCService,mediaserverd,com.apple.WebKi,com.apple.WebKit.GPU,avconferenced,SpringBoard,vt_d5500_probe");
    /* vcodec@2.2: expose both H.264 (codec=2) and HEVC Main/Main10 (codec=3) on VC9000D */
    setProperty("HEVCSupported", kOSBooleanTrue);
    setProperty("AppleD5500CodecName", "XringVC9000D-H264+HEVC");
    return true;
}

void AppleD5500::stop(IOService *provider)
{
    IOService::stop(provider);
}

IOReturn AppleD5500::newUserClient(task_t owningTask,
                                   void *securityID,
                                   UInt32 type,
                                   OSDictionary *properties,
                                   IOUserClient **handler)
{
    char procName[32];
    procName[0] = '\0';
    proc_selfname(procName, static_cast<int>(sizeof(procName)));
    int pid = proc_selfpid();

    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;
    if (__atomic_load_n(&violin_knob_vcodec_d5500, __ATOMIC_ACQUIRE) == 0u) {
        if (__atomic_add_fetch(&gD5500ErrLogCount, 1u, __ATOMIC_RELAXED) <= 32u) {
            kprintf("[XRING_D5500] newUserClient REJECT(knob=0) proc=%s pid=%d type=%u\n",
                    procName, pid, static_cast<unsigned>(type));
        }
        return kIOReturnNotOpen;
    }
    /* 24A446 H264H8 opens with type=1; allow type=0 for direct probe compatibility */
    if (type != 1u && type != 0u) {
        if (__atomic_add_fetch(&gD5500ErrLogCount, 1u, __ATOMIC_RELAXED) <= 32u) {
            kprintf("[XRING_D5500] newUserClient REJECT(bad type) proc=%s pid=%d type=%u\n",
                    procName, pid, static_cast<unsigned>(type));
        }
        return kIOReturnBadArgument;
    }
    AppleD5500UserClient *uc = OSTypeAlloc(AppleD5500UserClient);
    if (!uc) return kIOReturnNoMemory;
    if (!uc->initWithTask(owningTask, securityID, type, properties)) {
        uc->release();
        if (__atomic_add_fetch(&gD5500ErrLogCount, 1u, __ATOMIC_RELAXED) <= 32u) {
            kprintf("[XRING_D5500] newUserClient FAIL(initWithTask) proc=%s pid=%d type=%u\n",
                    procName, pid, static_cast<unsigned>(type));
        }
        return kIOReturnError;
    }
    if (!uc->attach(this)) {
        uc->release();
        return kIOReturnError;
    }
    if (!uc->start(this)) {
        uc->detach(this);
        uc->release();
        return kIOReturnError;
    }
    if (__atomic_add_fetch(&gD5500OpenLogCount, 1u, __ATOMIC_RELAXED) <= 16u) {
        kprintf("[XRING_D5500] newUserClient OK proc=%s pid=%d type=%u\n",
                procName, pid, static_cast<unsigned>(type));
    }
    *handler = uc;
    return kIOReturnSuccess;
}

/* ============================================================================
 * AppleD5500UserClient Implementation
 * ============================================================================ */

bool AppleD5500UserClient::initWithTask(task_t owningTask,
                                        void *securityToken,
                                        UInt32 type,
                                        OSDictionary *properties)
{
    if (!IOUserClient::initWithTask(owningTask, securityToken, type, properties)) {
        return false;
    }
    fProvider = nullptr;
    fTask = owningTask;
    fClientPid = proc_selfpid();
    fLock = IOLockAlloc();
    fSession = nullptr;
    fSurfaces = reinterpret_cast<D5500MappedSurface *>(
        IOMallocZeroData(sizeof(D5500MappedSurface) * kD5500MaxMappedSurfaces));
    fJobs = reinterpret_cast<D5500DecodeJob *>(
        IOMallocZeroData(sizeof(D5500DecodeJob) * kD5500JobQueueCap));
    fActiveJob = reinterpret_cast<D5500DecodeJob *>(
        IOMallocZeroData(sizeof(D5500DecodeJob)));
    fAsyncRegistered = false;
    memset(fAsyncRef, 0, sizeof(fAsyncRef));
    fAsyncCbFn = 0ULL;
    fAsyncRefcon = 0ULL;
    fJobHead = 0u;
    fJobTail = 0u;
    fJobCount = 0u;
    fWorkerRunning = false;
    fWorkerStop = false;
    fWorkerExited = true;
    return (fLock != nullptr && fSurfaces != nullptr && fJobs != nullptr && fActiveJob != nullptr);
}

bool AppleD5500UserClient::start(IOService *provider)
{
    if (!IOUserClient::start(provider)) return false;
    setProperty("NativeSandboxGrant", kOSBooleanTrue);
    setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
    fProvider = OSDynamicCast(AppleD5500, provider);
    if (!fProvider) return false;
    return true;
}

void AppleD5500UserClient::stopWorkerAndDrain(void)
{
    if (!fLock) return;
    IOLockLock(fLock);
    bool wasRunning = fWorkerRunning;
    fWorkerStop = true;
    IOLockWakeup(fLock, &fJobCount, false);
    if (wasRunning) {
        while (!fWorkerExited) {
            IOLockSleep(fLock, &fWorkerExited, THREAD_UNINT);
        }
    }
    fWorkerRunning = false;
    fJobHead = 0u;
    fJobTail = 0u;
    fJobCount = 0u;
    IOLockUnlock(fLock);
}

void AppleD5500UserClient::unmapAllSurfacesLocked(void)
{
    if (!fSurfaces) return;
    for (uint32_t i = 0u; i < kD5500MaxMappedSurfaces; ++i) {
        if (fSurfaces[i].inUse) {
            d5500UnmapClientSurface(&fSurfaces[i]);
        }
    }
}

IOReturn AppleD5500UserClient::clientClose(void)
{
    stopWorkerAndDrain();
    if (fLock) IOLockLock(fLock);
    if (fSession) {
        if (fSession->active) {
            __atomic_sub_fetch(&gD5500ActiveSessions, 1u, __ATOMIC_RELAXED);
        }
        d5500SessionFreeAll(fSession);
        IOFreeData(fSession, sizeof(D5500Session));
        fSession = nullptr;
    }
    unmapAllSurfacesLocked();
    fAsyncRegistered = false;
    if (fLock) IOLockUnlock(fLock);
    terminate();
    return kIOReturnSuccess;
}

void AppleD5500UserClient::stop(IOService *provider)
{
    stopWorkerAndDrain();
    IOUserClient::stop(provider);
}

void AppleD5500UserClient::free(void)
{
    stopWorkerAndDrain();
    if (fLock) {
        IOLockLock(fLock);
        if (fSession) {
            if (fSession->active) {
                __atomic_sub_fetch(&gD5500ActiveSessions, 1u, __ATOMIC_RELAXED);
            }
            d5500SessionFreeAll(fSession);
            IOFreeData(fSession, sizeof(D5500Session));
            fSession = nullptr;
        }
        unmapAllSurfacesLocked();
        IOLockUnlock(fLock);
        IOLockFree(fLock);
        fLock = nullptr;
    }
    if (fSurfaces) {
        IOFreeData(fSurfaces, sizeof(D5500MappedSurface) * kD5500MaxMappedSurfaces);
        fSurfaces = nullptr;
    }
    if (fJobs) {
        IOFreeData(fJobs, sizeof(D5500DecodeJob) * kD5500JobQueueCap);
        fJobs = nullptr;
    }
    if (fActiveJob) {
        IOFreeData(fActiveJob, sizeof(D5500DecodeJob));
        fActiveJob = nullptr;
    }
    IOUserClient::free();
}

D5500MappedSurface *AppleD5500UserClient::findSurfaceByIndexLocked(uint32_t bufferIndex)
{
    if (!fSurfaces || bufferIndex == XRING_D5500_INVALID_BUF_INDEX) return nullptr;
    for (uint32_t i = 0u; i < kD5500MaxMappedSurfaces; ++i) {
        if (fSurfaces[i].inUse && fSurfaces[i].bufferIndex == bufferIndex) {
            return &fSurfaces[i];
        }
    }
    return nullptr;
}

D5500MappedSurface *AppleD5500UserClient::mapSurfaceByIndexLocked(uint32_t bufferIndex, uint32_t surfaceId)
{
    if (!fSurfaces || surfaceId == 0u || bufferIndex == XRING_D5500_INVALID_BUF_INDEX) return nullptr;
    for (uint32_t i = 0u; i < kD5500MaxMappedSurfaces; ++i) {
        if (fSurfaces[i].inUse && fSurfaces[i].bufferIndex == bufferIndex) {
            if (fSurfaces[i].surfaceId == surfaceId) {
                fSurfaces[i].refCount++;
                return &fSurfaces[i];
            }
            /* Re-binding same pool slot to a new IOSurfaceID */
            d5500UnmapClientSurface(&fSurfaces[i]);
            break;
        }
    }
    /* Unlock while calling into IOSurfaceRoot to avoid lock ordering inversions */
    task_t t = fTask;
    int pid = fClientPid;
    IOLockUnlock(fLock);
    D5500MappedSurface tmp;
    memset(&tmp, 0, sizeof(tmp));
    bool ok = d5500MapClientSurface(t, pid, surfaceId, &tmp);
    IOLockLock(fLock);
    if (!ok) return nullptr;
    tmp.bufferIndex = bufferIndex;

    /* Re-check if another call mapped the same bufferIndex concurrently */
    for (uint32_t i = 0u; i < kD5500MaxMappedSurfaces; ++i) {
        if (fSurfaces[i].inUse && fSurfaces[i].bufferIndex == bufferIndex) {
            if (fSurfaces[i].surfaceId == surfaceId) {
                d5500UnmapClientSurface(&tmp);
                fSurfaces[i].refCount++;
                return &fSurfaces[i];
            }
            d5500UnmapClientSurface(&fSurfaces[i]);
            fSurfaces[i] = tmp;
            return &fSurfaces[i];
        }
    }
    for (uint32_t i = 0u; i < kD5500MaxMappedSurfaces; ++i) {
        if (!fSurfaces[i].inUse) {
            fSurfaces[i] = tmp;
            return &fSurfaces[i];
        }
    }
    d5500UnmapClientSurface(&tmp);
    return nullptr;
}

void AppleD5500UserClient::unmapSurfaceByIndexLocked(uint32_t bufferIndex)
{
    if (!fSurfaces || bufferIndex == XRING_D5500_INVALID_BUF_INDEX) return;
    for (uint32_t i = 0u; i < kD5500MaxMappedSurfaces; ++i) {
        if (fSurfaces[i].inUse && fSurfaces[i].bufferIndex == bufferIndex) {
            if (fSurfaces[i].refCount > 1u) {
                fSurfaces[i].refCount--;
            } else {
                d5500UnmapClientSurface(&fSurfaces[i]);
            }
            return;
        }
    }
}

void AppleD5500UserClient::startWorkerLocked(void)
{
    if (fWorkerRunning) return;
    fWorkerStop = false;
    fWorkerExited = false;
    fWorkerRunning = true;
    retain();
    thread_t thr = nullptr;
    kern_return_t kr = kernel_thread_start(workerEntry, this, &thr);
    if (kr != KERN_SUCCESS) {
        fWorkerRunning = false;
        fWorkerExited = true;
        release();
        return;
    }
    if (thr) thread_deallocate(thr);
}

void AppleD5500UserClient::workerEntry(void *param, wait_result_t)
{
    auto *self = reinterpret_cast<AppleD5500UserClient *>(param);
    if (!self) return;

    IOLockLock(self->fLock);
    for (;;) {
        while (self->fJobCount == 0u && !self->fWorkerStop) {
            IOLockSleep(self->fLock, &self->fJobCount, THREAD_UNINT);
        }
        if (self->fJobCount == 0u && self->fWorkerStop) {
            break;
        }
        *(self->fActiveJob) = self->fJobs[self->fJobHead];
        self->fJobHead = (self->fJobHead + 1u) % kD5500JobQueueCap;
        self->fJobCount--;
        IOLockUnlock(self->fLock);

        self->processJob(*(self->fActiveJob));

        IOLockLock(self->fLock);
    }
    self->fWorkerExited = true;
    IOLockWakeup(self->fLock, &self->fWorkerExited, false);
    IOLockUnlock(self->fLock);
    self->release();
}

void AppleD5500UserClient::processJob(const D5500DecodeJob &job)
{
    uint32_t decodeErr = 0u;
    uint32_t sw1 = 0u, irq = 0u, cyc = 0u, dtUs = 0u;
    uint8_t *ringKva = nullptr;
    size_t ringSize = 0u;
    D5500Session *sess = nullptr;

    IOLockLock(fLock);
    sess = fSession;
    if (!sess || !sess->active || sess->sessionId != job.sessionId) {
        IOLockUnlock(fLock);
        return;
    }
    D5500MappedSurface *ringSurf = findSurfaceByIndexLocked(XRING_D5500_RING_BUF_INDEX);
    if (!ringSurf && sess->ringSurfaceId != 0u) {
        ringSurf = mapSurfaceByIndexLocked(XRING_D5500_RING_BUF_INDEX, sess->ringSurfaceId);
    }
    if (ringSurf) {
        ringKva = ringSurf->kva;
        ringSize = ringSurf->size;
    }
    IOLockUnlock(fLock);

    do {
        if (!ringKva || ringSize == 0u) {
            decodeErr = 1u; /* missing ring surface */
            break;
        }
        if (xring_vcodec_is_qemu() != 0u) {
            decodeErr = 2u; /* QEMU guard: never touch VDEC MMIO */
            break;
        }

        /* 1. WC cache invalidation before reading client ring bitstream */
        d5500CacheCleanInvalPoC(ringKva, ringSize);

        /* 2. Copy bitstream slice from ring buffer (safe modulo wrap) */
        {
            size_t ringDataCap = (job.resultRingOffset > 0u && job.resultRingOffset <= ringSize)
                                     ? static_cast<size_t>(job.resultRingOffset)
                                     : ringSize;
            if (xring_d5500_ring_copy(ringKva, ringDataCap, job.ringOffset, job.bitstreamSize,
                                      sess->ringCopyBuf, sess->scratchCap) != 0) {
                decodeErr = 3u;
                break;
            }
        }

        /* 3. Normalize Annex-B / nal_offsets / AVCC -> clean Annex-B */
        size_t annexbLen = 0u;
        if (xring_d5500_normalize_au_to_annexb(sess->ringCopyBuf, job.bitstreamSize,
                                               job.nalCount ? job.nalOffsets : nullptr,
                                               job.nalCount ? job.nalSizes : nullptr,
                                               job.nalCount, sess->naluLenSize,
                                               sess->annexbBuf, sess->scratchCap, &annexbLen) != 0) {
            decodeErr = 4u;
            break;
        }

        if (sess->codec == XRING_D5500_CODEC_HEVC) {
            /* =====================================================================
             * HEVC Main (8-bit NV12) & Main10 (10-bit P010LE) VC9000D Decode Path
             * ===================================================================== */
            struct XringHevcAuScanResult hscan;
            if (xring_hevc_scan_annexb_au(sess->annexbBuf, annexbLen,
                                          sess->hevcVps, sess->hevcSps, sess->hevcPps,
                                          &sess->hevcScratch, &hscan) != 0) {
                decodeErr = 205u;
                break;
            }
            struct XringHevcSliceHeader &hsh = sess->curHevcSh;
            int shRc = xring_hevc_parse_slice_header(hscan.slice_nal_hdr0, hscan.slice_nal_hdr1,
                                                     sess->annexbBuf + hscan.slice_payload_offset,
                                                     hscan.slice_payload_len,
                                                     sess->hevcSps, sess->hevcPps,
                                                     sess->hevcScratch.rbsp,
                                                     sizeof(sess->hevcScratch.rbsp), &hsh);
            if (shRc != 0) {
                decodeErr = static_cast<uint32_t>(220 - shRc);
                break;
            }
            const struct XringHevcPps *hpps = &sess->hevcPps[hsh.pps_id];
            const struct XringHevcSps *hsps = &sess->hevcSps[hpps->sps_id];

            /* Inspect client output IOSurface pixel format BEFORE sizing PPU0 (8b NV12 vs 10b P010LE) */
            uint8_t *dstBase = nullptr;
            size_t dstSize = 0u;
            struct XringIoSurfaceView oview;
            memset(&oview, 0, sizeof(oview));
            bool wantOutput = (job.dropOutput == 0u && job.outputBufIndex != XRING_D5500_INVALID_BUF_INDEX);
            if (wantOutput) {
                IOLockLock(fLock);
                D5500MappedSurface *outSurf = findSurfaceByIndexLocked(job.outputBufIndex);
                if (outSurf) {
                    dstBase = outSurf->kva;
                    dstSize = outSurf->size;
                    oview = outSurf->view;
                }
                IOLockUnlock(fLock);
                if (!dstBase || dstSize == 0u) {
                    decodeErr = 12u;
                    break;
                }
            }

            if (wantOutput && xring_d5500_fourcc_is_10bit_packed(oview.pixel_format)) {
                /* Reject Apple 5B/4px packed 10-bit ('p420'/'pf20') cleanly rather than
                 * blitting 2B/px P010LE or 1B/px NV12 into a packed-stride IOSurface. */
                decodeErr = 15u;
                break;
            }

            bool surfIsP010  = wantOutput && xring_d5500_fourcc_is_10bit_p010(oview.pixel_format);
            bool streamIs10b = (hsps->bit_depth_luma > 8u || hsps->bit_depth_chroma > 8u);
            bool useP010Ppu  = (surfIsP010 || streamIs10b);
            uint8_t dpbBd    = streamIs10b ? 10u : 8u;
            uint32_t maxRefs = (hsps->max_dec_pic_buffering > 0u)
                                   ? static_cast<uint32_t>(hsps->max_dec_pic_buffering) : 6u;

            if (!d5500EnsureDpbPool(sess, hsps->pic_width, hsps->pic_height, maxRefs, dpbBd, useP010Ppu)) {
                decodeErr = 6u;
                break;
            }
            if (!d5500EnsureStreamBuf(sess, hscan.vcl_stream_len + 64u)) {
                decodeErr = 7u;
                break;
            }
            if (!sess->hwAcquired) {
                uint32_t vcdId = 0u, vcdBld = 0u;
                if (xring_vcodec_d5500_hw_acquire(&vcdId, &vcdBld) != 0) {
                    decodeErr = 8u;
                    break;
                }
                sess->hwAcquired = true;
            }

            int32_t curPoc = xring_hevc_compute_poc(&sess->hevcDpb, hsps, &hsh);
            xring_hevc_dpb_prepare_refs(&sess->hevcDpb, hsps, &hsh, curPoc);
            uint8_t curPoolIdx = xring_hevc_dpb_pick_free_pool_idx(&sess->hevcDpb);

            memcpy(sess->streamBuf.va, sess->annexbBuf + hscan.slice_sc_offset, hscan.vcl_stream_len);
            memset(sess->streamBuf.va + hscan.vcl_stream_len, 0, 64u);

            uint8_t *tileVa  = sess->cmdBuf.va + kD5500QtableOff;
            uint8_t *scaleVa = sess->cmdBuf.va + kD5500ScaleListOff;
            memset(tileVa, 0, 4096u);
            if (xring_vdec_hevc_build_tile_info(hsps, hpps, reinterpret_cast<uint16_t *>(tileVa), 4096u) != 0) {
                decodeErr = 209u;
                break;
            }
            xring_hevc_pack_scaling_list_dma(
                hpps->pps_scaling_list_data_present ? &hpps->scaling : &hsps->scaling,
                scaleVa, 4096u);

            struct XringVdecHevcFrameBuffers &hfb = sess->curHevcFb;
            memset(&hfb, 0, sizeof(hfb));
            hfb.stream_pa = sess->streamBuf.pa;
            hfb.stream_len = static_cast<uint32_t>(hscan.vcl_stream_len);
            hfb.stream_buf_len = static_cast<uint32_t>((hscan.vcl_stream_len + 0xFFFu) & ~static_cast<size_t>(0xFFFu));
            if (hfb.stream_buf_len > static_cast<uint32_t>(sess->streamBuf.size)) {
                hfb.stream_buf_len = static_cast<uint32_t>(sess->streamBuf.size);
            }
            hfb.tile_info_pa  = sess->cmdBuf.pa + kD5500QtableOff;
            hfb.scale_list_pa = sess->cmdBuf.pa + kD5500ScaleListOff;
            hfb.vert_filt_pa  = sess->vertFiltBuf.pa;
            hfb.sao_filt_pa   = sess->saoFiltBuf.pa;
            hfb.bsd_ctrl_pa   = sess->bsdCtrlBuf.pa;
            hfb.vert_mv_pa    = sess->vertMvBuf.pa;
            hfb.aux_edge_pa   = sess->auxEdgeBuf.pa;
            for (uint32_t k = 0u; k < sess->dpbPoolCount; ++k) {
                hfb.pool_y_pa[k]   = sess->dpbPool[k].pa;
                hfb.pool_uv_pa[k]  = sess->dpbPool[k].pa + sess->dpbUvOff;
                hfb.pool_dmv_pa[k] = sess->dpbPool[k].pa + sess->dpbDmvOff;
            }
            hfb.cur_dpb_y_pa   = hfb.pool_y_pa[curPoolIdx];
            hfb.cur_dpb_uv_pa  = hfb.pool_uv_pa[curPoolIdx];
            hfb.cur_dpb_dmv_pa = hfb.pool_dmv_pa[curPoolIdx];
            hfb.ppu_y_pa       = sess->ppuBuf.pa;
            hfb.ppu_uv_pa      = sess->ppuBuf.pa + sess->ppuUvOff;
            hfb.ppu_out_mode   = useP010Ppu ? XRING_HEVC_PPU0_OUT_P010_10BIT : XRING_HEVC_PPU0_OUT_NV12_8BIT;
            hfb.status_pa      = sess->cmdBuf.pa + kD5500StatusOff;

            uint32_t cmdBytes = 0u;
            if (xring_vdec_hevc_build_regs(hsps, hpps, &hsh, &sess->hevcDpb, &hfb, 1u, sess->swregs) != 0 ||
                xring_vdec_hevc_build_vcmd(sess->swregs, hfb.status_pa,
                                           reinterpret_cast<uint32_t *>(sess->cmdBuf.va),
                                           4096u, &cmdBytes) != 0) {
                decodeErr = 10u;
                break;
            }

            uint32_t *statusVa = reinterpret_cast<uint32_t *>(sess->cmdBuf.va + kD5500StatusOff);
            for (uint32_t i = 0u; i < 16u; ++i) statusVa[i] = 0xDEADBEEFu;

            d5500CacheCleanPoC(sess->streamBuf.va, hfb.stream_buf_len);
            d5500CacheCleanPoC(tileVa, 4096u);
            d5500CacheCleanPoC(scaleVa, XRING_HEVC_SCALING_LIST_DMA_BYTES);
            d5500CacheCleanPoC(sess->cmdBuf.va, cmdBytes);
            d5500CacheCleanInvalPoC(statusVa, 256u);
            d5500CacheCleanInvalPoC(sess->ppuBuf.va, sess->ppuBuf.size);

            int hwRc = xring_vcodec_d5500_hw_exec_vcmd(sess->cmdBuf.pa, cmdBytes,
                                                       hfb.status_pa, statusVa,
                                                       &sw1, &irq, &cyc, &dtUs);
            d5500CacheCleanInvalPoC(statusVa, 256u);
            d5500CacheCleanInvalPoC(sess->ppuBuf.va, sess->ppuBuf.size);

            if (hwRc != 0 || (sw1 & XRING_VC9000D_SW1_DEC_RDY_INT) == 0u) {
                decodeErr = 11u;
                kprintf("[XRING_D5500] HEVC frame=%u HW FAIL rc=%d sw1=0x%08x irq=0x%x bd=%u p010=%u\n",
                        job.frameNum, hwRc, sw1, irq, static_cast<unsigned>(dpbBd), useP010Ppu ? 1u : 0u);
                break;
            }

            xring_hevc_dpb_insert_current(&sess->hevcDpb, curPoolIdx, curPoc);

            if (wantOutput) {
                uint32_t minRow = surfIsP010 ? (static_cast<uint32_t>(hsps->display_width) * 2u)
                                             : static_cast<uint32_t>(hsps->display_width);
                uint32_t dstYOff = (oview.plane_count >= 1u) ? static_cast<uint32_t>(oview.plane[0].offset) : 0u;
                uint32_t dstYStr = (oview.plane_count >= 1u && oview.plane[0].bytes_per_row >= minRow)
                                       ? static_cast<uint32_t>(oview.plane[0].bytes_per_row) : minRow;
                uint32_t dstUvOff = (oview.plane_count >= 2u)
                                        ? static_cast<uint32_t>(oview.plane[1].offset)
                                        : (dstYOff + dstYStr * hsps->display_height);
                uint32_t dstUvStr = (oview.plane_count >= 2u && oview.plane[1].bytes_per_row >= minRow)
                                        ? static_cast<uint32_t>(oview.plane[1].bytes_per_row) : dstYStr;
                size_t needEnd = static_cast<size_t>(dstUvOff) +
                                 static_cast<size_t>(dstUvStr) * static_cast<size_t>(hsps->display_height >> 1);
                if (needEnd > dstSize) {
                    decodeErr = 13u;
                    break;
                }
                uint32_t ppuRow = useP010Ppu ? (static_cast<uint32_t>(hsps->pic_width) * 2u)
                                             : static_cast<uint32_t>(hsps->pic_width);
                int cprc = 0;
                if (surfIsP010) {
                    cprc = xring_d5500_copy_p010_cropped(sess->ppuBuf.va, ppuRow,
                                                         sess->ppuBuf.va + sess->ppuUvOff, ppuRow,
                                                         dstBase + dstYOff, dstYStr,
                                                         dstBase + dstUvOff, dstUvStr,
                                                         hsps->crop_left, hsps->crop_top,
                                                         hsps->display_width, hsps->display_height);
                } else if (useP010Ppu) {
                    cprc = xring_d5500_copy_p010_to_nv12_cropped(sess->ppuBuf.va, ppuRow,
                                                                 sess->ppuBuf.va + sess->ppuUvOff, ppuRow,
                                                                 dstBase + dstYOff, dstYStr,
                                                                 dstBase + dstUvOff, dstUvStr,
                                                                 hsps->crop_left, hsps->crop_top,
                                                                 hsps->display_width, hsps->display_height);
                } else {
                    cprc = xring_d5500_copy_nv12_cropped(sess->ppuBuf.va, ppuRow,
                                                         sess->ppuBuf.va + sess->ppuUvOff, ppuRow,
                                                         dstBase + dstYOff, dstYStr,
                                                         dstBase + dstUvOff, dstUvStr,
                                                         hsps->crop_left, hsps->crop_top,
                                                         hsps->display_width, hsps->display_height);
                }
                if (cprc != 0) {
                    decodeErr = 14u;
                    break;
                }
                d5500CacheCleanPoC(dstBase, needEnd);
            }
            break;
        }

        /* 4. H.264: Scan SPS/PPS and parse slice header */
        struct XringH264AuScanResult scan;
        if (xring_h264_scan_annexb_au(sess->annexbBuf, annexbLen, sess->sps, sess->pps,
                                      sess->rbspScratch, &scan) != 0) {
            decodeErr = 5u;
            break;
        }

        struct XringH264SliceHeader &sh = sess->curSh;
        int shRc = xring_h264_parse_slice_header(scan.slice_nal_hdr,
                                                 sess->annexbBuf + scan.slice_payload_offset,
                                                 scan.slice_payload_len,
                                                 sess->sps, sess->pps,
                                                 sess->rbspScratch, sizeof(sess->rbspScratch), &sh);
        if (shRc != 0) {
            decodeErr = static_cast<uint32_t>(100 - shRc);
            break;
        }

        const struct XringH264Pps *pps = &sess->pps[sh.pps_id];
        const struct XringH264Sps *sps = &sess->sps[pps->sps_id];

        /* 5. Ensure DPB + PPU0 DMA pool matches SPS coded geometry & max_num_ref_frames */
        if (!d5500EnsureDpbPool(sess, sps->coded_width, sps->coded_height, sps->max_num_ref_frames, 8u, false)) {
            decodeErr = 6u;
            break;
        }
        if (!d5500EnsureStreamBuf(sess, scan.vcl_stream_len + 64u)) {
            decodeErr = 7u;
            break;
        }

        /* 6. Acquire VC9000D hardware power/SMMU on demand */
        if (!sess->hwAcquired) {
            uint32_t vcdId = 0u, vcdBld = 0u;
            if (xring_vcodec_d5500_hw_acquire(&vcdId, &vcdBld) != 0) {
                decodeErr = 8u;
                break;
            }
            sess->hwAcquired = true;
        }

        /* 7. Populate stream DMA, QTABLE (CABAC+POC+Scaling), SWREGs, and VCMD stream */
        uint8_t curPoolIdx = xring_h264_dpb_pick_free_pool_idx(&sess->dpb);
        int32_t curPoc = xring_h264_compute_poc(&sess->dpb, sps, &sh);

        memcpy(sess->streamBuf.va, sess->annexbBuf + scan.slice_sc_offset, scan.vcl_stream_len);
        memset(sess->streamBuf.va + scan.vcl_stream_len, 0, 64u);

        uint8_t *qtableVa = sess->cmdBuf.va + kD5500QtableOff;
        if (xring_vdec_h264_build_qtable(&sess->dpb, sps, pps, curPoc,
                                         qtableVa, kD5500CmdBufBytes - kD5500QtableOff) != 0) {
            decodeErr = 9u;
            break;
        }

        struct XringVdecH264FrameBuffers &fb = sess->curFb;
        memset(&fb, 0, sizeof(fb));
        fb.stream_pa = sess->streamBuf.pa;
        fb.stream_len = static_cast<uint32_t>(scan.vcl_stream_len);
        fb.stream_buf_len = static_cast<uint32_t>((scan.vcl_stream_len + 0xFFFu) & ~static_cast<size_t>(0xFFFu));
        if (fb.stream_buf_len > static_cast<uint32_t>(sess->streamBuf.size)) {
            fb.stream_buf_len = static_cast<uint32_t>(sess->streamBuf.size);
        }
        fb.qtable_pa = sess->cmdBuf.pa + kD5500QtableOff;
        fb.vert_mv_pa = sess->vertMvBuf.pa;
        fb.aux_edge_pa = sess->auxEdgeBuf.pa;
        fb.vert_filt_pa = sess->vertFiltBuf.pa;
        for (uint32_t k = 0u; k < sess->dpbPoolCount; ++k) {
            fb.pool_y_pa[k] = sess->dpbPool[k].pa;
            fb.pool_uv_pa[k] = sess->dpbPool[k].pa + sess->dpbUvOff;
            fb.pool_dmv_pa[k] = sess->dpbPool[k].pa + sess->dpbDmvOff;
        }
        fb.cur_dpb_y_pa = fb.pool_y_pa[curPoolIdx];
        fb.cur_dpb_uv_pa = fb.pool_uv_pa[curPoolIdx];
        fb.cur_dpb_dmv_pa = fb.pool_dmv_pa[curPoolIdx];
        fb.ppu_y_pa = sess->ppuBuf.pa;
        fb.ppu_uv_pa = sess->ppuBuf.pa + sess->ppuUvOff;
        fb.ppu_y_stride = sps->coded_width;
        fb.ppu_uv_stride = sps->coded_width;
        fb.status_pa = sess->cmdBuf.pa + kD5500StatusOff;

        uint32_t cmdBytes = 0u;
        /* Use VC9000D VCMD v1.5.0 builder (includes WREG VCMD_REG25=0xFEFFFFFF, matching DWLPrepareCmds@0x57fcc) */
        if (xring_vdec_h264_build_regs(sps, pps, &sh, &sess->dpb, &fb, 1u, sess->swregs) != 0 ||
            xring_vdec_hevc_build_vcmd(sess->swregs, fb.status_pa,
                                       reinterpret_cast<uint32_t *>(sess->cmdBuf.va),
                                       4096u, &cmdBytes) != 0) {
            decodeErr = 10u;
            break;
        }

        uint32_t *statusVa = reinterpret_cast<uint32_t *>(sess->cmdBuf.va + kD5500StatusOff);
        for (uint32_t i = 0u; i < 16u; ++i) statusVa[i] = 0xDEADBEEFu;

        d5500CacheCleanPoC(sess->streamBuf.va, fb.stream_buf_len);
        d5500CacheCleanPoC(qtableVa, XRING_H264_QTABLE_TOTAL_BYTES);
        d5500CacheCleanPoC(sess->cmdBuf.va, cmdBytes);
        d5500CacheCleanInvalPoC(statusVa, 256u);
        d5500CacheCleanInvalPoC(sess->ppuBuf.va, sess->ppuBuf.size);

        /* 8. Execute VCMD on VC9000D hardware */
        int hwRc = xring_vcodec_d5500_hw_exec_vcmd(sess->cmdBuf.pa, cmdBytes,
                                                   fb.status_pa, statusVa,
                                                   &sw1, &irq, &cyc, &dtUs);
        d5500CacheCleanInvalPoC(statusVa, 256u);
        d5500CacheCleanInvalPoC(sess->ppuBuf.va, sess->ppuBuf.size);

        if (hwRc != 0 || (sw1 & XRING_VC9000D_SW1_DEC_RDY_INT) == 0u) {
            decodeErr = 11u;
            kprintf("[XRING_D5500] frame=%u HW FAIL rc=%d sw1=0x%08x irq=0x%x\n",
                    job.frameNum, hwRc, sw1, irq);
            break;
        }

        /* 9. Update DPB reference state */
        xring_h264_dpb_mark_after_decode(&sess->dpb, sps, &sh, curPoolIdx, curPoc);

        /* 10. Copy cropped NV12 output from PPU0 staging into client IOSurface (by pool buffer_index) */
        if (job.dropOutput == 0u && job.outputBufIndex != XRING_D5500_INVALID_BUF_INDEX) {
            IOLockLock(fLock);
            D5500MappedSurface *outSurf = findSurfaceByIndexLocked(job.outputBufIndex);
            uint8_t *dstBase = outSurf ? outSurf->kva : nullptr;
            size_t dstSize = outSurf ? outSurf->size : 0u;
            struct XringIoSurfaceView oview;
            memset(&oview, 0, sizeof(oview));
            if (outSurf) oview = outSurf->view;
            IOLockUnlock(fLock);

            if (!dstBase || dstSize == 0u) {
                decodeErr = 12u;
                break;
            }
            uint32_t dstYOff = (oview.plane_count >= 1u) ? static_cast<uint32_t>(oview.plane[0].offset) : 0u;
            uint32_t dstYStr = (oview.plane_count >= 1u && oview.plane[0].bytes_per_row >= sps->display_width)
                                   ? static_cast<uint32_t>(oview.plane[0].bytes_per_row) : sps->display_width;
            uint32_t dstUvOff = (oview.plane_count >= 2u)
                                    ? static_cast<uint32_t>(oview.plane[1].offset)
                                    : (dstYOff + dstYStr * sps->display_height);
            uint32_t dstUvStr = (oview.plane_count >= 2u && oview.plane[1].bytes_per_row >= sps->display_width)
                                    ? static_cast<uint32_t>(oview.plane[1].bytes_per_row) : dstYStr;
            size_t needEnd = static_cast<size_t>(dstUvOff) +
                             static_cast<size_t>(dstUvStr) * static_cast<size_t>(sps->display_height >> 1);
            if (needEnd > dstSize) {
                decodeErr = 13u;
                break;
            }

            if (xring_d5500_copy_nv12_cropped(sess->ppuBuf.va, sps->coded_width,
                                              sess->ppuBuf.va + sess->ppuUvOff, sps->coded_width,
                                              dstBase + dstYOff, dstYStr,
                                              dstBase + dstUvOff, dstUvStr,
                                              sps->crop_left, sps->crop_top,
                                              sps->display_width, sps->display_height) != 0) {
                decodeErr = 14u;
                break;
            }
            d5500CacheCleanPoC(dstBase, needEnd);
        }
    } while (false);

    if (decodeErr == 0u) {
        __atomic_add_fetch(&gD5500FramesOk, 1u, __ATOMIC_RELAXED);
        if (!sess->firstFrameLogged) {
            sess->firstFrameLogged = true;
            kprintf("[XRING_D5500] frame0 OK sid=%u codec=%u f=%u out=%u slot=%u sw1=0x%08x dt_us=%u\n",
                    sess->sessionId, static_cast<unsigned>(sess->codec), job.frameNum,
                    job.outputBufIndex, job.resultSlot, sw1, dtUs);
        }
    } else {
        __atomic_add_fetch(&gD5500FramesErr, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&gD5500LastErr, static_cast<int32_t>(decodeErr), __ATOMIC_RELAXED);
        if (__atomic_add_fetch(&gD5500JobErrLogCount, 1u, __ATOMIC_RELAXED) <= 32u) {
            uint32_t head4 = 0u;
            if (sess->ringCopyBuf && job.bitstreamSize >= 4u && job.bitstreamSize <= sess->scratchCap) {
                head4 = (static_cast<uint32_t>(sess->ringCopyBuf[0]) << 24) |
                        (static_cast<uint32_t>(sess->ringCopyBuf[1]) << 16) |
                        (static_cast<uint32_t>(sess->ringCopyBuf[2]) << 8)  |
                         static_cast<uint32_t>(sess->ringCopyBuf[3]);
            }
            kprintf("[XRING_D5500] job ERR sid=%u codec=%u f=%u err=%u out=%u slot=%u sw1=0x%08x dt_us=%u bsz=%u nl=%u nc=%u h0=0x%08x\n",
                    sess->sessionId, static_cast<unsigned>(sess->codec), job.frameNum,
                    decodeErr, job.outputBufIndex, job.resultSlot, sw1, dtUs,
                    job.bitstreamSize, static_cast<unsigned>(sess->naluLenSize), job.nalCount, head4);
        }
    }

    /* Write 0x410-byte result record into ring surface + dc cvac + dsb sy.
     * H264H8!0x2bd625940 releases display_buf_index ONCE on decodeErr==0 (needing 1 release
     * in released_buf_indices[] to drop BufferPool refCount 2->1->0), but releases it TWICE
     * on decodeErr!=0 (0x2bd625c7c + 0x2bd625cc4 "releasing again!"). */
    if (ringKva && ringSize > 0u) {
        size_t slotOff = 0u;
        if (xring_d5500_result_slot_offset(job.resultRingOffset, job.resultSlot, ringSize, &slotOff) == 0) {
            auto *rec = reinterpret_cast<struct XringD5500ResultRec *>(ringKva + slotOff);
            xring_d5500_build_async_result_rec(rec, job.frameNum, job.outputBufIndex,
                                               job.ringOffset, job.bitstreamSize, decodeErr, 0u);
            d5500CacheCleanPoC(rec, sizeof(*rec));
        }
    }

    /* Deliver 3-argument async notification to H264H8.videodecoder */
    IOLockLock(fLock);
    bool sendAsync = fAsyncRegistered;
    OSAsyncReference64 asyncRefCopy;
    if (sendAsync) {
        memcpy(asyncRefCopy, fAsyncRef, sizeof(asyncRefCopy));
    }
    IOLockUnlock(fLock);

    if (sendAsync) {
        io_user_reference_t cbArgs[3] = {
            static_cast<io_user_reference_t>(job.frameNum & 0xFFFFFFFFu),
            static_cast<io_user_reference_t>(decodeErr & 0xFFFFFFFFu),
            static_cast<io_user_reference_t>(job.resultSlot & 0xFFFFFFFFu),
        };
        (void)sendAsyncResult64(asyncRefCopy, kIOReturnSuccess, cbArgs, 3u);
    }
}

IOReturn AppleD5500UserClient::handleCreateDecoder(IOExternalMethodArguments *args)
{
    if (!args || !args->structureInput || !args->structureOutput ||
        args->structureInputSize < sizeof(struct XringD5500CreateIn) ||
        args->structureOutputSize < sizeof(struct XringD5500CreateOut)) {
        return kIOReturnBadArgument;
    }
    const auto *in = reinterpret_cast<const struct XringD5500CreateIn *>(args->structureInput);
    auto *out = reinterpret_cast<struct XringD5500CreateOut *>(args->structureOutput);
    int vrc = xring_d5500_validate_create(in);
    if (vrc == -4) {
        return kIOReturnUnsupported;
    }
    if (vrc != 0) {
        return kIOReturnBadArgument;
    }

    auto *sess = reinterpret_cast<D5500Session *>(IOMallocZeroData(sizeof(D5500Session)));
    if (!sess) return kIOReturnNoMemory;
    if (!d5500SessionAllocBase(sess)) {
        d5500SessionFreeAll(sess);
        IOFreeData(sess, sizeof(D5500Session));
        return kIOReturnNoMemory;
    }

    uint32_t sid = __atomic_fetch_add(&gD5500NextSessionId, 1u, __ATOMIC_RELAXED);
    if (sid == 0u) sid = 1u;
    sess->active = true;
    sess->sessionId = sid;
    sess->codec = (in->codec == XRING_D5500_CODEC_HEVC) ? XRING_D5500_CODEC_HEVC : XRING_D5500_CODEC_H264;
    sess->initWidth = in->width;
    sess->initHeight = in->height;
    sess->ringSurfaceId = in->ring_surface_id;
    sess->naluLenSize = xring_d5500_create_nalu_len_size(in);
    sess->resultSlots = XRING_D5500_DEFAULT_RESULT_SLOTS;
    sess->nextResultSlot = 0u;

    uint32_t edLen = xring_d5500_create_extradata_len(in);
    uint32_t edVps = 0u, edSps = 0u, edPps = 0u;

    stopWorkerAndDrain();
    IOLockLock(fLock);
    if (fSession) {
        if (fSession->active) __atomic_sub_fetch(&gD5500ActiveSessions, 1u, __ATOMIC_RELAXED);
        d5500SessionFreeAll(fSession);
        IOFreeData(fSession, sizeof(D5500Session));
    }
    fSession = sess;
    __atomic_add_fetch(&gD5500ActiveSessions, 1u, __ATOMIC_RELAXED);
    D5500MappedSurface *ringSurf = nullptr;
    if (sess->ringSurfaceId != 0u) {
        ringSurf = mapSurfaceByIndexLocked(XRING_D5500_RING_BUF_INDEX, sess->ringSurfaceId);
    } else {
        ringSurf = findSurfaceByIndexLocked(XRING_D5500_RING_BUF_INDEX);
        if (ringSurf) sess->ringSurfaceId = ringSurf->surfaceId;
    }
    /* Parse avcC / hvcC / Annex-B extradata staged by H264H8/HEVC at ring_base + 0 prior to Sel 0 */
    if (ringSurf && ringSurf->kva && edLen > 0u && edLen <= ringSurf->size && edLen <= sess->scratchCap) {
        d5500CacheCleanInvalPoC(ringSurf->kva, edLen);
        size_t edAnnexbLen = 0u;
        if (sess->codec == XRING_D5500_CODEC_HEVC) {
            struct XringD5500HvccInfo hvccInfo;
            if (xring_d5500_parse_hvcc(ringSurf->kva, edLen, sess->annexbBuf, sess->scratchCap, &hvccInfo) == 0) {
                sess->naluLenSize = hvccInfo.nal_length_size;
                edAnnexbLen = hvccInfo.annexb_len;
            } else {
                (void)xring_d5500_normalize_au_to_annexb(ringSurf->kva, edLen, nullptr, nullptr, 0u,
                                                         sess->naluLenSize, sess->annexbBuf,
                                                         sess->scratchCap, &edAnnexbLen);
            }
            if (edAnnexbLen >= 5u) {
                struct XringHevcAuScanResult hedScan;
                (void)xring_hevc_scan_annexb_au(sess->annexbBuf, edAnnexbLen,
                                                sess->hevcVps, sess->hevcSps, sess->hevcPps,
                                                &sess->hevcScratch, &hedScan);
                edVps = hedScan.vps_updated;
                edSps = hedScan.sps_updated;
                edPps = hedScan.pps_updated;
            }
        } else {
            struct XringD5500AvccInfo avccInfo;
            if (xring_d5500_parse_avcc(ringSurf->kva, edLen, sess->annexbBuf, sess->scratchCap, &avccInfo) == 0) {
                sess->naluLenSize = avccInfo.nal_length_size;
                edAnnexbLen = avccInfo.annexb_len;
            } else {
                (void)xring_d5500_normalize_au_to_annexb(ringSurf->kva, edLen, nullptr, nullptr, 0u,
                                                         sess->naluLenSize, sess->annexbBuf,
                                                         sess->scratchCap, &edAnnexbLen);
            }
            if (edAnnexbLen >= 4u) {
                struct XringH264AuScanResult edScan;
                (void)xring_h264_scan_annexb_au(sess->annexbBuf, edAnnexbLen,
                                                sess->sps, sess->pps, sess->rbspScratch, &edScan);
                edSps = edScan.sps_updated;
                edPps = edScan.pps_updated;
            }
        }
    }
    /* Populate binary-verified 24A446 H264H8 CreateOut.info_words[] from parsed SPS (with safe fallback) */
    uint32_t outCodedW = (in->width + 15u) & ~15u;
    uint32_t outCodedH = (in->height + 15u) & ~15u;
    uint32_t outDispW  = in->width;
    uint32_t outDispH  = in->height;
    uint32_t outChroma = 1u;
    uint32_t outBdLumaM8 = 0u;
    uint32_t outBdChromaM8 = 0u;
    uint32_t outFullRange = 0u;
    if (sess->codec == XRING_D5500_CODEC_HEVC) {
        for (uint32_t i = 0u; i < XRING_HEVC_MAX_SPS; ++i) {
            if (sess->hevcSps[i].valid) {
                const struct XringHevcSps &hs = sess->hevcSps[i];
                outCodedW = hs.pic_width;
                outCodedH = hs.pic_height;
                outDispW  = (hs.display_width > 0u) ? hs.display_width : hs.pic_width;
                outDispH  = (hs.display_height > 0u) ? hs.display_height : hs.pic_height;
                outChroma = (hs.chroma_format_idc > 0u) ? hs.chroma_format_idc : 1u;
                outBdLumaM8   = (hs.bit_depth_luma >= 8u) ? static_cast<uint32_t>(hs.bit_depth_luma - 8u) : 0u;
                outBdChromaM8 = (hs.bit_depth_chroma >= 8u) ? static_cast<uint32_t>(hs.bit_depth_chroma - 8u) : 0u;
                break;
            }
        }
    } else {
        for (uint32_t i = 0u; i < XRING_H264_MAX_SPS; ++i) {
            if (sess->sps[i].valid) {
                const struct XringH264Sps &s0 = sess->sps[i];
                outCodedW = s0.coded_width;
                outCodedH = s0.coded_height;
                outDispW  = (s0.display_width > 0u) ? s0.display_width : s0.coded_width;
                outDispH  = (s0.display_height > 0u) ? s0.display_height : s0.coded_height;
                outChroma = (s0.chroma_format_idc > 0u) ? s0.chroma_format_idc : 1u;
                outBdLumaM8   = s0.bit_depth_luma_minus8;
                outBdChromaM8 = s0.bit_depth_chroma_minus8;
                break;
            }
        }
    }
    startWorkerLocked();
    IOLockUnlock(fLock);

    xring_d5500_fill_create_out_info(out, XRING_D5500_DEFAULT_DPB_SIZE, XRING_D5500_DEFAULT_MAX_IN_FLIGHT,
                                     outCodedW, outCodedH, outDispW, outDispH,
                                     outChroma, outBdLumaM8, outBdChromaM8, outFullRange);
    args->structureOutputSize = sizeof(struct XringD5500CreateOut);
    kprintf("[XRING_D5500] CreateDecoder sid=%u %ux%u codec=%u ring_sid=%u ed=%u(vps=%u,sps=%u,pps=%u,nl=%u) mbs=%ux%u disp=%ux%u cf=%u bd=%u/%u pid=%d\n",
            sid, in->width, in->height, static_cast<unsigned>(sess->codec),
            sess->ringSurfaceId, edLen, edVps, edSps, edPps, static_cast<unsigned>(sess->naluLenSize),
            out->info_words[XRING_D5500_INFO_CODED_W_MBS], out->info_words[XRING_D5500_INFO_CODED_H_MBS],
            out->info_words[XRING_D5500_INFO_DISPLAY_WIDTH], out->info_words[XRING_D5500_INFO_DISPLAY_HEIGHT],
            out->info_words[XRING_D5500_INFO_CHROMA_FORMAT_IDC],
            out->info_words[XRING_D5500_INFO_BIT_DEPTH_LUMA_M8], out->info_words[XRING_D5500_INFO_BIT_DEPTH_CHROMA_M8],
            fClientPid);
    return kIOReturnSuccess;
}

IOReturn AppleD5500UserClient::handleDestroyDecoder(IOExternalMethodArguments *args)
{
    if (!args || !args->structureInput || !args->structureOutput ||
        args->structureInputSize < sizeof(struct XringD5500DestroyIn) ||
        args->structureOutputSize < sizeof(struct XringD5500DestroyOut)) {
        return kIOReturnBadArgument;
    }
    auto *out = reinterpret_cast<struct XringD5500DestroyOut *>(args->structureOutput);
    memset(out, 0, sizeof(*out));

    stopWorkerAndDrain();
    IOLockLock(fLock);
    if (fSession) {
        uint32_t sid = fSession->sessionId;
        if (fSession->active) __atomic_sub_fetch(&gD5500ActiveSessions, 1u, __ATOMIC_RELAXED);
        d5500SessionFreeAll(fSession);
        IOFreeData(fSession, sizeof(D5500Session));
        fSession = nullptr;
        kprintf("[XRING_D5500] DestroyDecoder sid=%u pid=%d\n", sid, fClientPid);
    }
    IOLockUnlock(fLock);

    args->structureOutputSize = sizeof(struct XringD5500DestroyOut);
    return kIOReturnSuccess;
}

IOReturn AppleD5500UserClient::handleDecodeFrame(IOExternalMethodArguments *args)
{
    if (!args || !args->structureInput || !args->structureOutput ||
        args->structureInputSize < sizeof(struct XringD5500DecodeIn) ||
        args->structureOutputSize < sizeof(struct XringD5500ResultRec)) {
        return kIOReturnBadArgument;
    }
    const auto *in = reinterpret_cast<const struct XringD5500DecodeIn *>(args->structureInput);
    auto *out = reinterpret_cast<struct XringD5500ResultRec *>(args->structureOutput);
    memset(out, 0, sizeof(*out));

    if (in->bitstream_size == 0u || in->bitstream_size > kD5500MaxStreamBytes ||
        in->nal_count > XRING_D5500_MAX_NALS_PER_FRAME) {
        out->decode_err = 1u;
        args->structureOutputSize = sizeof(struct XringD5500ResultRec);
        return kIOReturnBadArgument;
    }

    IOLockLock(fLock);
    if (!fSession || !fSession->active) {
        IOLockUnlock(fLock);
        out->decode_err = 2u;
        args->structureOutputSize = sizeof(struct XringD5500ResultRec);
        return kIOReturnNotOpen;
    }
    if (fJobCount >= kD5500JobQueueCap) {
        IOLockUnlock(fLock);
        out->decode_err = 3u;
        args->structureOutputSize = sizeof(struct XringD5500ResultRec);
        return kIOReturnNoResources;
    }

    D5500DecodeJob &slot = fJobs[fJobTail];
    slot.sessionId = fSession->sessionId;
    slot.frameNum = in->frame_num;
    slot.outputBufIndex = in->output_buf_index;
    slot.bitstreamSize = in->bitstream_size;
    slot.ringOffset = in->ring_offset;
    slot.resultRingOffset = in->result_ring_offset;
    slot.resultSlot = fSession->nextResultSlot;
    fSession->nextResultSlot = (fSession->nextResultSlot + 1u) % fSession->resultSlots;
    slot.dropOutput = in->drop_output_flag;
    slot.nalCount = in->nal_count;
    if (in->nal_count > 0u) {
        memcpy(slot.nalOffsets, in->nal_offsets, sizeof(uint32_t) * in->nal_count);
        memcpy(slot.nalSizes, in->nal_sizes, sizeof(uint32_t) * in->nal_count);
    }

    fJobTail = (fJobTail + 1u) % kD5500JobQueueCap;
    fJobCount++;
    IOLockWakeup(fLock, &fJobCount, false);
    IOLockUnlock(fLock);

    xring_d5500_fill_result_rec(out, in->frame_num, in->output_buf_index,
                                in->ring_offset, in->bitstream_size, 0u, 0u);
    args->structureOutputSize = sizeof(struct XringD5500ResultRec);
    return kIOReturnSuccess;
}

IOReturn AppleD5500UserClient::handleMapPixelBuffer(IOExternalMethodArguments *args)
{
    if (!args || !args->structureInput || !args->structureOutput ||
        args->structureInputSize < sizeof(struct XringD5500MapIn) ||
        args->structureOutputSize < sizeof(struct XringD5500StatusOut)) {
        return kIOReturnBadArgument;
    }
    const auto *in = reinterpret_cast<const struct XringD5500MapIn *>(args->structureInput);
    auto *out = reinterpret_cast<struct XringD5500StatusOut *>(args->structureOutput);
    out->status = 0u;
    if (in->surface_id == 0u || in->buffer_index == XRING_D5500_INVALID_BUF_INDEX) {
        return kIOReturnBadArgument;
    }

    IOLockLock(fLock);
    D5500MappedSurface *ms = mapSurfaceByIndexLocked(in->buffer_index, in->surface_id);
    if (ms && in->buffer_index == XRING_D5500_RING_BUF_INDEX && fSession && fSession->ringSurfaceId == 0u) {
        fSession->ringSurfaceId = in->surface_id;
    }
    IOLockUnlock(fLock);

    args->structureOutputSize = sizeof(struct XringD5500StatusOut);
    if (!ms) {
        out->status = static_cast<uint32_t>(kIOReturnNoMemory);
        return kIOReturnNoMemory;
    }
    return kIOReturnSuccess;
}

IOReturn AppleD5500UserClient::handleUnmapPixelBuffer(IOExternalMethodArguments *args)
{
    if (!args || !args->structureInput || !args->structureOutput ||
        args->structureInputSize < sizeof(struct XringD5500UnmapIn) ||
        args->structureOutputSize < sizeof(struct XringD5500StatusOut)) {
        return kIOReturnBadArgument;
    }
    const auto *in = reinterpret_cast<const struct XringD5500UnmapIn *>(args->structureInput);
    auto *out = reinterpret_cast<struct XringD5500StatusOut *>(args->structureOutput);
    out->status = 0u;

    IOLockLock(fLock);
    unmapSurfaceByIndexLocked(in->buffer_index);
    IOLockUnlock(fLock);

    args->structureOutputSize = sizeof(struct XringD5500StatusOut);
    return kIOReturnSuccess;
}

IOReturn AppleD5500UserClient::handleSetCryptSession(IOExternalMethodArguments *args)
{
    if (!args || !args->structureInput || !args->structureOutput ||
        args->structureInputSize < sizeof(struct XringD5500CryptIn) ||
        args->structureOutputSize < sizeof(struct XringD5500StatusOut)) {
        return kIOReturnBadArgument;
    }
    const auto *in = reinterpret_cast<const struct XringD5500CryptIn *>(args->structureInput);
    auto *out = reinterpret_cast<struct XringD5500StatusOut *>(args->structureOutput);
    args->structureOutputSize = sizeof(struct XringD5500StatusOut);
    if (in->crypt_type != 0u) {
        /* Reject DRM/encrypted decode cleanly so VideoToolbox falls back without hang */
        out->status = static_cast<uint32_t>(kIOReturnUnsupported);
        return kIOReturnUnsupported;
    }
    out->status = 0u;
    return kIOReturnSuccess;
}

IOReturn AppleD5500UserClient::handleSetCallback(IOExternalMethodArguments *args)
{
    if (!args || !args->structureInput || !args->structureOutput ||
        args->structureInputSize < sizeof(struct XringD5500CallbackIn) ||
        args->structureOutputSize < sizeof(struct XringD5500StatusOut)) {
        return kIOReturnBadArgument;
    }
    const auto *in = reinterpret_cast<const struct XringD5500CallbackIn *>(args->structureInput);
    auto *out = reinterpret_cast<struct XringD5500StatusOut *>(args->structureOutput);

    IOLockLock(fLock);
    memset(fAsyncRef, 0, sizeof(fAsyncRef));
    if (args->asyncReference != nullptr && args->asyncReferenceCount > 0u) {
        uint32_t copyCnt = (args->asyncReferenceCount <= kOSAsyncRef64Count)
                               ? args->asyncReferenceCount : kOSAsyncRef64Count;
        memcpy(fAsyncRef, args->asyncReference, copyCnt * sizeof(io_user_reference_t));
        /* 24A446 H264H8 passes zeroed asyncRef[1..2] and supplies callback_fn/refcon
         * in structureInput; bind them into OSAsyncReference64 while preserving [0]
         * (wake_port | kIOUCAsync64Flag) installed by XNU is_io_connect_async_method. */
        if (in->callback_fn != 0ULL) {
            fAsyncRef[kIOAsyncCalloutFuncIndex]   = static_cast<io_user_reference_t>(in->callback_fn);
            fAsyncRef[kIOAsyncCalloutRefconIndex] = static_cast<io_user_reference_t>(in->refcon);
        }
        fAsyncRegistered = true;
    } else {
        fAsyncRegistered = false;
    }
    fAsyncCbFn = in->callback_fn;
    fAsyncRefcon = in->refcon;
    uint64_t wakeWord = static_cast<uint64_t>(fAsyncRef[kIOAsyncReservedIndex]);
    bool regOk = fAsyncRegistered;
    IOLockUnlock(fLock);

    if (__atomic_add_fetch(&gD5500CbLogCount, 1u, __ATOMIC_RELAXED) <= 16u) {
        kprintf("[XRING_D5500] SetCallback pid=%d reg=%u wake=0x%llx cb=0x%llx ref=0x%llx\n",
                fClientPid, regOk ? 1u : 0u,
                static_cast<unsigned long long>(wakeWord),
                static_cast<unsigned long long>(in->callback_fn),
                static_cast<unsigned long long>(in->refcon));
    }

    out->status = 0u;
    args->structureOutputSize = sizeof(struct XringD5500StatusOut);
    return kIOReturnSuccess;
}

IOReturn AppleD5500UserClient::externalMethod(uint32_t selector,
                                              IOExternalMethodArguments *arguments,
                                              IOExternalMethodDispatch *,
                                              OSObject *,
                                              void *)
{
    IOReturn kr = kIOReturnUnsupported;
    switch (selector) {
    case XRING_D5500_SEL_CREATE_DECODER:     kr = handleCreateDecoder(arguments); break;
    case XRING_D5500_SEL_DESTROY_DECODER:    kr = handleDestroyDecoder(arguments); break;
    case XRING_D5500_SEL_DECODE_FRAME:       kr = handleDecodeFrame(arguments); break;
    case XRING_D5500_SEL_MAP_PIXEL_BUFFER:   kr = handleMapPixelBuffer(arguments); break;
    case XRING_D5500_SEL_UNMAP_PIXEL_BUFFER: kr = handleUnmapPixelBuffer(arguments); break;
    case XRING_D5500_SEL_SET_CRYPT_SESSION:  kr = handleSetCryptSession(arguments); break;
    case XRING_D5500_SEL_SET_CALLBACK_ASYNC: kr = handleSetCallback(arguments); break;
    default:                                 kr = kIOReturnUnsupported; break;
    }
    if (kr != kIOReturnSuccess &&
        __atomic_add_fetch(&gD5500ErrLogCount, 1u, __ATOMIC_RELAXED) <= 32u) {
        char procName[32];
        procName[0] = '\0';
        proc_selfname(procName, static_cast<int>(sizeof(procName)));
        kprintf("[XRING_D5500] extMethod ERR sel=%u kr=0x%x in=%u out=%u pid=%d proc=%s\n",
                selector, static_cast<unsigned>(kr),
                arguments ? arguments->structureInputSize : 0u,
                arguments ? arguments->structureOutputSize : 0u,
                fClientPid, procName);
    }
    return kr;
}

/* ============================================================================
 * Default-OFF Gated Publication & Plugin Runtime Knob Entrypoints
 * ============================================================================ */

static bool publishAppleD5500Locked(void)
{
    if (gD5500Published && gD5500Service != nullptr) return true;
    if (!gD5500MetaRegistered) {
        const OSSymbol *drvSym = OSSymbol::withCStringNoCopy("AppleD5500");
        const OSMetaClass *existing = drvSym ? OSMetaClass::getMetaClassWithName(drvSym) : nullptr;
        if (drvSym) drvSym->release();
        if (!existing) {
            void *lh = OSMetaClass::preModLoad("com.apple.kpi.iokit");
            if (!lh) {
                kprintf("[XRING_D5500] FAIL: OSMetaClass::preModLoad returned NULL\n");
                return false;
            }
            xring_apple_d5500_static_init();
            OSReturn postRc = OSMetaClass::postModLoad(lh);
            kprintf("[XRING_D5500] late metaclass postModLoad rc=0x%x\n",
                    static_cast<unsigned>(postRc));
            if (postRc != kOSReturnSuccess) {
                return false;
            }
        }
        gD5500MetaRegistered = true;
    }
    IOService *platform = IOService::getPlatform();
    if (!platform) {
        platform = IOService::getResourceService();
    }
    if (!platform) return false;
    AppleD5500 *svc = OSTypeAlloc(AppleD5500);
    if (!svc) return false;
    if (!svc->init()) {
        svc->release();
        return false;
    }
    if (!svc->attach(platform)) {
        svc->release();
        return false;
    }
    if (!svc->start(platform)) {
        svc->detach(platform);
        svc->release();
        return false;
    }
    svc->registerService();
    gD5500Service = svc;
    gD5500Published = true;
    return true;
}

extern "C" {

int xring_vcodec_apply_d5500_knob(void)
{
    uint32_t en = __atomic_load_n(&violin_knob_vcodec_d5500, __ATOMIC_ACQUIRE);
    if (en > 1u) {
        en = 1u;
        __atomic_store_n(&violin_knob_vcodec_d5500, 1u, __ATOMIC_RELEASE);
    }
    if (xring_vcodec_is_qemu() != 0u) {
        if (en != 0u) {
            __atomic_store_n(&violin_knob_vcodec_d5500, 0u, __ATOMIC_RELEASE);
        }
        kprintf("[XRING_D5500] knob vcodec.d5500=0 skipped (qemu=1, mmio=0)\n");
        return 0;
    }
    IOLock *lk = ensureD5500Lock();
    if (lk) IOLockLock(lk);
    bool ok = true;
    if (en != 0u) {
        ok = publishAppleD5500Locked();
    }
    bool pub = gD5500Published;
    if (lk) IOLockUnlock(lk);
    kprintf("[XRING_D5500] knob vcodec.d5500=%u published=%u hevc=1\n", en, pub ? 1u : 0u);
    return ok ? 0 : -1;
}

void xring_vcodec_d5500_boot_hook(uint32_t arg_enable, uint32_t is_qemu)
{
    uint32_t en = (arg_enable != 0u && is_qemu == 0u) ? 1u : 0u;
    __atomic_store_n(&violin_knob_vcodec_d5500, en, __ATOMIC_RELEASE);
    if (en != 0u) {
        (void)xring_vcodec_apply_d5500_knob();
    }
}

void xring_vcodec_d5500_get_stats(uint32_t *out_enabled, uint32_t *out_published,
                                  uint32_t *out_sessions, uint32_t *out_frames_ok,
                                  uint32_t *out_frames_err, int32_t *out_last_err)
{
    if (out_enabled)    *out_enabled    = __atomic_load_n(&violin_knob_vcodec_d5500, __ATOMIC_ACQUIRE);
    if (out_published)  *out_published  = gD5500Published ? 1u : 0u;
    if (out_sessions)   *out_sessions   = __atomic_load_n(&gD5500ActiveSessions, __ATOMIC_RELAXED);
    if (out_frames_ok)  *out_frames_ok  = __atomic_load_n(&gD5500FramesOk, __ATOMIC_RELAXED);
    if (out_frames_err) *out_frames_err = __atomic_load_n(&gD5500FramesErr, __ATOMIC_RELAXED);
    if (out_last_err)   *out_last_err   = __atomic_load_n(&gD5500LastErr, __ATOMIC_RELAXED);
}

} // extern "C"
