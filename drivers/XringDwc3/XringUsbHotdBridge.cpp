/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * XRING O1 Dual-CDC Port 1 BSD character device (/dev/violin-usb) & plugin bridge.
 *
 * Strictly zero-MMIO at boot_init(), zero OSMetaClass / __ZTV, zero __ubsan,
 * zero dc ivac, zero smc, zero __mod_init_func, zero XNU source tree patches.
 * Spawns a lightweight deferred registration thread so devfs_make_node("violin-usb")
 * succeeds automatically once bsd_init() sets devfs_ready=1.
 */
#include "XringUsbHotdBridge.h"
#include "XringDualCdcCore.h"
#include "XringHotdProtoCore.h"

#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/ioccom.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>

extern "C" {

volatile uint32_t violin_knob_usb_dual_cdc = 0u;
volatile uint32_t xring_hotd_selftest_ok = 0u;

} /* extern "C" */

namespace {

constexpr uint32_t kHotdReadIdleTimeoutMs  = 5000u;
constexpr uint32_t kHotdWriteBackpressureMs = 10u;
constexpr uint32_t kHotdBounceBytes         = 65536u;

struct ViolinUsbStatusIoc {
    uint32_t ready;
    uint32_t generation;
    uint32_t rx_pending;
    uint32_t tx_free;
};

constexpr unsigned long kViolinUsbIocStatus = _IOR('U', 1, ViolinUsbStatusIoc);
constexpr unsigned long kViolinUsbIocFlush  = _IO('U', 2);

struct HotdDynamicBuffers {
    XringHotdSpsc rxRing;
    XringHotdSpsc txRing;
    uint8_t rxBounce[kHotdBounceBytes];
    uint8_t txBounce[kHotdBounceBytes];
};

struct HotdBridgeState {
    HotdDynamicBuffers *bufs; /* Dynamically allocated via IOMallocZeroData (keeps __DATA,__bss < 256 B) */

    lck_grp_t *lckGrp;
    lck_mtx_t *openLock;
    lck_mtx_t *rxLock;
    lck_mtx_t *txLock;

    int major;
    void *devfsNode;
    int waitChan;

    volatile uint32_t initialized;
    volatile uint32_t devfsReady;
    volatile int32_t  openCount;
    volatile uint32_t ioSeq;
    volatile uint32_t dualActive;
    volatile uint32_t dataReady;
    volatile uint32_t generation;
    volatile uint32_t reconfigPending;
    volatile uint32_t clearStalls;
    volatile uint64_t rxBytes;
    volatile uint64_t txBytes;
    volatile uint64_t txZlp;
    volatile uint64_t rxErrors;
    volatile uint64_t txErrors;

