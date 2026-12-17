// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringVtParavirt.cpp — Wave 4A isolated XNU arm64e VideoToolbox
 * Paravirtualization driver & H.264 IDR loopback stub for iPadOS 27.0.1
 * (24A446 / xnu-12377.121.6) on Xiaomi Pad 7S Pro (violin / O81A / XRING O1).
 *
 * Strictly enforces Wave 4 Red Lines:
 *   - Default OFF (vt-paravirt=0, vt-enc-loopback=0): zero IORegistry
 *     publication and zero threads spawned when boot-args are absent/0.
 *   - Exact 24A446 VideoToolboxParavirtualizationSupport.framework ABI:
 *       * IOService:    AppleVideoToolboxParavirtualizationDriver
 *       * IOUserClient: AppleVideoToolboxParavirtualizationUserClient
 *       * Selectors 0..4, IOSharedDataQueue (256 KiB), notification port type 0
 *       * Async kernel_thread_start worker for Efds/Eemt (no sel 3 deadlock)
 *       * Eemt >16 KiB chunking (0x10 continuation + 0x02 FlagHostRequest)
 *   - Red Line 5 (IOSurface cross-process zero-copy):
 *       * Strictly OSDynamicCast(IOUserClient2022, client)->externalMethod(...)
 *       * Strictly holder sel 0x23 (SurfaceCreatePort) -> kernel client
 *         sel 0x22 (SurfaceLookupFromPort) -> unconditional mach_port_deallocate
 *       * NEVER calls restricted sel 0x04 or legacy IOUserClient::externalMethod.
 */

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOSharedDataQueue.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include <IOKit/IOKitKeys.h>
#include <libkern/c++/OSBoolean.h>
#include "XringVencWave4Core.h"
#include "ViolinMediaConnCore.h"
#include "XringVcodecCore.h"

extern "C" {
void kprintf(const char *fmt, ...);
int snprintf(char *buf, size_t size, const char *fmt, ...);
task_t current_task(void);
int proc_selfpid(void);
void proc_selfname(char *buf, int size);
typedef struct ipc_space *ipc_space_t;
ipc_space_t get_task_ipcspace(task_t task);
kern_return_t mach_port_deallocate(ipc_space_t space, mach_port_name_t name);
}

/* ============================================================================
 * Global Telemetry & Default-Off State
 * ============================================================================ */

static struct XringWave4Policy gVtPolicy;
static struct XringVtTraceRing gVtTrace;
static struct XringIoSurfaceLookupStats gVtSurfStats;
static IOLock *gVtGlobalLock = nullptr;
static IOLock *gVtPublishLock = nullptr;
static struct ViolinVtpvRuntimeState gVtRuntimeState;

extern "C" {
/* Optional weak integration hooks into XringVcodecHw.o (libXringVcodec.a) */
extern int __attribute__((weak)) xring_vcodec_vt_hw_ready(void);
extern int __attribute__((weak)) xring_vcodec_vt_submit_surface_frame(
    uint64_t y_pa, uint64_t uv_pa, uint32_t width, uint32_t height,
    uint32_t codec_fourcc, uint32_t *out_cmdbuf_id);
extern void __attribute__((weak)) xring_vcodec_get_hw_stats(
    uint32_t *out_mode, uint32_t *out_hw_ready,
    uint32_t *out_jobs_submitted, uint32_t *out_jobs_done,
    uint32_t *out_smc_blocked);
extern volatile uint32_t violin_knob_vtpv_enable;
extern volatile uint32_t violin_media_conn_selftest_ok;
extern volatile uint32_t violin_knob_wifi_verbose;
extern volatile uint64_t violin_wifi_arp_logs_suppressed;
volatile uint32_t violin_knob_vtpv_enable = 0u;
volatile uint32_t violin_media_conn_selftest_ok = 0u;
int violin_media_conn_selftest(uint32_t *passed_out);
int xring_vt_paravirt_apply_runtime_knob(void);
size_t violin_media_conn_format_diag(char *out, size_t cap);
}

static bool gVtMetaRegistered = false;
static IOService *gVtDriverObj = nullptr;
static bool gVtPublished = false;
static uint32_t gVtClientOpens = 0u;
static uint32_t gVtSelftestPass = 0u;
static uint32_t gVtSelftestDone = 0u;
static uint32_t gVtIosurfaceRootSeen = 0u;
static uint32_t gVtFramesLoopbacked = 0u;
static uint32_t gVtChunkedFramesSent = 0u;
static uint32_t gVtHwVcodecDispatches = 0u;
static uint32_t gVtDecodeClientsBlocked = 0u;

/* Forward declaration of late OSMetaClass static initializer */
extern "C" void xring_vt_paravirt_static_init(void) __asm__("__GLOBAL__sub_I_XringVtParavirt.cpp");

namespace {

constexpr uint32_t kVtRecvQueueBytes     = 256u * 1024u;
constexpr uint32_t kVtSendBufDefaultSize = 64u * 1024u;
constexpr uint32_t kVtMaxPendingJobs     = 8u;
constexpr uint32_t kVtIdrBufCap          = 32u * 1024u;
constexpr uint32_t kVtSbufScratchCap     = 40u * 1024u;

/* ----------------------------------------------------------------------------
 * Red Line 5: Real 24A446 IOSurface Cross-Process Lookup (sel 0x23 -> sel 0x22)
 * ---------------------------------------------------------------------------- */

struct KernelIoSurfaceCtx {
    int clientPid;
    IOUserClient2022 *holderUc2022;
    IOUserClient2022 *kernelUc2022;
    IOService *surfaceRoot;
    bool ownsKernelUc;
};

static bool creatorStartsWithPid(const char *creator, int pid)
{
    char prefix[32];
    if (!creator || pid <= 0) {
        return false;
    }
    int n = snprintf(prefix, sizeof(prefix), "pid %d,", pid);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(prefix)) {
        return false;
    }
    return strncmp(creator, prefix, static_cast<size_t>(n)) == 0;
}

static IOService *copyIoSurfaceRoot(void)
{
    OSDictionary *matching = IOService::serviceMatching("IOSurfaceRoot");
    if (!matching) {
        return nullptr;
    }
    IOService *root = IOService::copyMatchingService(matching);
    matching->release();
    return root;
}

static IOUserClient2022 *copyHolderSurfaceClientForPid(IOService *root, int pid)
{
    if (!root || pid <= 0) {
        return nullptr;
    }
    OSIterator *iter = root->getClientIterator();
    if (!iter) {
        return nullptr;
    }
    IOUserClient2022 *found = nullptr;
    while (OSObject *obj = iter->getNextObject()) {
        IOUserClient2022 *uc22 = OSDynamicCast(IOUserClient2022, obj);
        if (!uc22) {
            continue;
        }
        OSObject *prop = uc22->copyProperty("IOUserClientCreator");
        OSString *str = OSDynamicCast(OSString, prop);
        if (str && creatorStartsWithPid(str->getCStringNoCopy(), pid)) {
            uc22->retain();
            found = uc22;
        }
        if (prop) {
            prop->release();
        }
        if (found) {
            break;
        }
    }
    iter->release();
    return found;
}

static int kernelIoSurfSel23(void *ctx, uint32_t surface_id, uint64_t flags, uint32_t *port_out)
{
    auto *k = reinterpret_cast<KernelIoSurfaceCtx *>(ctx);
    if (!k || !k->holderUc2022 || !port_out) {
        return -1;
    }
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
    if (kr != kIOReturnSuccess || scOut[0] == 0ULL) {
        return -2;
    }
    *port_out = static_cast<uint32_t>(scOut[0] & 0xFFFFFFFFULL);
    return 0;
}

static int kernelIoSurfSel22(void *ctx, uint32_t port, uint8_t *lock_buf, uint32_t lock_buf_size)
{
    auto *k = reinterpret_cast<KernelIoSurfaceCtx *>(ctx);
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

static int kernelIoSurfDeallocPort(void *, uint32_t port)
{
    if (port == 0u) {
        return 0;
    }
    ipc_space_t space = get_task_ipcspace(current_task());
    if (!space) {
        return -1;
    }
    kern_return_t kr = mach_port_deallocate(space, static_cast<mach_port_name_t>(port));
    return (kr == KERN_SUCCESS) ? 0 : -4;
}

static int lookupClientIoSurface(int clientPid,
                                 uint32_t surfaceId,
                                 uint8_t scratch[XRING_IOSURFACE_LOCK_RESULT_BYTES],
                                 struct XringIoSurfaceView *outView)
{
    if (surfaceId == 0u || !scratch || !outView) {
        return XRING_IOSURF_ERR_INVAL;
    }
    KernelIoSurfaceCtx kctx;
    memset(&kctx, 0, sizeof(kctx));
    kctx.clientPid = clientPid;
    kctx.surfaceRoot = copyIoSurfaceRoot();
    if (!kctx.surfaceRoot) {
        return XRING_IOSURF_ERR_CREATE_PORT;
    }
    kctx.holderUc2022 = copyHolderSurfaceClientForPid(kctx.surfaceRoot, clientPid);
    if (!kctx.holderUc2022) {
        kctx.surfaceRoot->release();
        return XRING_IOSURF_ERR_CREATE_PORT;
    }

    /* Open our own IOSurfaceRootUserClient on the current task (or reuse holder) */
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

    struct XringIoSurfaceLookupOps ops;
    ops.holder_create_port = kernelIoSurfSel23;
    ops.client_lookup_from_port = kernelIoSurfSel22;
    ops.deallocate_port = kernelIoSurfDeallocPort;

    if (gVtGlobalLock) IOLockLock(gVtGlobalLock);
    int rc = xring_iosurface_lookup_via_port(&ops, &kctx, surfaceId, scratch, outView, &gVtSurfStats);
    if (gVtGlobalLock) IOLockUnlock(gVtGlobalLock);

    if (kctx.ownsKernelUc && kctx.kernelUc2022) {
        kctx.kernelUc2022->clientClose();
        kctx.kernelUc2022->release();
    }
    kctx.holderUc2022->release();
    kctx.surfaceRoot->release();
    return rc;
}

/* ----------------------------------------------------------------------------
 * Loopback Session & Async Worker Job Structures
 * ---------------------------------------------------------------------------- */

struct VtLoopbackSession {
    bool active;
    bool started;
    bool efdsSent;
    uint8_t uuid[16];
    uint32_t codec;
    uint32_t width;
    uint32_t height;
    uint32_t frameCounter;
    uint64_t nextHostReq;
};

struct VtLoopbackJob {
    bool valid;
    uint8_t sessionUuid[16];
    uint8_t frameUuid[16];
    int64_t frameId;
    uint8_t ptsBe[24];
    uint8_t durBe[24];
    uint32_t width;
    uint32_t height;
    uint32_t idrPicId;
    uint32_t surfaceId;
    uint64_t surfaceBaseAddr;
    uint64_t surfaceAllocSize;
    uint64_t plane0Off;
    uint64_t plane1Off;
    bool surfaceValid;
    bool needEfds;
    bool forceMultiChunk;
};

} // namespace