    xring_hotd_wake_cb_t wakeWorkerCb;
};

static HotdBridgeState gHotd;

static HotdDynamicBuffers *hotdEnsureBuffersLocked(void)
{
    HotdDynamicBuffers *b = __atomic_load_n(&gHotd.bufs, __ATOMIC_ACQUIRE);
    if (b != nullptr) {
        return b;
    }
    b = static_cast<HotdDynamicBuffers *>(IOMallocZeroData(sizeof(HotdDynamicBuffers)));
    if (b == nullptr) {
        kprintf("[XRING_HOTD] WARN: IOMallocZeroData(%zu) failed\n", sizeof(HotdDynamicBuffers));
        return nullptr;
    }
    xr_hotd_spsc_init(&b->rxRing);
    xr_hotd_spsc_init(&b->txRing);
    __atomic_store_n(&gHotd.bufs, b, __ATOMIC_RELEASE);
    return b;
}

static HotdDynamicBuffers *hotdEnsureBuffers(void)
{
    HotdDynamicBuffers *b = __atomic_load_n(&gHotd.bufs, __ATOMIC_ACQUIRE);
    if (b != nullptr) {
        return b;
    }
    if (gHotd.openLock == nullptr) {
        return nullptr;
    }
    lck_mtx_lock(gHotd.openLock);
    b = hotdEnsureBuffersLocked();
    lck_mtx_unlock(gHotd.openLock);
    return b;
}

static inline void hotdNotifyIoWakeup()
{
    __atomic_add_fetch(&gHotd.ioSeq, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(&gHotd.waitChan));
}

static inline void hotdWakeUsbWorker()
{
    xring_hotd_wake_cb_t cb = __atomic_load_n(&gHotd.wakeWorkerCb, __ATOMIC_ACQUIRE);
    if (cb != nullptr) {
        cb();
    }
}

/* Local cdevsw fallback stubs (avoids unexported _eno_* symbols in RELEASE XNU) */
static int hotdEnoStop(struct tty *, int) { return ENOTTY; }
static int hotdEnoReset(int) { return ENODEV; }
static int hotdEnoSelect(dev_t, int, void *, struct proc *) { return ENODEV; }
static int hotdEnoMmap(void) { return -1; }
static void hotdEnoStrat(struct buf *) {}

static int hotdCdevOpen(dev_t, int, int, struct proc *)
{
    if (gHotd.openLock == nullptr) {
        return ENXIO;
    }
    lck_mtx_lock(gHotd.openLock);
    if (__atomic_load_n(&gHotd.openCount, __ATOMIC_ACQUIRE) > 0) {
        lck_mtx_unlock(gHotd.openLock);
        return EBUSY;
    }
    if (hotdEnsureBuffersLocked() == nullptr) {
        lck_mtx_unlock(gHotd.openLock);
        return ENOMEM;
    }
    __atomic_store_n(&gHotd.openCount, 1, __ATOMIC_RELEASE);
    lck_mtx_unlock(gHotd.openLock);
    hotdWakeUsbWorker();
    return 0;
}

static int hotdCdevClose(dev_t, int, int, struct proc *)
{
    if (gHotd.openLock == nullptr) {
        return 0;
    }
    lck_mtx_lock(gHotd.openLock);
    __atomic_store_n(&gHotd.openCount, 0, __ATOMIC_RELEASE);
    lck_mtx_unlock(gHotd.openLock);
    hotdNotifyIoWakeup();
    return 0;
}

static int hotdCdevRead(dev_t, struct uio *uio, int ioflag)
{
    HotdDynamicBuffers *b = __atomic_load_n(&gHotd.bufs, __ATOMIC_ACQUIRE);
    if (gHotd.rxLock == nullptr || uio == nullptr || b == nullptr) {
        return ENXIO;
    }
    int error = 0;
    size_t moved = 0u;

    lck_mtx_lock(gHotd.rxLock);
    while (uio_resid(uio) > 0) {
        uint32_t seqBefore = __atomic_load_n(&gHotd.ioSeq, __ATOMIC_ACQUIRE);
        size_t want = static_cast<size_t>(uio_resid(uio));
        if (want > sizeof(b->rxBounce)) {
            want = sizeof(b->rxBounce);
        }
        size_t got = xr_hotd_spsc_pop(&b->rxRing, b->rxBounce, want);
        if (got > 0u) {
            hotdWakeUsbWorker();
            error = uiomove(reinterpret_cast<caddr_t>(b->rxBounce), static_cast<int>(got), uio);
            if (error != 0) {
                break;
            }
            moved += got;
            if (xr_hotd_spsc_used(&b->rxRing) == 0u) {
                break;
            }
            continue;
        }
        if (moved > 0u || __atomic_load_n(&gHotd.openCount, __ATOMIC_ACQUIRE) == 0) {
            break;
        }
        if ((ioflag & IO_NDELAY) != 0) {
            error = EAGAIN;
            break;
        }
        uint64_t deadline = 0ULL;
        clock_interval_to_deadline(kHotdReadIdleTimeoutMs, NSEC_PER_MSEC, &deadline);
        wait_result_t wr = assert_wait_deadline(reinterpret_cast<event_t>(&gHotd.waitChan),
                                                THREAD_ABORTSAFE, deadline);
        if (wr == THREAD_WAITING) {
            if (xr_hotd_read_should_skip_wait(
                    __atomic_load_n(&gHotd.ioSeq, __ATOMIC_ACQUIRE),
                    seqBefore,
                    static_cast<size_t>(xr_hotd_spsc_used(&b->rxRing)),
                    __atomic_load_n(&gHotd.openCount, __ATOMIC_ACQUIRE))) {
                clear_wait(current_thread(), THREAD_AWAKENED);
                continue;
            }
            lck_mtx_unlock(gHotd.rxLock);
            wr = thread_block(THREAD_CONTINUE_NULL);
            lck_mtx_lock(gHotd.rxLock);
        }
        if (wr == THREAD_INTERRUPTED) {
            error = EINTR;
            break;
        }
    }
    lck_mtx_unlock(gHotd.rxLock);
    return (moved > 0u) ? 0 : error;
}

static int hotdWriteWaitRoomLocked(HotdDynamicBuffers *b, uint32_t seqBefore)
{
    uint64_t deadline = 0ULL;
    clock_interval_to_deadline(kHotdWriteBackpressureMs, NSEC_PER_MSEC, &deadline);
    wait_result_t wr = assert_wait_deadline(reinterpret_cast<event_t>(&gHotd.waitChan),
                                            THREAD_ABORTSAFE, deadline);
    if (wr == THREAD_WAITING) {
        if (xr_hotd_write_should_skip_wait(
                __atomic_load_n(&gHotd.ioSeq, __ATOMIC_ACQUIRE),
                seqBefore,
                static_cast<size_t>(xr_hotd_spsc_free(&b->txRing)),
                static_cast<int>(__atomic_load_n(&gHotd.dataReady, __ATOMIC_ACQUIRE)),
                __atomic_load_n(&gHotd.openCount, __ATOMIC_ACQUIRE))) {
            clear_wait(current_thread(), THREAD_AWAKENED);
            return 0;
        }
        lck_mtx_unlock(gHotd.txLock);
        wr = thread_block(THREAD_CONTINUE_NULL);
        lck_mtx_lock(gHotd.txLock);
    }
    return (wr == THREAD_INTERRUPTED) ? EINTR : 0;
}

static int hotdCdevWrite(dev_t, struct uio *uio, int ioflag)
{
    HotdDynamicBuffers *b = __atomic_load_n(&gHotd.bufs, __ATOMIC_ACQUIRE);
    if (gHotd.txLock == nullptr || uio == nullptr || b == nullptr) {
        return ENXIO;
    }
    int error = 0;
    size_t moved = 0u;

    lck_mtx_lock(gHotd.txLock);
    while (uio_resid(uio) > 0) {
        if (__atomic_load_n(&gHotd.openCount, __ATOMIC_ACQUIRE) == 0) {
            error = EPIPE;
            break;
        }
        if (__atomic_load_n(&gHotd.dataReady, __ATOMIC_ACQUIRE) == 0u) {
            if (moved > 0u) {
                break;
            }
            if ((ioflag & IO_NDELAY) != 0) {
                error = EAGAIN;
                break;
            }
            struct timespec ts = { 0, 20 * NSEC_PER_MSEC };
            error = msleep(&gHotd.waitChan, gHotd.txLock, PZERO | PCATCH, "violin-usb-w0", &ts);
            if (error == EWOULDBLOCK) {
                error = 0;
                continue;
            }
            if (error != 0) {
                break;
            }
            continue;
        }
        uint32_t seqBefore = __atomic_load_n(&gHotd.ioSeq, __ATOMIC_ACQUIRE);
        size_t room = static_cast<size_t>(xr_hotd_spsc_free(&b->txRing));
        if (room == 0u) {
            hotdWakeUsbWorker();
            if ((ioflag & IO_NDELAY) != 0) {
                error = (moved > 0u) ? 0 : EAGAIN;
                break;
            }
            error = hotdWriteWaitRoomLocked(b, seqBefore);
            if (error != 0) {
                break;
            }
            continue;
        }
        size_t want = static_cast<size_t>(uio_resid(uio));
        if (want > room) want = room;
        if (want > sizeof(b->txBounce)) want = sizeof(b->txBounce);

        error = uiomove(reinterpret_cast<caddr_t>(b->txBounce), static_cast<int>(want), uio);
        if (error != 0) {
            break;
        }
        size_t off = 0u;
        while (off < want) {
            uint32_t wseq = __atomic_load_n(&gHotd.ioSeq, __ATOMIC_ACQUIRE);
            size_t put = xr_hotd_spsc_push(&b->txRing, b->txBounce + off, want - off);
            if (put > 0u) {
                off += put;
                moved += put;
                hotdWakeUsbWorker();
            } else {
                hotdWakeUsbWorker();
                error = hotdWriteWaitRoomLocked(b, wseq);
                if (error != 0) {
                    break;
                }
                if (__atomic_load_n(&gHotd.dataReady, __ATOMIC_ACQUIRE) == 0u ||
                    __atomic_load_n(&gHotd.openCount, __ATOMIC_ACQUIRE) == 0) {
                    error = EPIPE;
                    break;
                }
            }
        }
        if (error != 0) {
            break;
        }
    }
    lck_mtx_unlock(gHotd.txLock);
    return (moved > 0u && error == 0) ? 0 : error;
}

static int hotdCdevIoctl(dev_t, u_long cmd, caddr_t data, int, struct proc *)
{
    HotdDynamicBuffers *b = __atomic_load_n(&gHotd.bufs, __ATOMIC_ACQUIRE);
    if (cmd == kViolinUsbIocStatus && data != nullptr) {
        auto *st = reinterpret_cast<ViolinUsbStatusIoc *>(data);
        st->ready = __atomic_load_n(&gHotd.dataReady, __ATOMIC_ACQUIRE);
        st->generation = __atomic_load_n(&gHotd.generation, __ATOMIC_ACQUIRE);
        st->rx_pending = (b != nullptr) ? xr_hotd_spsc_used(&b->rxRing) : 0u;
        st->tx_free = (b != nullptr) ? xr_hotd_spsc_free(&b->txRing) : 0u;
        return 0;
    }
    if (cmd == kViolinUsbIocFlush) {
        if (gHotd.rxLock == nullptr) {
            return ENXIO;
        }
        if (b != nullptr) {
            lck_mtx_lock(gHotd.rxLock);
            xr_hotd_spsc_flush_consumer(&b->rxRing);
            lck_mtx_unlock(gHotd.rxLock);
        }
        hotdWakeUsbWorker();
        return 0;
    }
    return ENOTTY;
}

static const struct cdevsw gViolinHotdCdevsw = {
    .d_open       = hotdCdevOpen,
    .d_close      = hotdCdevClose,
    .d_read       = hotdCdevRead,
    .d_write      = hotdCdevWrite,
    .d_ioctl      = hotdCdevIoctl,
    .d_stop       = hotdEnoStop,
    .d_reset      = hotdEnoReset,
    .d_ttys       = nullptr,
    .d_select     = hotdEnoSelect,
    .d_mmap       = hotdEnoMmap,
    .d_strategy   = hotdEnoStrat,
    .d_reserved_1 = nullptr,
    .d_reserved_2 = nullptr,
    .d_type       = 0,
};

static void hotdDevfsRegisterThread(void *, wait_result_t)
{
    /* Wait briefly for bsd_init() -> devfs_sinit() to set devfs_ready=1, then create /dev/violin-usb */
    IOSleep(250u);
    for (uint32_t attempt = 0u; attempt < 600u; attempt++) {
        if (gHotd.major < 0) {
            return;
        }
        void *node = devfs_make_node(makedev(gHotd.major, 0), DEVFS_CHAR,
                                     0, 0, 0600, "violin-usb");
        if (node != nullptr) {
            gHotd.devfsNode = node;
            __atomic_store_n(&gHotd.devfsReady, 1u, __ATOMIC_RELEASE);
            kprintf("[XRING_HOTD] /dev/violin-usb ready (major=%d dual_cdc=%u)\n",
                    gHotd.major, __atomic_load_n(&violin_knob_usb_dual_cdc, __ATOMIC_ACQUIRE));
            return;
        }
        IOSleep(100u);
    }
    kprintf("[XRING_HOTD] WARN: devfs_make_node(/dev/violin-usb) timed out\n");
}

} /* namespace */