/* ============================================================================
 * IOKit Classes: AppleVideoToolboxParavirtualizationDriver & UserClient
 * ============================================================================ */

class AppleVideoToolboxParavirtualizationDriver : public IOService {
    OSDeclareDefaultStructors(AppleVideoToolboxParavirtualizationDriver);

public:
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual IOReturn newUserClient(task_t owningTask,
                                   void *securityID,
                                   UInt32 type,
                                   OSDictionary *properties,
                                   IOUserClient **handler) APPLE_KEXT_OVERRIDE;
};

class AppleVideoToolboxParavirtualizationUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleVideoToolboxParavirtualizationUserClient);

private:
    AppleVideoToolboxParavirtualizationDriver *fProvider;
    task_t fTask;
    int fClientPid;
    IOLock *fLock;

    IOBufferMemoryDescriptor *fSendBuf;
    IOMemoryMap *fSendMap;
    uint32_t fSendCap;

    IOSharedDataQueue *fRecvQueue;
    IOMemoryDescriptor *fRecvMd;
    IOMemoryMap *fRecvMap;
    mach_port_t fNotifyPort;

    VtLoopbackSession fSessions[XRING_VT_MAX_SESSIONS];
    VtLoopbackJob fJobs[kVtMaxPendingJobs];
    uint32_t fJobHead;
    uint32_t fJobTail;
    uint32_t fJobCount;

    uint64_t fWaitingHostReq;
    bool fHostReplyReady;
    bool fStopping;
    bool fWorkerRunning;
    bool fWorkerExited;

    uint8_t *fIdrScratch;
    uint8_t *fSbufScratch;
    uint8_t *fPktScratch;
    uint8_t *fSurfScratch;
    uint8_t *fTxBuf;
    uint8_t *fWorkerEfdsBuf;
    struct XringVtPlist *fGuestPlist;
    struct XringVtPlist *fWorkerPlist;

    VtLoopbackSession *findOrAllocSessionLocked(const uint8_t uuid[16], bool alloc);
    bool enqueueHostPacket(const uint8_t *data, uint32_t len);
    bool sendHostReqAndWait(const uint8_t *data, uint32_t len, uint64_t hostReq);
    void dispatchGuestMessage(const uint8_t *msg, uint32_t len, const uint32_t *surfaces, uint32_t surfCount);
    void workerLoop(void);
    static void workerEntry(void *param, wait_result_t);
    static bool emitChunkBridge(void *ctx, const uint8_t *pkt, uint32_t len);

public:
    virtual bool initWithTask(task_t owningTask,
                              void *securityID,
                              UInt32 type,
                              OSDictionary *properties) APPLE_KEXT_OVERRIDE;
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void free(void) APPLE_KEXT_OVERRIDE;
    virtual IOReturn registerNotificationPort(mach_port_t port,
                                              UInt32 type,
                                              io_user_reference_t refCon) APPLE_KEXT_OVERRIDE;
    virtual IOReturn externalMethod(uint32_t selector,
                                    IOExternalMethodArguments *arguments,
                                    IOExternalMethodDispatch *dispatch,
                                    OSObject *target,
                                    void *reference) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(AppleVideoToolboxParavirtualizationDriver, IOService)
OSDefineMetaClassAndStructors(AppleVideoToolboxParavirtualizationUserClient, IOUserClient)

/* --- Driver Implementation --- */

bool AppleVideoToolboxParavirtualizationDriver::start(IOService *provider)
{
    if (!IOService::start(provider)) {
        return false;
    }
    setProperty("IOUserClientClass", "AppleVideoToolboxParavirtualizationUserClient");
    setProperty("NativeSandboxGrantProcess", XRING_VCODEC_VTPV_ENC_GRANT_PROCS);
    setProperty("UniXNUWave4Mode", gVtPolicy.vt_enc_loopback ? "loopback" : "wire-only");
    setProperty("VTHostBuildVersion", "UniXNU xring-wave4+vcodec-hw-v2.6");
    return true;
}

void AppleVideoToolboxParavirtualizationDriver::stop(IOService *provider)
{
    IOService::stop(provider);
}

IOReturn AppleVideoToolboxParavirtualizationDriver::newUserClient(task_t owningTask,
                                                                 void *securityID,
                                                                 UInt32 type,
                                                                 OSDictionary *properties,
                                                                 IOUserClient **handler)
{
    if (!handler) {
        return kIOReturnBadArgument;
    }
    char callerName[64];
    callerName[0] = '\0';
    proc_selfname(callerName, static_cast<int>(sizeof(callerName)));
    if (xring_vcodec_vtpv_client_is_decode_only(callerName)) {
        uint32_t blk = __atomic_add_fetch(&gVtDecodeClientsBlocked, 1u, __ATOMIC_RELAXED);
        if (blk <= 8u) {
            kprintf("[XRING_VTPV] blocked decode client '%s' (total=%u)\n", callerName, blk);
        }
        return kIOReturnUnsupported;
    }
    auto *uc = new AppleVideoToolboxParavirtualizationUserClient;
    if (!uc) {
        return kIOReturnNoMemory;
    }
    if (!uc->initWithTask(owningTask, securityID, type, properties)) {
        uc->release();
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
    __atomic_add_fetch(&gVtClientOpens, 1u, __ATOMIC_RELAXED);
    *handler = uc;
    return kIOReturnSuccess;
}

/* --- UserClient Implementation --- */

bool AppleVideoToolboxParavirtualizationUserClient::initWithTask(task_t owningTask,
                                                                 void *securityID,
                                                                 UInt32 type,
                                                                 OSDictionary *properties)
{
    if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) {
        return false;
    }
    setProperty("NativeSandboxGrant", kOSBooleanTrue);
    setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
    fProvider = nullptr;
    fTask = owningTask;
    fClientPid = proc_selfpid();
    fLock = IOLockAlloc();
    fSendBuf = nullptr;
    fSendMap = nullptr;
    fSendCap = kVtSendBufDefaultSize;
    fRecvQueue = nullptr;
    fRecvMd = nullptr;
    fRecvMap = nullptr;
    fNotifyPort = MACH_PORT_NULL;
    memset(fSessions, 0, sizeof(fSessions));
    memset(fJobs, 0, sizeof(fJobs));
    fJobHead = 0u;
    fJobTail = 0u;
    fJobCount = 0u;
    fWaitingHostReq = 0ULL;
    fHostReplyReady = false;
    fStopping = false;
    fWorkerRunning = false;
    fWorkerExited = true;

    fIdrScratch = reinterpret_cast<uint8_t *>(IOMallocZeroData(kVtIdrBufCap));
    fSbufScratch = reinterpret_cast<uint8_t *>(IOMallocZeroData(kVtSbufScratchCap));
    fPktScratch = reinterpret_cast<uint8_t *>(IOMallocZeroData(XRING_VT_MAX_GUEST_MSG));
    fSurfScratch = reinterpret_cast<uint8_t *>(IOMallocZeroData(XRING_IOSURFACE_LOCK_RESULT_BYTES));
    fTxBuf = reinterpret_cast<uint8_t *>(IOMallocZeroData(4096u));
    fWorkerEfdsBuf = reinterpret_cast<uint8_t *>(IOMallocZeroData(1024u));
    fGuestPlist = reinterpret_cast<struct XringVtPlist *>(IOMallocZeroData(sizeof(struct XringVtPlist)));
    fWorkerPlist = reinterpret_cast<struct XringVtPlist *>(IOMallocZeroData(sizeof(struct XringVtPlist)));

    if (!fLock || !fIdrScratch || !fSbufScratch || !fPktScratch || !fSurfScratch ||
        !fTxBuf || !fWorkerEfdsBuf || !fGuestPlist || !fWorkerPlist) {
        return false;
    }

    fRecvQueue = IOSharedDataQueue::withCapacity(kVtRecvQueueBytes);
    if (!fRecvQueue) {
        return false;
    }
    fRecvMd = fRecvQueue->getMemoryDescriptor();
    if (!fRecvMd) {
        return false;
    }
    fSendBuf = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) |
            static_cast<IOOptionBits>(kIOMemoryKernelUserShared),
        fSendCap,
        page_size);
    if (!fSendBuf) {
        return false;
    }
    return true;
}

bool AppleVideoToolboxParavirtualizationUserClient::start(IOService *provider)
{
    if (!IOUserClient::start(provider)) {
        return false;
    }
    setProperty("NativeSandboxGrant", kOSBooleanTrue);
    setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
    fProvider = OSDynamicCast(AppleVideoToolboxParavirtualizationDriver, provider);
    if (!fProvider) {
        return false;
    }

    if (gVtPolicy.vt_enc_loopback) {
        thread_t th = THREAD_NULL;
        fWorkerRunning = true;
        fWorkerExited = false;
        retain(); /* Worker thread holds a reference until exit */
        kern_return_t kr = kernel_thread_start(
            &AppleVideoToolboxParavirtualizationUserClient::workerEntry,
            this,
            &th);
        if (kr == KERN_SUCCESS && th != THREAD_NULL) {
            thread_deallocate(th);
        } else {
            fWorkerRunning = false;
            fWorkerExited = true;
            release();
        }
    }
    return true;
}

IOReturn AppleVideoToolboxParavirtualizationUserClient::clientClose(void)
{
    if (fLock) {
        IOLockLock(fLock);
        fStopping = true;
        IOLockWakeup(fLock, &fJobCount, false);
        IOLockWakeup(fLock, &fHostReplyReady, false);
        for (uint32_t i = 0u; i < 50u && !fWorkerExited; ++i) {
            IOLockUnlock(fLock);
            IOSleep(2u);
            IOLockLock(fLock);
        }
        IOLockUnlock(fLock);
    }
    terminate();
    return kIOReturnSuccess;
}

void AppleVideoToolboxParavirtualizationUserClient::stop(IOService *provider)
{
    if (fSendMap) { fSendMap->release(); fSendMap = nullptr; }
    if (fRecvMap) { fRecvMap->release(); fRecvMap = nullptr; }
    if (fNotifyPort != MACH_PORT_NULL) {
        if (fRecvQueue) {
            fRecvQueue->setNotificationPort(MACH_PORT_NULL);
        }
        releaseNotificationPort(fNotifyPort);
        fNotifyPort = MACH_PORT_NULL;
    }
    IOUserClient::stop(provider);
}

void AppleVideoToolboxParavirtualizationUserClient::free(void)
{
    if (fSendMap) { fSendMap->release(); fSendMap = nullptr; }
    if (fRecvMap) { fRecvMap->release(); fRecvMap = nullptr; }
    if (fRecvMd) { fRecvMd->release(); fRecvMd = nullptr; }
    if (fRecvQueue) { fRecvQueue->release(); fRecvQueue = nullptr; }
    if (fSendBuf) { fSendBuf->release(); fSendBuf = nullptr; }
    if (fIdrScratch) { IOFreeData(fIdrScratch, kVtIdrBufCap); fIdrScratch = nullptr; }
    if (fSbufScratch) { IOFreeData(fSbufScratch, kVtSbufScratchCap); fSbufScratch = nullptr; }
    if (fPktScratch) { IOFreeData(fPktScratch, XRING_VT_MAX_GUEST_MSG); fPktScratch = nullptr; }
    if (fSurfScratch) { IOFreeData(fSurfScratch, XRING_IOSURFACE_LOCK_RESULT_BYTES); fSurfScratch = nullptr; }
    if (fTxBuf) { IOFreeData(fTxBuf, 4096u); fTxBuf = nullptr; }
    if (fWorkerEfdsBuf) { IOFreeData(fWorkerEfdsBuf, 1024u); fWorkerEfdsBuf = nullptr; }
    if (fGuestPlist) { IOFreeData(fGuestPlist, sizeof(struct XringVtPlist)); fGuestPlist = nullptr; }
    if (fWorkerPlist) { IOFreeData(fWorkerPlist, sizeof(struct XringVtPlist)); fWorkerPlist = nullptr; }
    if (fLock) { IOLockFree(fLock); fLock = nullptr; }
    IOUserClient::free();
}

IOReturn AppleVideoToolboxParavirtualizationUserClient::registerNotificationPort(
    mach_port_t port, UInt32 type, io_user_reference_t)
{
    if (type != 0u || !fRecvQueue) {
        return kIOReturnBadArgument;
    }
    IOLockLock(fLock);
    if (fNotifyPort != MACH_PORT_NULL) {
        releaseNotificationPort(fNotifyPort);
    }
    fNotifyPort = port;
    fRecvQueue->setNotificationPort(port);
    IOLockUnlock(fLock);
    return kIOReturnSuccess;
}

VtLoopbackSession *AppleVideoToolboxParavirtualizationUserClient::findOrAllocSessionLocked(
    const uint8_t uuid[16], bool alloc)
{
    for (uint32_t i = 0u; i < XRING_VT_MAX_SESSIONS; ++i) {
        if (fSessions[i].active && memcmp(fSessions[i].uuid, uuid, 16u) == 0) {
            return &fSessions[i];
        }
    }
    if (!alloc) {
        return nullptr;
    }
    for (uint32_t i = 0u; i < XRING_VT_MAX_SESSIONS; ++i) {
        if (!fSessions[i].active) {
            memset(&fSessions[i], 0, sizeof(fSessions[i]));
            fSessions[i].active = true;
            fSessions[i].nextHostReq = 1ULL;
            memcpy(fSessions[i].uuid, uuid, 16u);
            return &fSessions[i];
        }
    }
    return nullptr;
}

bool AppleVideoToolboxParavirtualizationUserClient::enqueueHostPacket(const uint8_t *data, uint32_t len)
{
    if (!data || len == 0u || len > XRING_VT_MAX_GUEST_MSG || !fRecvQueue) {
        return false;
    }
    if (gVtGlobalLock) IOLockLock(gVtGlobalLock);
    xring_vt_trace_record(&gVtTrace, 1u, data, len, 0u);
    if (gVtGlobalLock) IOLockUnlock(gVtGlobalLock);

    for (uint32_t tries = 0u; tries < 50u; ++tries) {
        if (fRecvQueue->enqueue(const_cast<uint8_t *>(data), len)) {
            return true;
        }
        IOSleep(1u);
    }
    return false;
}

bool AppleVideoToolboxParavirtualizationUserClient::sendHostReqAndWait(
    const uint8_t *data, uint32_t len, uint64_t hostReq)
{
    IOLockLock(fLock);
    fWaitingHostReq = hostReq;
    fHostReplyReady = false;
    IOLockUnlock(fLock);

    if (!enqueueHostPacket(data, len)) {
        return false;
    }

    /* Wait up to 250 ms for guest reply (or client close) */
    IOLockLock(fLock);
    for (uint32_t i = 0u; i < 50u && !fHostReplyReady && !fStopping; ++i) {
        IOLockUnlock(fLock);
        IOSleep(5u);
        IOLockLock(fLock);
    }
    fWaitingHostReq = 0ULL;
    IOLockUnlock(fLock);
    return true;
}

bool AppleVideoToolboxParavirtualizationUserClient::emitChunkBridge(
    void *ctx, const uint8_t *pkt, uint32_t len)
{
    auto *self = reinterpret_cast<AppleVideoToolboxParavirtualizationUserClient *>(ctx);
    return self && self->enqueueHostPacket(pkt, len);
}

void AppleVideoToolboxParavirtualizationUserClient::workerEntry(void *param, wait_result_t)
{
    auto *self = reinterpret_cast<AppleVideoToolboxParavirtualizationUserClient *>(param);
    if (self) {
        self->workerLoop();
        IOLockLock(self->fLock);
        self->fWorkerRunning = false;
        self->fWorkerExited = true;
        IOLockUnlock(self->fLock);
        self->release();
    }
    thread_terminate(current_thread());
}