extern "C" {

int xring_hotd_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;
    int rc = xring_hotd_core_selftest(&passed);
    if (passed_out != nullptr) {
        *passed_out = passed;
    }
    __atomic_store_n(&xring_hotd_selftest_ok,
                     (rc == 0 && passed == XR_HOTD_SELFTEST_EXPECTED) ? 1u : 0u,
                     __ATOMIC_RELEASE);
    return rc;
}

int xring_hotd_boot_init(void)
{
    if (__atomic_exchange_n(&gHotd.initialized, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return 0;
    }

    gHotd.major = -1;

    uint32_t dualArg = 0u;
    if (PE_parse_boot_argn("usb-dual-cdc", &dualArg, sizeof(dualArg))) {
        __atomic_store_n(&violin_knob_usb_dual_cdc, (dualArg != 0u) ? 1u : 0u, __ATOMIC_RELEASE);
    }

    gHotd.lckGrp = lck_grp_alloc_init("violin-usb", LCK_GRP_ATTR_NULL);
    if (gHotd.lckGrp != nullptr) {
        gHotd.openLock = lck_mtx_alloc_init(gHotd.lckGrp, LCK_ATTR_NULL);
        gHotd.rxLock   = lck_mtx_alloc_init(gHotd.lckGrp, LCK_ATTR_NULL);
        gHotd.txLock   = lck_mtx_alloc_init(gHotd.lckGrp, LCK_ATTR_NULL);
    }
    if (__atomic_load_n(&violin_knob_usb_dual_cdc, __ATOMIC_ACQUIRE) != 0u) {
        (void)hotdEnsureBuffers();
    }

    int maj = cdevsw_add(-1, &gViolinHotdCdevsw);
    if (maj >= 0) {
        gHotd.major = maj;
        thread_t thr = nullptr;
        if (kernel_thread_start(hotdDevfsRegisterThread, nullptr, &thr) == KERN_SUCCESS) {
            thread_deallocate(thr);
        }
    } else {
        kprintf("[XRING_HOTD] WARN: cdevsw_add failed (%d)\n", maj);
    }

    kprintf("[XRING_HOTD] boot_init ok major=%d dual_cdc_knob=%u (zero-MMIO)\n",
            gHotd.major, __atomic_load_n(&violin_knob_usb_dual_cdc, __ATOMIC_ACQUIRE));
    return 0;
}

int xring_hotd_apply_runtime_knob(void)
{
    if (__atomic_load_n(&violin_knob_usb_dual_cdc, __ATOMIC_ACQUIRE) != 0u) {
        (void)hotdEnsureBuffers();
    }
    __atomic_store_n(&gHotd.reconfigPending, 1u, __ATOMIC_RELEASE);
    hotdWakeUsbWorker();
    kprintf("[XRING_HOTD] runtime knob usb.dual_cdc=%u queued for clean reconnect\n",
            __atomic_load_n(&violin_knob_usb_dual_cdc, __ATOMIC_ACQUIRE));
    return 0;
}

size_t xring_hotd_format_diag(char *out, size_t cap)
{
    HotdDynamicBuffers *b = __atomic_load_n(&gHotd.bufs, __ATOMIC_ACQUIRE);
    XringHotdDiagSnapshot s;
    xr_dcdc_memzero(&s, sizeof(s));
    s.dual_cdc_knob   = __atomic_load_n(&violin_knob_usb_dual_cdc, __ATOMIC_ACQUIRE);
    s.dual_cdc_active = __atomic_load_n(&gHotd.dualActive, __ATOMIC_ACQUIRE);
    s.devfs_ready     = __atomic_load_n(&gHotd.devfsReady, __ATOMIC_ACQUIRE);
    s.data_ready      = __atomic_load_n(&gHotd.dataReady, __ATOMIC_ACQUIRE);
    s.open_count      = static_cast<uint32_t>(__atomic_load_n(&gHotd.openCount, __ATOMIC_ACQUIRE));
    s.generation      = __atomic_load_n(&gHotd.generation, __ATOMIC_ACQUIRE);
    s.rx_pending      = (b != nullptr) ? xr_hotd_spsc_used(&b->rxRing) : 0u;
    s.tx_free         = (b != nullptr) ? xr_hotd_spsc_free(&b->txRing) : 0u;
    s.selftest_ok     = __atomic_load_n(&xring_hotd_selftest_ok, __ATOMIC_ACQUIRE);
    s.clear_stalls    = __atomic_load_n(&gHotd.clearStalls, __ATOMIC_ACQUIRE);
    s.rx_bytes        = __atomic_load_n(&gHotd.rxBytes, __ATOMIC_ACQUIRE);
    s.tx_bytes        = __atomic_load_n(&gHotd.txBytes, __ATOMIC_ACQUIRE);
    s.tx_zlp          = __atomic_load_n(&gHotd.txZlp, __ATOMIC_ACQUIRE);
    s.rx_errors       = __atomic_load_n(&gHotd.rxErrors, __ATOMIC_ACQUIRE);
    s.tx_errors       = __atomic_load_n(&gHotd.txErrors, __ATOMIC_ACQUIRE);
    return xr_hotd_format_diag_line(out, cap, &s);
}

void xring_hotd_set_worker_wake_cb(xring_hotd_wake_cb_t wake_cb)
{
    __atomic_store_n(&gHotd.wakeWorkerCb, wake_cb, __ATOMIC_RELEASE);
}

size_t xring_hotd_dwc3_rx_free(void)
{
    HotdDynamicBuffers *b = __atomic_load_n(&gHotd.bufs, __ATOMIC_ACQUIRE);
    return (b != nullptr) ? static_cast<size_t>(xr_hotd_spsc_free(&b->rxRing)) : 0u;
}

size_t xring_hotd_dwc3_rx_push(const uint8_t *data, size_t len)
{
    HotdDynamicBuffers *b = __atomic_load_n(&gHotd.bufs, __ATOMIC_ACQUIRE);
    if (b == nullptr) {
        return 0u;
    }
    size_t n = xr_hotd_spsc_push(&b->rxRing, data, len);
    if (n > 0u) {
        hotdNotifyIoWakeup();
    }
    return n;
}

size_t xring_hotd_dwc3_tx_pop(uint8_t *dst, size_t max_len)
{
    HotdDynamicBuffers *b = __atomic_load_n(&gHotd.bufs, __ATOMIC_ACQUIRE);
    if (b == nullptr) {
        return 0u;
    }
    size_t n = xr_hotd_spsc_pop(&b->txRing, dst, max_len);
    if (n > 0u) {
        hotdNotifyIoWakeup();
    }
    return n;
}

size_t xring_hotd_dwc3_tx_pending(void)
{
    HotdDynamicBuffers *b = __atomic_load_n(&gHotd.bufs, __ATOMIC_ACQUIRE);
    return (b != nullptr) ? static_cast<size_t>(xr_hotd_spsc_used(&b->txRing)) : 0u;
}

void xring_hotd_dwc3_on_state_change(uint32_t dual_active, uint32_t data_ready, uint32_t generation)
{
    if (dual_active != 0u) {
        (void)hotdEnsureBuffers();
    }
    __atomic_store_n(&gHotd.dualActive, dual_active, __ATOMIC_RELEASE);
    __atomic_store_n(&gHotd.dataReady, data_ready, __ATOMIC_RELEASE);
    __atomic_store_n(&gHotd.generation, generation, __ATOMIC_RELEASE);
    HotdDynamicBuffers *b = __atomic_load_n(&gHotd.bufs, __ATOMIC_ACQUIRE);
    if (data_ready == 0u && b != nullptr) {
        /* Discard stale queued TX so the next host open starts clean */
        xr_hotd_spsc_flush_consumer(&b->txRing);
    }
    hotdNotifyIoWakeup();
}

void xring_hotd_dwc3_update_stats(uint32_t dual_active, uint32_t data_ready, uint32_t generation,
                                  uint64_t rx_bytes, uint64_t tx_bytes, uint64_t tx_zlp,
                                  uint64_t rx_errors, uint64_t tx_errors, uint32_t clear_stalls)
{
    __atomic_store_n(&gHotd.dualActive, dual_active, __ATOMIC_RELEASE);
    __atomic_store_n(&gHotd.dataReady, data_ready, __ATOMIC_RELEASE);
    __atomic_store_n(&gHotd.generation, generation, __ATOMIC_RELEASE);
    __atomic_store_n(&gHotd.rxBytes, rx_bytes, __ATOMIC_RELEASE);
    __atomic_store_n(&gHotd.txBytes, tx_bytes, __ATOMIC_RELEASE);
    __atomic_store_n(&gHotd.txZlp, tx_zlp, __ATOMIC_RELEASE);
    __atomic_store_n(&gHotd.rxErrors, rx_errors, __ATOMIC_RELEASE);
    __atomic_store_n(&gHotd.txErrors, tx_errors, __ATOMIC_RELEASE);
    __atomic_store_n(&gHotd.clearStalls, clear_stalls, __ATOMIC_RELEASE);
}

bool xring_hotd_take_reconfig_request(uint32_t *want_dual_out)
{
    if (__atomic_exchange_n(&gHotd.reconfigPending, 0u, __ATOMIC_ACQ_REL) == 0u) {
        return false;
    }
    if (want_dual_out != nullptr) {
        *want_dual_out = __atomic_load_n(&violin_knob_usb_dual_cdc, __ATOMIC_ACQUIRE);
    }
    return true;
}

} /* extern "C" */