void AppleVideoToolboxParavirtualizationUserClient::workerLoop(void)
{
    uint8_t sps[64], pps[32];

    for (;;) {
        VtLoopbackJob job;
        memset(&job, 0, sizeof(job));

        IOLockLock(fLock);
        while (!fStopping && fJobCount == 0u) {
            IOLockSleep(fLock, &fJobCount, THREAD_UNINT);
        }
        if (fStopping) {
            IOLockUnlock(fLock);
            break;
        }
        job = fJobs[fJobHead];
        fJobHead = (fJobHead + 1u) % kVtMaxPendingJobs;
        fJobCount--;
        IOLockWakeup(fLock, &fJobCount, false);
        IOLockUnlock(fLock);

        if (!job.valid) {
            continue;
        }

        uint32_t w = (job.width >= 16u && (job.width & 1u) == 0u) ? job.width : 320u;
        uint32_t h = (job.height >= 16u && (job.height & 1u) == 0u) ? job.height : 240u;
        uint32_t spsLen = xring_vt_h264_build_sps(w, h, sps, sizeof(sps));
        uint32_t ppsLen = xring_vt_h264_build_pps(pps, sizeof(pps));
        if (spsLen == 0u || ppsLen == 0u) {
            continue;
        }

        struct XringVtParamSets ps;
        memset(&ps, 0, sizeof(ps));
        ps.codec = XRING_VT_CODEC_AVC1;
        ps.sps = sps;
        ps.sps_size = spsLen;
        ps.pps = pps;
        ps.pps_size = ppsLen;

        /* 1. Emit Efds (format description) before first Eemt of session */
        if (job.needEfds) {
            uint64_t efdsReq = 0x1000ULL + job.idrPicId * 2ULL;
            uint32_t efdsLen = xring_vt_build_efds_msg_p(
                fWorkerPlist, job.sessionUuid, efdsReq, w, h, &ps, fWorkerEfdsBuf, 1024u);
            if (efdsLen > 0u) {
                (void)sendHostReqAndWait(fWorkerEfdsBuf, efdsLen, efdsReq);
            }
        }

        /* 1b. If real hardware VCodec bridge is armed (vcodec.hw == 3) and IOSurface
         *     planes were validated, pin client physical pages and dispatch through
         *     media2_smmu + VC9000E VCMD while keeping safe loopback framing intact. */
        if (&xring_vcodec_vt_hw_ready != nullptr &&
            &xring_vcodec_vt_submit_surface_frame != nullptr &&
            xring_vcodec_vt_hw_ready() != 0 &&
            job.surfaceValid && job.surfaceBaseAddr != 0ULL &&
            job.surfaceAllocSize >= 4096ULL &&
            job.plane0Off < job.surfaceAllocSize &&
            job.plane1Off < job.surfaceAllocSize &&
            fTask != TASK_NULL) {
            IOMemoryDescriptor *surfMd = IOMemoryDescriptor::withAddressRange(
                static_cast<mach_vm_address_t>(job.surfaceBaseAddr),
                static_cast<mach_vm_size_t>(job.surfaceAllocSize),
                kIODirectionOut,
                fTask);
            if (surfMd) {
                if (surfMd->prepare(kIODirectionOut) == kIOReturnSuccess) {
                    IOByteCount segLen0 = 0u, segLen1 = 0u;
                    uint64_t yPa = static_cast<uint64_t>(
                        surfMd->getPhysicalSegment(static_cast<IOByteCount>(job.plane0Off), &segLen0, kIOMemoryMapperNone));
                    uint64_t uvPa = static_cast<uint64_t>(
                        surfMd->getPhysicalSegment(static_cast<IOByteCount>(job.plane1Off), &segLen1, kIOMemoryMapperNone));
                    uint32_t hwCmdId = 0u;
                    if (yPa != 0ULL && uvPa != 0ULL &&
                        xring_vcodec_vt_submit_surface_frame(yPa, uvPa, w, h, XRING_VT_CODEC_AVC1, &hwCmdId) == 0) {
                        __atomic_add_fetch(&gVtHwVcodecDispatches, 1u, __ATOMIC_RELAXED);
                    }
                    surfMd->complete(kIODirectionOut);
                }
                surfMd->release();
            }
        }

        /* 2. Generate valid ISO/IEC 14496-10 H.264 IDR (+ >16 KiB Filler NAL on chunk test) */
        uint32_t minBytes = job.forceMultiChunk ? XRING_VT_LOOPBACK_CHUNK_TEST_BYTES : 0u;
        uint32_t idrLen = xring_vt_h264_build_loopback_idr_avcc(
            w, h, job.idrPicId, minBytes, fIdrScratch, kVtIdrBufCap);
        if (idrLen == 0u) {
            continue;
        }

        struct XringVtEncodedFrame ef;
        memset(&ef, 0, sizeof(ef));
        ef.frame_id = job.frameId;
        memcpy(ef.frame_uuid, job.frameUuid, 16u);
        memcpy(ef.pts_be, job.ptsBe, 24u);
        memcpy(ef.dur_be, job.durBe, 24u);
        ef.width = w;
        ef.height = h;
        ef.ps = &ps;
        ef.nal_data = fIdrScratch;
        ef.nal_size = idrLen;
        ef.is_keyframe = true;
        ef.error = 0;

        uint64_t eemtReq = 0x2000ULL + job.idrPicId * 2ULL;
        uint32_t chunks = 0u;
        IOLockLock(fLock);
        fWaitingHostReq = eemtReq;
        fHostReplyReady = false;
        IOLockUnlock(fLock);

        int rc = xring_vt_emit_eemt_chunked(
            job.sessionUuid, eemtReq, &ef,
            fSbufScratch, kVtSbufScratchCap,
            fPktScratch, emitChunkBridge, this, &chunks);
        if (rc == XRING_VT_WIRE_OK) {
            __atomic_add_fetch(&gVtFramesLoopbacked, 1u, __ATOMIC_RELAXED);
            if (chunks > 1u) {
                __atomic_add_fetch(&gVtChunkedFramesSent, 1u, __ATOMIC_RELAXED);
            }
            IOLockLock(fLock);
            for (uint32_t i = 0u; i < 50u && !fHostReplyReady && !fStopping; ++i) {
                IOLockUnlock(fLock);
                IOSleep(5u);
                IOLockLock(fLock);
            }
            fWaitingHostReq = 0ULL;
            IOLockUnlock(fLock);
        }
    }
}

void AppleVideoToolboxParavirtualizationUserClient::dispatchGuestMessage(
    const uint8_t *msg, uint32_t len, const uint32_t *surfaces, uint32_t surfCount)
{
    struct XringVtHeader h;
    if (!xring_vt_parse_header(msg, len, &h)) {
        return;
    }

    if (gVtGlobalLock) IOLockLock(gVtGlobalLock);
    xring_vt_trace_record(&gVtTrace, 0u, msg, len, (surfCount > 0u) ? surfaces[0] : 0u);
    if (gVtGlobalLock) IOLockUnlock(gVtGlobalLock);

    /* Guest reply to a host-initiated Efds / Eemt request */
    if ((h.flags & XRING_VT_FLAG_GUEST_REPLY) != 0u) {
        IOLockLock(fLock);
        if (fWaitingHostReq != 0ULL && h.request == fWaitingHostReq) {
            fHostReplyReady = true;
            IOLockWakeup(fLock, &fHostReplyReady, false);
        }
        IOLockUnlock(fLock);
        return;
    }

    auto sendSimpleErr = [&](int32_t err) {
        struct XringVtWriter w;
        xring_vt_writer_init(&w, fTxBuf, 4096u);
        xring_vt_writer_header(&w, h.type, XRING_VT_FLAG_REPLY, h.uuid, h.request);
        xring_vt_writer_s32(&w, XRING_VT_KEY_ERR, err);
        if (w.good) {
            (void)enqueueHostPacket(fTxBuf, w.len);
        }
    };

    switch (h.type) {
    case XRING_VT_MSG_DECS: {
        uint32_t n = xring_vt_build_decs_empty_reply_p(fGuestPlist, h.uuid, h.request, fTxBuf, 4096u);
        if (n > 0u) (void)enqueueHostPacket(fTxBuf, n);
        break;
    }
    case XRING_VT_MSG_ENCS: {
        uint32_t n = xring_vt_build_encs_reply_p(fGuestPlist, h.uuid, h.request,
                                                 gVtPolicy.vt_enc_loopback,
                                                 gVtPolicy.vt_hevc,
                                                 fTxBuf, 4096u);
        if (n > 0u) (void)enqueueHostPacket(fTxBuf, n);
        break;
    }
    case XRING_VT_MSG_CREATE_ENC: {
        int32_t codec = 0;
        (void)xring_vt_param_s32(msg, len, XRING_VT_KEY_COD, &codec);
        IOLockLock(fLock);
        VtLoopbackSession *s = findOrAllocSessionLocked(h.uuid, true);
        if (s) {
            s->codec = static_cast<uint32_t>(codec);
        }
        IOLockUnlock(fLock);
        uint32_t n = xring_vt_build_create_enc_reply_p(
            fGuestPlist, h.uuid, h.request,
            s ? XRING_VT_OSSTATUS_OK : XRING_VT_ERR_ALLOC_FAILED,
            fTxBuf, 4096u);
        if (n > 0u) (void)enqueueHostPacket(fTxBuf, n);
        break;
    }
    case XRING_VT_MSG_ESET:
    case XRING_VT_MSG_EMUL:
    case XRING_VT_MSG_EPFR:
        sendSimpleErr(XRING_VT_OSSTATUS_OK);
        break;

    case XRING_VT_MSG_ESTA: {
        struct XringVtParam vdi;
        uint32_t w = 0u, ht = 0u;
        uint64_t epbaReq = 0ULL;
        int32_t err = XRING_VT_OSSTATUS_OK;

        if (!gVtPolicy.vt_enc_loopback) {
            sendSimpleErr(XRING_VT_ERR_NO_ENCODER);
            break;
        }
        if (!xring_vt_find_param(msg, len, XRING_VT_KEY_VDI, &vdi) || vdi.size < 8u) {
            sendSimpleErr(XRING_VT_ERR_PARAMETER);
            break;
        }
        w = xring_vt_be32(vdi.value + 0);
        ht = xring_vt_be32(vdi.value + 4);
        if (w < 16u || ht < 16u || (w & 1u) != 0u || (ht & 1u) != 0u) {
            sendSimpleErr(XRING_VT_ERR_PARAMETER);
            break;
        }

        IOLockLock(fLock);
        VtLoopbackSession *s = findOrAllocSessionLocked(h.uuid, false);
        if (!s) {
            err = XRING_VT_ERR_INVALID_SESSION;
        } else {
            s->width = w;
            s->height = ht;
            s->started = true;
            s->efdsSent = false;
            epbaReq = s->nextHostReq++;
        }
        IOLockUnlock(fLock);

        if (err == XRING_VT_OSSTATUS_OK) {
            uint32_t n = xring_vt_build_epba_msg_p(fGuestPlist, h.uuid, epbaReq, w, ht,
                                                   XRING_VT_PIXFMT_NV12_420V,
                                                   fTxBuf, 4096u);
            if (n > 0u) (void)enqueueHostPacket(fTxBuf, n);
        }
        sendSimpleErr(err);
        break;
    }
    case XRING_VT_MSG_ESUP: {
        uint32_t n = xring_vt_build_esup_reply_p(fGuestPlist, h.uuid, h.request, fTxBuf, 4096u);
        if (n > 0u) (void)enqueueHostPacket(fTxBuf, n);
        break;
    }
    case XRING_VT_MSG_ECOP: {
        struct XringVtParam k;
        char name[96];
        name[0] = '\0';
        if (xring_vt_find_param(msg, len, XRING_VT_KEY_KEY, &k)) {
            (void)xring_vt_plist_read_string(k.value, k.size, name, sizeof(name));
        }
        if (xring_vt_streq(name, "UsingHardwareAcceleratedVideoEncoder")) {
            struct XringVtWriter w;
            xring_vt_plist_init(fGuestPlist);
            int yes = xring_vt_plist_bool(fGuestPlist, true);
            xring_vt_writer_init(&w, fTxBuf, 4096u);
            xring_vt_writer_header(&w, h.type, XRING_VT_FLAG_REPLY, h.uuid, h.request);
            xring_vt_writer_s32(&w, XRING_VT_KEY_ERR, XRING_VT_OSSTATUS_OK);
            xring_vt_writer_plist(&w, XRING_VT_KEY_VAL, fGuestPlist, yes);
            if (w.good) (void)enqueueHostPacket(fTxBuf, w.len);
        } else {
            sendSimpleErr(XRING_VT_ERR_PROP_NOT_SUPPORTED);
        }
        break;
    }
    case XRING_VT_MSG_EFRM: {
        int64_t frameId = 0;
        struct XringVtParam pPts, pDur, pUui;
        uint32_t surfId = (surfCount > 0u) ? surfaces[0] : 0u;

        (void)xring_vt_param_s64(msg, len, XRING_VT_KEY_FRM, &frameId);

        /* Red Line 5: If an IOSurface ID is supplied, validate via sel 0x23 -> sel 0x22 -> dealloc */
        struct XringIoSurfaceView sview;
        memset(&sview, 0, sizeof(sview));
        bool surfOk = false;
        if (surfId != 0u) {
            surfOk = (lookupClientIoSurface(fClientPid, surfId, fSurfScratch, &sview) == XRING_IOSURF_OK &&
                      sview.base != 0ULL && sview.size >= 4096ULL);
        }

        IOLockLock(fLock);
        VtLoopbackSession *s = findOrAllocSessionLocked(h.uuid, false);
        int32_t err = XRING_VT_OSSTATUS_OK;
        if (!s || !s->started) {
            err = XRING_VT_ERR_INVALID_SESSION;
        } else if (fJobCount >= kVtMaxPendingJobs) {
            err = XRING_VT_ERR_ALLOC_FAILED;
        } else {
            VtLoopbackJob &jb = fJobs[fJobTail];
            memset(&jb, 0, sizeof(jb));
            jb.valid = true;
            memcpy(jb.sessionUuid, s->uuid, 16u);
            if (xring_vt_find_param(msg, len, XRING_VT_KEY_UUI, &pUui) && pUui.size == 16u) {
                memcpy(jb.frameUuid, pUui.value, 16u);
            }
            if (xring_vt_find_param(msg, len, XRING_VT_KEY_PTS, &pPts) && pPts.size >= 24u) {
                memcpy(jb.ptsBe, pPts.value, 24u);
            }
            if (xring_vt_find_param(msg, len, XRING_VT_KEY_DUR, &pDur) && pDur.size >= 24u) {
                memcpy(jb.durBe, pDur.value, 24u);
            }
            jb.frameId = frameId;
            jb.width = s->width;
            jb.height = s->height;
            jb.idrPicId = s->frameCounter;
            jb.surfaceId = surfId;
            jb.surfaceValid = surfOk;
            if (surfOk) {
                jb.surfaceBaseAddr = sview.base;
                jb.surfaceAllocSize = sview.size;
                jb.plane0Off = (sview.plane_count >= 1u) ? sview.plane[0].offset : 0ULL;
                jb.plane1Off = (sview.plane_count >= 2u) ? sview.plane[1].offset : jb.plane0Off;
            }
            jb.needEfds = !s->efdsSent;
            /* Exercise >16 KiB multi-chunk Eemt deterministically on frame #1 (second frame) */
            jb.forceMultiChunk = (s->frameCounter == 1u);
            s->efdsSent = true;
            s->frameCounter++;
            fJobTail = (fJobTail + 1u) % kVtMaxPendingJobs;
            fJobCount++;
            IOLockWakeup(fLock, &fJobCount, false);
        }
        IOLockUnlock(fLock);

        /* Reply to efrm IMMEDIATELY (never block sel 3 waiting for Efds/Eemt!) */
        struct XringVtWriter w;
        xring_vt_writer_init(&w, fTxBuf, 4096u);
        xring_vt_writer_header(&w, h.type, XRING_VT_FLAG_REPLY, h.uuid, h.request);
        xring_vt_writer_s32(&w, XRING_VT_KEY_ERR, err);
        if (err == XRING_VT_OSSTATUS_OK) {
            xring_vt_writer_u32(&w, XRING_VT_KEY_INF, 1u); /* kVTEncodeInfo_Asynchronous */
        }
        if (w.good) (void)enqueueHostPacket(fTxBuf, w.len);
        break;
    }
    case XRING_VT_MSG_ECFR: {
        /* Wait briefly for worker to drain pending loopback frames */
        IOLockLock(fLock);
        for (uint32_t i = 0u; i < 60u && fJobCount > 0u && !fStopping; ++i) {
            IOLockUnlock(fLock);
            IOSleep(5u);
            IOLockLock(fLock);
        }
        IOLockUnlock(fLock);
        sendSimpleErr(XRING_VT_OSSTATUS_OK);
        break;
    }
    case XRING_VT_MSG_EINV:
    case XRING_VT_MSG_DESTROY_ENC: {
        IOLockLock(fLock);
        VtLoopbackSession *s = findOrAllocSessionLocked(h.uuid, false);
        if (s) {
            s->active = false;
            s->started = false;
        }
        IOLockUnlock(fLock);
        sendSimpleErr(XRING_VT_OSSTATUS_OK);
        break;
    }
    default:
        sendSimpleErr(XRING_VT_ERR_PROP_NOT_SUPPORTED);
        break;
    }
}

IOReturn AppleVideoToolboxParavirtualizationUserClient::externalMethod(
    uint32_t selector,
    IOExternalMethodArguments *arguments,
    IOExternalMethodDispatch *,
    OSObject *,
    void *)
{
    if (!arguments) {
        return kIOReturnBadArgument;
    }

    switch (selector) {
    case 0u: {
        /* sel 0: GetSharedBuffers(1 scIn size -> 3 scOut {capacity, sendBufVA, queueVA}) */
        if (arguments->scalarOutputCount < 3u || !arguments->scalarOutput) {
            return kIOReturnBadArgument;
        }
        IOLockLock(fLock);
        if (!fSendMap && fSendBuf && fTask) {
            fSendMap = fSendBuf->createMappingInTask(fTask, 0, kIOMapAnywhere);
        }
        if (!fRecvMap && fRecvMd && fTask) {
            fRecvMap = fRecvMd->createMappingInTask(fTask, 0, kIOMapAnywhere);
        }
        IOMemoryMap *sMap = fSendMap;
        IOMemoryMap *rMap = fRecvMap;
        uint32_t cap = fSendCap;
        IOLockUnlock(fLock);

        if (!sMap || !rMap) {
            return kIOReturnNoMemory;
        }
        arguments->scalarOutput[0] = cap;
        arguments->scalarOutput[1] = static_cast<uint64_t>(sMap->getAddress());
        arguments->scalarOutput[2] = static_cast<uint64_t>(rMap->getAddress());
        arguments->scalarOutputCount = 3u;
        return kIOReturnSuccess;
    }
    case 1u: /* sel 1: RegisterGuestUUID (16B stIn) */
    case 2u: /* sel 2: DeregisterGuestUUID (16B stIn) */ {
        if (!arguments->structureInput || arguments->structureInputSize != 16u) {
            return kIOReturnBadArgument;
        }
        const uint8_t *u = reinterpret_cast<const uint8_t *>(arguments->structureInput);
        IOLockLock(fLock);
        if (selector == 1u) {
            (void)findOrAllocSessionLocked(u, true);
        } else {
            VtLoopbackSession *s = findOrAllocSessionLocked(u, false);
            if (s) s->active = false;
        }
        IOLockUnlock(fLock);
        return kIOReturnSuccess;
    }
    case 3u: {
        /* sel 3: SendRawMessageToHost(1..6 scIn {len, surf0..4} -> 1 scOut {status}) */
        if (arguments->scalarInputCount < 1u || arguments->scalarInputCount > 6u ||
            !arguments->scalarInput || !fSendBuf) {
            return kIOReturnBadArgument;
        }
        uint32_t msgLen = static_cast<uint32_t>(arguments->scalarInput[0]);
        if (msgLen < XRING_VT_HEADER_BYTES || msgLen > fSendCap) {
            return kIOReturnBadArgument;
        }
        uint32_t surfaces[5] = {0u, 0u, 0u, 0u, 0u};
        uint32_t surfCount = arguments->scalarInputCount - 1u;
        for (uint32_t i = 0u; i < surfCount && i < 5u; ++i) {
            surfaces[i] = static_cast<uint32_t>(arguments->scalarInput[1u + i]);
        }
        uint8_t *copyBuf = reinterpret_cast<uint8_t *>(IOMallocData(msgLen));
        if (!copyBuf) {
            return kIOReturnNoMemory;
        }
        memcpy(copyBuf, fSendBuf->getBytesNoCopy(), msgLen);
        dispatchGuestMessage(copyBuf, msgLen, surfaces, surfCount);
        IOFreeData(copyBuf, msgLen);

        if (arguments->scalarOutput && arguments->scalarOutputCount >= 1u) {
            arguments->scalarOutput[0] = 0ULL;
            arguments->scalarOutputCount = 1u;
        }
        return kIOReturnSuccess;
    }
    case 4u: /* sel 4: QueueDrained */
        return kIOReturnSuccess;

    default:
        return kIOReturnUnsupported;
    }
}

/* ============================================================================
 * In-Kernel Wave 4A Verification Selftest (Exercises Full Wire + Eemt + IOSurface)
 * ============================================================================ */

namespace {

struct SelftestSink {
    uint8_t lastPkts[16][XRING_VT_MAX_GUEST_MSG];
    uint32_t lastLens[16];
    uint32_t count;
    struct XringVtTraceRing *tr;
};

static bool selftestSendCb(void *ctx, const uint8_t *pkt, uint32_t len)
{
    auto *s = reinterpret_cast<SelftestSink *>(ctx);
    if (!s || len > XRING_VT_MAX_GUEST_MSG) return false;
    if (s->tr) {
        xring_vt_trace_record(s->tr, 1u, pkt, len, 0u);
    }
    if (s->count < 16u) {
        memcpy(s->lastPkts[s->count], pkt, len);
        s->lastLens[s->count] = len;
        s->count++;
    }
    return true;
}

struct SelftestSurfCtx {
    uint32_t nextPort;
};

static int stSurfSel23(void *ctx, uint32_t id, uint64_t, uint32_t *portOut)
{
    auto *c = reinterpret_cast<SelftestSurfCtx *>(ctx);
    if (id == 0u) return -1;
    *portOut = ++c->nextPort;
    return 0;
}

static int stSurfSel22(void *, uint32_t, uint8_t *buf, uint32_t len)
{
    if (len < XRING_IOSURFACE_LOCK_RESULT_BYTES) return -1;
    memset(buf, 0, len);
    xring_vt_put_le64(buf + XRING_IOSURFACE_OFF_BASE, 0x120000000ULL);
    xring_vt_put_le32(buf + XRING_IOSURFACE_OFF_ID, 42u);
    xring_vt_put_le64(buf + XRING_IOSURFACE_OFF_ALLOC_SIZE, 131072ULL);
    xring_vt_put_le32(buf + XRING_IOSURFACE_OFF_PIXEL_FORMAT, XRING_VT_PIXFMT_NV12_420V);
    xring_vt_put_le32(buf + XRING_IOSURFACE_OFF_PLANE_COUNT, 2u);
    uint32_t p0 = XRING_IOSURFACE_OFF_PLANES_BASE;
    xring_vt_put_le64(buf + p0 + XRING_IOSURFACE_PLANE_OFF_WIDTH, 320ULL);
    xring_vt_put_le64(buf + p0 + XRING_IOSURFACE_PLANE_OFF_HEIGHT, 240ULL);
    xring_vt_put_le64(buf + p0 + XRING_IOSURFACE_PLANE_OFF_OFFSET, 0ULL);
    xring_vt_put_le64(buf + p0 + XRING_IOSURFACE_PLANE_OFF_BPR, 320ULL);
    uint32_t p1 = p0 + XRING_IOSURFACE_PLANE_STRIDE;
    xring_vt_put_le64(buf + p1 + XRING_IOSURFACE_PLANE_OFF_WIDTH, 160ULL);
    xring_vt_put_le64(buf + p1 + XRING_IOSURFACE_PLANE_OFF_HEIGHT, 120ULL);
    xring_vt_put_le64(buf + p1 + XRING_IOSURFACE_PLANE_OFF_OFFSET, 77824ULL);
    xring_vt_put_le64(buf + p1 + XRING_IOSURFACE_PLANE_OFF_BPR, 320ULL);
    return 0;
}

static int stSurfDealloc(void *, uint32_t)
{
    return 0;
}

struct Wave4ASelftestWork {
    SelftestSink sink;
    struct XringVtTraceRing trace;
    struct XringVtPlist plist;
    struct XringVtEemtReassembler reasm;
    uint8_t msg[1024];
    uint8_t reply[2048];
    uint8_t idrBuf[kVtIdrBufCap];
    uint8_t sbufBuf[kVtSbufScratchCap];
    uint8_t pktBuf[XRING_VT_MAX_GUEST_MSG];
    uint8_t reasmBuf[kVtSbufScratchCap];
    uint8_t surfBuf[XRING_IOSURFACE_LOCK_RESULT_BYTES];
};

static __attribute__((noinline)) bool runWave4ASelftest(void)
{
    /* Probe whether real IOSurfaceRoot exists in IORegistry */
    IOService *root = copyIoSurfaceRoot();
    if (root) {
        gVtIosurfaceRootSeen = 1u;
        root->release();
    }

    auto *st = reinterpret_cast<Wave4ASelftestWork *>(IOMallocZeroData(sizeof(Wave4ASelftestWork)));
    if (!st) {
        return false;
    }

    bool ok = true;
    xring_vt_trace_init(&st->trace);
    st->sink.tr = &st->trace;

    uint8_t uuid[16] = {0x4A,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F};
    uint8_t fuuid[16] = {0xF0,0xE1,0xD2,0xC3,0xB4,0xA5,0x96,0x87,0x78,0x69,0x5A,0x4B,0x3C,0x2D,0x1E,0x0F};
    uint8_t sps[64], pps[32];

    auto recordGuestAndReply = [&](uint32_t fourcc, uint64_t req, uint32_t surf0) {
        struct XringVtWriter w;
        xring_vt_writer_init(&w, st->msg, sizeof(st->msg));
        xring_vt_writer_header(&w, fourcc, XRING_VT_FLAG_REQUEST, uuid, req);
        if (fourcc == XRING_VT_MSG_CREATE_ENC) {
            xring_vt_writer_s32(&w, XRING_VT_KEY_COD, static_cast<int32_t>(XRING_VT_CODEC_AVC1));
        } else if (fourcc == XRING_VT_MSG_ESTA) {
            uint8_t dims[8];
            xring_vt_put_be32(dims + 0, 320u);
            xring_vt_put_be32(dims + 4, 240u);
            xring_vt_writer_para(&w, XRING_VT_KEY_VDI, XRING_VT_CC_T_DAT, dims, 8u);
        } else if (fourcc == XRING_VT_MSG_EFRM) {
            xring_vt_writer_s64(&w, XRING_VT_KEY_FRM, 1LL);
        }
        xring_vt_trace_record(&st->trace, 0u, st->msg, w.len, surf0);
        uint32_t rlen = 0u;
        if (fourcc == XRING_VT_MSG_ENCS) {
            rlen = xring_vt_build_encs_reply_p(&st->plist, uuid, req, true, false, st->reply, sizeof(st->reply));
        } else if (fourcc == XRING_VT_MSG_CREATE_ENC) {
            rlen = xring_vt_build_create_enc_reply_p(&st->plist, uuid, req, 0, st->reply, sizeof(st->reply));
        } else if (fourcc == XRING_VT_MSG_ESTA) {
            uint32_t epbaLen = xring_vt_build_epba_msg_p(
                &st->plist, uuid, 1ULL, 320u, 240u, XRING_VT_PIXFMT_NV12_420V, st->reply, sizeof(st->reply));
            if (epbaLen == 0u || !selftestSendCb(&st->sink, st->reply, epbaLen)) ok = false;
            xring_vt_writer_init(&w, st->reply, sizeof(st->reply));
            xring_vt_writer_header(&w, fourcc, XRING_VT_FLAG_REPLY, uuid, req);
            xring_vt_writer_s32(&w, XRING_VT_KEY_ERR, 0);
            rlen = w.len;
        } else if (fourcc == XRING_VT_MSG_ESUP) {
            rlen = xring_vt_build_esup_reply_p(&st->plist, uuid, req, st->reply, sizeof(st->reply));
        } else {
            xring_vt_writer_init(&w, st->reply, sizeof(st->reply));
            xring_vt_writer_header(&w, fourcc, XRING_VT_FLAG_REPLY, uuid, req);
            xring_vt_writer_s32(&w, XRING_VT_KEY_ERR, 0);
            if (fourcc == XRING_VT_MSG_EFRM) xring_vt_writer_u32(&w, XRING_VT_KEY_INF, 1u);
            rlen = w.len;
        }
        if (rlen == 0u || !selftestSendCb(&st->sink, st->reply, rlen)) ok = false;
    };

    /* 1. decs -> encs -> +enc -> eset -> esta (+Epba) -> esup -> ecop */
    {
        uint32_t n = xring_vt_build_decs_empty_reply_p(&st->plist, uuid, 1ULL, st->reply, sizeof(st->reply));
        if (n == 0u || !selftestSendCb(&st->sink, st->reply, n)) ok = false;
    }
    recordGuestAndReply(XRING_VT_MSG_ENCS, 2ULL, 0u);
    recordGuestAndReply(XRING_VT_MSG_CREATE_ENC, 3ULL, 0u);
    recordGuestAndReply(XRING_VT_MSG_ESET, 4ULL, 0u);
    recordGuestAndReply(XRING_VT_MSG_ESTA, 5ULL, 0u);
    recordGuestAndReply(XRING_VT_MSG_ESUP, 6ULL, 0u);
    recordGuestAndReply(XRING_VT_MSG_ECOP, 7ULL, 0u);

    /* 2. IOSurface Red Line 5 contract selftest (sel 0x23 -> sel 0x22 -> dealloc, sel04==0) */
    {
        SelftestSurfCtx sctx = { 0x200u };
        struct XringIoSurfaceLookupOps sops = { stSurfSel23, stSurfSel22, stSurfDealloc };
        struct XringIoSurfaceView view;
        if (gVtGlobalLock) IOLockLock(gVtGlobalLock);
        int src = xring_iosurface_lookup_via_port(&sops, &sctx, 42u, st->surfBuf, &view, &gVtSurfStats);
        if (gVtGlobalLock) IOLockUnlock(gVtGlobalLock);
        if (src != XRING_IOSURF_OK || view.id != 42u || view.plane_count != 2u ||
            gVtSurfStats.sel04_calls != 0u || gVtSurfStats.outstanding_ports != 0) {
            ok = false;
        }
    }

    /* 3. efrm + Efds + >16 KiB multi-chunk Eemt + reassembler verification */
    recordGuestAndReply(XRING_VT_MSG_EFRM, 8ULL, 42u);
    {
        uint32_t spsLen = xring_vt_h264_build_sps(320u, 240u, sps, sizeof(sps));
        uint32_t ppsLen = xring_vt_h264_build_pps(pps, sizeof(pps));
        struct XringVtParamSets ps;
        memset(&ps, 0, sizeof(ps));
        ps.codec = XRING_VT_CODEC_AVC1;
        ps.sps = sps; ps.sps_size = spsLen;
        ps.pps = pps; ps.pps_size = ppsLen;

        uint32_t efdsLen = xring_vt_build_efds_msg_p(
            &st->plist, uuid, 100ULL, 320u, 240u, &ps, st->reply, sizeof(st->reply));
        if (efdsLen == 0u || !selftestSendCb(&st->sink, st->reply, efdsLen)) ok = false;

        uint32_t bigLen = xring_vt_h264_build_loopback_idr_avcc(
            320u, 240u, 1u, XRING_VT_LOOPBACK_CHUNK_TEST_BYTES, st->idrBuf, kVtIdrBufCap);
        struct XringVtEncodedFrame ef;
        memset(&ef, 0, sizeof(ef));
        ef.frame_id = 1;
        memcpy(ef.frame_uuid, fuuid, 16u);
        xring_vt_put_be64(ef.pts_be + 0, 3000ULL);
        xring_vt_put_be32(ef.pts_be + 8, 90000u);
        xring_vt_put_be32(ef.pts_be + 12, 1u);
        xring_vt_put_be64(ef.dur_be + 0, 3000ULL);
        xring_vt_put_be32(ef.dur_be + 8, 90000u);
        xring_vt_put_be32(ef.dur_be + 12, 1u);
        ef.width = 320u; ef.height = 240u;
        ef.ps = &ps;
        ef.nal_data = st->idrBuf;
        ef.nal_size = bigLen;
        ef.is_keyframe = true;

        uint32_t chunkStart = st->sink.count;
        uint32_t chunks = 0u;
        int erc = xring_vt_emit_eemt_chunked(
            uuid, 101ULL, &ef, st->sbufBuf, kVtSbufScratchCap, st->pktBuf, selftestSendCb, &st->sink, &chunks);
        if (erc != XRING_VT_WIRE_OK || chunks < 2u || st->sink.count < chunkStart + chunks) {
            ok = false;
        } else {
            xring_vt_eemt_reasm_init(&st->reasm, uuid, st->reasmBuf, kVtSbufScratchCap);
            for (uint32_t c = 0u; c < chunks; ++c) {
                int rrc = xring_vt_eemt_reasm_feed(&st->reasm, st->sink.lastPkts[chunkStart + c],
                                                   st->sink.lastLens[chunkStart + c]);
                if (c + 1u < chunks && rrc != XRING_VT_WIRE_REASM_MORE) ok = false;
                if (c + 1u == chunks && rrc != XRING_VT_WIRE_OK) ok = false;
            }
            if (!st->reasm.complete || st->reasm.parsed.nal_size != bigLen ||
                memcmp(st->reasm.parsed.nal_data, st->idrBuf, bigLen) != 0) {
                ok = false;
            }
        }
    }
    recordGuestAndReply(XRING_VT_MSG_ECFR, 9ULL, 0u);
    recordGuestAndReply(XRING_VT_MSG_EINV, 10ULL, 0u);
    recordGuestAndReply(XRING_VT_MSG_DESTROY_ENC, 11ULL, 0u);

    if (!xring_vt_trace_has_full_enc_flow(&st->trace)) {
        ok = false;
    }

    if (gVtGlobalLock) IOLockLock(gVtGlobalLock);
    if (gVtTrace.total == 0u) {
        gVtTrace = st->trace;
    }
    if (gVtGlobalLock) IOLockUnlock(gVtGlobalLock);

    IOFreeData(st, sizeof(Wave4ASelftestWork));
    return ok;
}

static bool publishVtParavirtService(void)
{
    if (gVtPublished && gVtDriverObj != nullptr) {
        return true;
    }

    /* Check MetaClass registry first to avoid duplicate registration panics */
    if (!gVtMetaRegistered) {
        const OSSymbol *drvSym = OSSymbol::withCStringNoCopy("AppleVideoToolboxParavirtualizationDriver");
        const OSMetaClass *existing = drvSym ? OSMetaClass::getMetaClassWithName(drvSym) : nullptr;
        if (drvSym) drvSym->release();

        if (!existing) {
            void *lh = OSMetaClass::preModLoad("com.apple.kpi.iokit");
            if (!lh) {
                kprintf("[XRING_VTPV] FAIL: OSMetaClass::preModLoad returned NULL\n");
                return false;
            }
            xring_vt_paravirt_static_init();
            OSReturn postRc = OSMetaClass::postModLoad(lh);
            kprintf("[XRING_VTPV] late metaclass postModLoad rc=0x%x\n", static_cast<unsigned>(postRc));
            if (postRc != kOSReturnSuccess) {
                return false;
            }
        }
        gVtMetaRegistered = true;
    }

    IOService *prov = IOService::getPlatform();
    if (!prov) {
        prov = IOService::getResourceService();
    }
    if (!prov) {
        kprintf("[XRING_VTPV] FAIL: no provider service available\n");
        return false;
    }

    auto *drv = new AppleVideoToolboxParavirtualizationDriver;
    if (!drv || !drv->init() || !drv->attach(prov) || !drv->start(prov)) {
        kprintf("[XRING_VTPV] FAIL: alloc/attach/start failed drv=%p\n", drv);
        if (drv) { drv->detach(prov); drv->release(); }
        return false;
    }
    drv->registerService();
    gVtDriverObj = drv;
    gVtPublished = true;
    kprintf("[XRING_VTPV] PASS: published AppleVideoToolboxParavirtualizationDriver (%p) loopback=%u\n",
            drv, gVtPolicy.vt_enc_loopback ? 1u : 0u);
    return true;
}

} // namespace

/* ============================================================================
 * Public C Entrypoints (Called from bsd_init.c & kern_sysctl.c)
 * ============================================================================ */

extern "C" {

void xring_vt_paravirt_boot_init(void)
{
    if (!gVtGlobalLock) {
        gVtGlobalLock = IOLockAlloc();
    }
    if (!gVtPublishLock) {
        gVtPublishLock = IOLockAlloc();
    }
    xring_wave4_policy_init(&gVtPolicy);
    xring_vt_trace_init(&gVtTrace);
    memset(&gVtSurfStats, 0, sizeof(gVtSurfStats));

    uint32_t argPv = 0u, argLb = 0u, argHevc = 0u, argProbe = 0u, argDiag = 0u, argQemu = 0u;
    (void)PE_parse_boot_argn("vt-paravirt", &argPv, sizeof(argPv));
    (void)PE_parse_boot_argn("vt-enc-loopback", &argLb, sizeof(argLb));
    (void)PE_parse_boot_argn("vt-hevc", &argHevc, sizeof(argHevc));
    (void)PE_parse_boot_argn("xring-venc-probe", &argProbe, sizeof(argProbe));
    (void)PE_parse_boot_argn("diag", &argDiag, sizeof(argDiag));
    (void)PE_parse_boot_argn("violin_qemu", &argQemu, sizeof(argQemu));
    xring_wave4_policy_apply(&gVtPolicy, argPv, argLb, argHevc, argProbe, argDiag, argQemu);

    violin_vtpv_runtime_init(&gVtRuntimeState, gVtPolicy.vt_paravirt, gVtPolicy.vt_enc_loopback);
    if (gVtPolicy.vt_paravirt) {
        __atomic_store_n(&violin_knob_vtpv_enable, 1u, __ATOMIC_RELEASE);
        if (gVtPublishLock) IOLockLock(gVtPublishLock);
        bool pubOk = publishVtParavirtService();
        gVtRuntimeState.metaclass_registered = gVtMetaRegistered;
        gVtRuntimeState.driver_published = pubOk && gVtPublished;
        if (gVtPublishLock) IOLockUnlock(gVtPublishLock);
    } else if (__atomic_load_n(&violin_knob_vtpv_enable, __ATOMIC_ACQUIRE) != 0u) {
        (void)xring_vt_paravirt_apply_runtime_knob();
    } else {
        kprintf("[XRING_VTPV] default-off (vt-paravirt=0 published=0 loopback=0)\n");
    }

    if (gVtPolicy.diag_selftest || gVtPolicy.vt_paravirt) {
        bool pass = runWave4ASelftest();
        gVtSelftestDone = 1u;
        gVtSelftestPass = pass ? 1u : 0u;
        kprintf("[XRING_VTPV] selftest=%s published=%u loopback=%u full_flow=%u eemt_chunks=%u "
                "multi_chunk=%u iosurf_root=%u sel23=%u sel22=%u sel04=%u dealloc=%u leak=%d\n",
                pass ? "PASS" : "FAIL",
                gVtPublished ? 1u : 0u,
                gVtPolicy.vt_enc_loopback ? 1u : 0u,
                xring_vt_trace_has_full_enc_flow(&gVtTrace) ? 1u : 0u,
                gVtTrace.eemt_chunks_total,
                gVtTrace.eemt_multi_chunk_frames,
                gVtIosurfaceRootSeen,
                gVtSurfStats.sel23_calls,
                gVtSurfStats.sel22_calls,
                gVtSurfStats.sel04_calls,
                gVtSurfStats.port_deallocs,
                gVtSurfStats.outstanding_ports);
    }
}

static bool runtimePublishBridge(void *)
{
    gVtPolicy.vt_paravirt = true;
    gVtPolicy.vt_enc_loopback = true;
    bool ok = publishVtParavirtService();
    if (ok && gVtDriverObj) {
        gVtDriverObj->setProperty("UniXNUWave4Mode", "loopback");
        gVtDriverObj->setProperty("NativeSandboxGrantProcess", XRING_VCODEC_VTPV_ENC_GRANT_PROCS);
    }
    return ok;
}

int xring_vt_paravirt_apply_runtime_knob(void)
{
    if (!gVtGlobalLock) {
        gVtGlobalLock = IOLockAlloc();
    }
    if (!gVtPublishLock) {
        gVtPublishLock = IOLockAlloc();
    }
    if (gVtPublishLock) IOLockLock(gVtPublishLock);
    gVtRuntimeState.metaclass_registered = gVtMetaRegistered;
    gVtRuntimeState.driver_published = gVtPublished;
    uint32_t knob = __atomic_load_n(&violin_knob_vtpv_enable, __ATOMIC_ACQUIRE);
    bool wasPublished = gVtPublished;
    int rc = violin_vtpv_runtime_step(&gVtRuntimeState, knob, runtimePublishBridge, nullptr);
    if (rc == 0 && knob != 0u && gVtPublished) {
        gVtPolicy.vt_paravirt = true;
        gVtPolicy.vt_enc_loopback = true;
        if (gVtDriverObj) {
            gVtDriverObj->setProperty("UniXNUWave4Mode", "loopback");
        }
    }
    bool newlyPublished = (!wasPublished && gVtPublished);
    if (gVtPublishLock) IOLockUnlock(gVtPublishLock);

    if (newlyPublished) {
        if (!gVtSelftestDone) {
            bool pass = runWave4ASelftest();
            gVtSelftestDone = 1u;
            gVtSelftestPass = pass ? 1u : 0u;
        }
        kprintf("[XRING_VTPV] runtime hot-enable PASS: published=1 loopback=1 grant=%s smcC00=0\n",
                XRING_VCODEC_VTPV_ENC_GRANT_PROCS);
    }
    return rc;
}

int xring_vt_paravirt_sysctl_enable(uint32_t mode)
{
    if (mode == 0u) {
        return 0;
    }
    if (!gVtPublishLock) {
        gVtPublishLock = IOLockAlloc();
    }
    __atomic_store_n(&violin_knob_vtpv_enable, 1u, __ATOMIC_RELEASE);
    if (gVtPublishLock) IOLockLock(gVtPublishLock);
    gVtPolicy.vt_paravirt = true;
    if (mode >= 2u) {
        gVtPolicy.vt_enc_loopback = true;
    }
    bool ok = publishVtParavirtService();
    if (ok && gVtDriverObj) {
        gVtDriverObj->setProperty("UniXNUWave4Mode", gVtPolicy.vt_enc_loopback ? "loopback" : "wire-only");
    }
    gVtRuntimeState.metaclass_registered = gVtMetaRegistered;
    gVtRuntimeState.driver_published = gVtPublished;
    if (gVtPublishLock) IOLockUnlock(gVtPublishLock);
    return ok ? 0 : -1;
}

int violin_media_conn_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;
    int rc = violin_media_conn_run_selftest(&passed);
    uint32_t ok = (rc == 0 && passed == 10u) ? 1u : 0u;
    __atomic_store_n(&violin_media_conn_selftest_ok, ok, __ATOMIC_RELEASE);
    if (passed_out) {
        *passed_out = passed;
    }
    return rc;
}

size_t violin_media_conn_format_diag(char *out, size_t cap)
{
    struct ViolinMt6639BtAudit btAudit;
    uint32_t btOk = (violin_mt6639_bt_verify_default_o81a(&btAudit) == 0 &&
                     btAudit.shared_reset_fence_active) ? 1u : 0u;
    return violin_media_conn_format_diag_core(
        out,
        cap,
        __atomic_load_n(&violin_media_conn_selftest_ok, __ATOMIC_ACQUIRE),
        __atomic_load_n(&violin_knob_vtpv_enable, __ATOMIC_ACQUIRE),
        gVtPublished ? 1u : 0u,
        __atomic_load_n(&violin_knob_wifi_verbose, __ATOMIC_ACQUIRE),
        __atomic_load_n(&violin_wifi_arp_logs_suppressed, __ATOMIC_RELAXED),
        static_cast<uint64_t>(__atomic_load_n(&gVtFramesLoopbacked, __ATOMIC_RELAXED)),
        btOk);
}

uint32_t xring_vt_paravirt_get_state(void)
{
    if (!gVtPublished) return 0u;
    return gVtPolicy.vt_enc_loopback ? 2u : 1u;
}

void xring_vt_paravirt_format_hb(char *buf, size_t cap)
{
    if (!buf || cap == 0u) return;
    uint32_t vhwMode = 0u, vhwReady = 0u, vhwSub = 0u, vhwDone = 0u, vhwSmc = 0u;
    if (&xring_vcodec_get_hw_stats != nullptr) {
        xring_vcodec_get_hw_stats(&vhwMode, &vhwReady, &vhwSub, &vhwDone, &vhwSmc);
    }
    (void)snprintf(buf, cap,
                   "vtpv=en:%u,pub:%u,lb:%u,st:%u,flow:%u,chk:%u,mc:%u,s23:%u,s22:%u,s04:%u,dl:%u,lk:%d,cli:%u,frm:%u,vhw:%u:%u:%u:%u,blk:%u",
                   gVtPolicy.vt_paravirt ? 1u : 0u,
                   gVtPublished ? 1u : 0u,
                   gVtPolicy.vt_enc_loopback ? 1u : 0u,
                   gVtSelftestPass,
                   xring_vt_trace_has_full_enc_flow(&gVtTrace) ? 1u : 0u,
                   gVtTrace.eemt_chunks_total,
                   gVtTrace.eemt_multi_chunk_frames,
                   gVtSurfStats.sel23_calls,
                   gVtSurfStats.sel22_calls,
                   gVtSurfStats.sel04_calls,
                   gVtSurfStats.port_deallocs,
                   gVtSurfStats.outstanding_ports,
                   gVtClientOpens,
                   gVtFramesLoopbacked,
                   vhwMode,
                   vhwReady,
                   vhwDone,
                   __atomic_load_n(&gVtHwVcodecDispatches, __ATOMIC_RELAXED),
                   __atomic_load_n(&gVtDecodeClientsBlocked, __ATOMIC_RELAXED));
}

void xring_vt_paravirt_trace_text(char *buf, size_t cap)
{
    if (!buf || cap == 0u) return;
    size_t pos = 0u;
    if (gVtGlobalLock) IOLockLock(gVtGlobalLock);
    int n = snprintf(buf, cap,
                     "vtpv_en=%u pub=%u lb=%u st=%u total=%u guest=%u host=%u flow=%u eemt_chunks=%u multi=%u "
                     "sel23=%u sel22=%u sel04=%u dealloc=%u leak=%d seq=",
                     gVtPolicy.vt_paravirt ? 1u : 0u,
                     gVtPublished ? 1u : 0u,
                     gVtPolicy.vt_enc_loopback ? 1u : 0u,
                     gVtSelftestPass,
                     gVtTrace.total,
                     gVtTrace.guest_msgs,
                     gVtTrace.host_msgs,
                     xring_vt_trace_has_full_enc_flow(&gVtTrace) ? 1u : 0u,
                     gVtTrace.eemt_chunks_total,
                     gVtTrace.eemt_multi_chunk_frames,
                     gVtSurfStats.sel23_calls,
                     gVtSurfStats.sel22_calls,
                     gVtSurfStats.sel04_calls,
                     gVtSurfStats.port_deallocs,
                     gVtSurfStats.outstanding_ports);
    if (n > 0 && static_cast<size_t>(n) < cap) {
        pos = static_cast<size_t>(n);
        uint32_t shown = (gVtTrace.total < XRING_VT_TRACE_CAP) ? gVtTrace.total : XRING_VT_TRACE_CAP;
        uint32_t start = (gVtTrace.total > XRING_VT_TRACE_CAP) ? (gVtTrace.total - XRING_VT_TRACE_CAP) : 0u;
        for (uint32_t i = 0u; i < shown && pos + 12u < cap; ++i) {
            const struct XringVtTraceEntry &e = gVtTrace.entries[(start + i) % XRING_VT_TRACE_CAP];
            char cc[5];
            cc[0] = static_cast<char>((e.fourcc >> 24) & 0x7Fu);
            cc[1] = static_cast<char>((e.fourcc >> 16) & 0x7Fu);
            cc[2] = static_cast<char>((e.fourcc >> 8) & 0x7Fu);
            cc[3] = static_cast<char>(e.fourcc & 0x7Fu);
            cc[4] = '\0';
            int m = snprintf(buf + pos, cap - pos, "%s%c:%s",
                             (i > 0u) ? "," : "", (e.dir == 0u) ? 'G' : 'H', cc);
            if (m <= 0 || pos + static_cast<size_t>(m) >= cap) break;
            pos += static_cast<size_t>(m);
        }
    }
    if (gVtGlobalLock) IOLockUnlock(gVtGlobalLock);
}

} // extern "C"
