// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringUsbHost.cpp — XRING O1 / O81A (`violin`) RELEASE arm64e USB-C Host Driver
 *
 * Architectural & Safety Properties:
 *   - Pure `extern "C"` module: ZERO OSMetaClass subclasses -> ZERO __ZTV/__ZTI,
 *     0 B native __DATA_CONST vtable bloat (preserves <= 97 pages), 0 PAC mismatches.
 *   - Default boot (`usb.host = 0`): 100% passive, ZERO writes to DWC3, USB_SCTRL,
 *     ComboPHY, PTN3222, SC660X, SC6601A, HL7603, FSA4480, or OTG GPIOs, and ZERO
 *     I2C6 accesses while XringBatteryFastCharge owns I2C6 (`tcpc=fc_owned`).
 *   - XRING O1 DW APB GPIO (`dw_gpio7` @ 0xEC128200 `otg_en` PAD_GPIO_229 bit 14):
 *     uses atomic hiword-masked DR0 (+0x08) / DR1 (+0x0C) per DW_apb_gpio_header.h
 *     and XringGpioFastCharge.cpp (NEVER writes +0x00, NEVER writes secure HSS2_IOM +0x818).
 *   - Non-coherent ARM64 DMA (no SMMU / no dma-coherent on XRING O1 USB):
 *     Write-Combine physically-contiguous IOBufferMemoryDescriptor + explicit
 *     `dc civac` + `dsb sy` (ZERO `dc ivac` instructions!), with full multi-scratchpad
 *     4 KiB (`0x0000000FFFFFF000ULL`) alignment matching O81A HCSPARAMS2 (max_scratchpads=2).
 *   - CAS-safe `ensureBootInited()` + `IOLock`-serialized `diag.usbhost` / knob / reboot paths.
 *   - QEMU gate (`violin_qemu=1`): runs 14/14 pure-C11 selftest with ZERO MMIO/I2C/GPIO.
 */
#include "XringUsbHost.h"
#include "XringUsbHostCore.h"
#include "XringGpio.h"
#include "XringI2c.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSharedPtr.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>

extern "C" {
void kprintf(const char *fmt, ...);

/* Weak bindings to existing live-kernel FastCharge & DWC3 Device-mode symbols (all defined in Phase 1) */
extern volatile uint32_t xring_fc_active_stage __attribute__((weak));
extern volatile uint32_t xring_fc_raw_ext_pub __attribute__((weak));
extern volatile uint32_t xring_dwc3_stats[4] __attribute__((weak));
extern bool xring_battery_start(void) __attribute__((weak));
extern bool xring_dwc3_quiesce_device(void) __attribute__((weak));

/* Weak-DEFINED I2C6 arbiter hook: overridable by future FastCharge arbiter, zero unresolved link refs! */
__attribute__((weak)) bool xring_battery_pause_i2c6_for_usbhost(bool pause)
{
    (void)pause;
    return false;
}

volatile uint32_t xring_usbhost_stats[4] = {0u, 0u, XR_USBH_DENY_DISABLED, 0u};
volatile uint32_t xring_usbhost_selftest_ok = 0u;
volatile uint32_t violin_knob_usb_host = 0u;
}

namespace {

constexpr uint64_t kDmaMask64Aligned = 0x0000000FFFFFFFC0ULL;
constexpr uint64_t kDmaMask4KAligned = 0x0000000FFFFFF000ULL;
constexpr uint32_t kXhciRingTrbs = 64u;
constexpr uint32_t kXhciDmaPageBytes = 4096u;
constexpr uint32_t kMaxScratchpadsSupported = 64u;

struct XringUsbHostDmaBuf {
    IOBufferMemoryDescriptor *desc = nullptr;
    void *va = nullptr;
    uint64_t pa = 0u;
    size_t len = 0u;
};

struct XringUsbHostContext {
    IOMemoryMap *maps[XR_USBH_BLK_COUNT] = {};
    uintptr_t bases[XR_USBH_BLK_COUNT] = {};
    uint64_t sizes[XR_USBH_BLK_COUNT] = {};

    /* Dedicated safe mapping for dw_gpio7 @ 0xEC128200 (otg_en = PAD_GPIO_229 bit 14) */
    IOMemoryMap *gpio7Map = nullptr;
    uintptr_t gpio7Base = 0u;
    bool gpio7Verified = false;

    /* Lazy-mapped clock/reset/idle gate windows (HSS1_CRG @ 0xE1A83000, LPIS_ACTRL @ 0xE1508000) */
    IOMemoryMap *hss1CrgMap = nullptr;
    uintptr_t hss1CrgBase = 0u;
    IOMemoryMap *lpisActrlMap = nullptr;
    uintptr_t lpisActrlBase = 0u;

    /* Lazy-initialized I2C buses: i2c6 is NEVER touched while XringBattery owns it! */
    XringI2cBus i2c6;
    XringI2cBus i2c12;
    XringI2cBus i2c13;
    bool i2c6Ready = false;
    bool i2c12Ready = false;
    bool i2c13Ready = false;
    bool i2c6ExclusiveGranted = false;

    /* Non-coherent DMA pools (allocated ONLY if usb.host=1 passes all interlocks) */
    XringUsbHostDmaBuf dcbaaBuf;
    XringUsbHostDmaBuf scratchArrBuf;
    XringUsbHostDmaBuf scratchPagesBuf;
    XringUsbHostDmaBuf cmdRingBuf;
    XringUsbHostDmaBuf evtRingBuf;
    XringUsbHostDmaBuf erstBuf;

    XringUsbHostState state = {};
    XringXhciState xhci = {};
    XringXhciCaps cachedCaps = {};
    IOLock *stateLock = nullptr;
    uint32_t fcBootStage = 0u;
    bool capsValid = false;
    bool isQemu = false;
    bool mmioReady = false;
};

static XringUsbHostContext gUsbHost;
static volatile uint32_t sBootInitState = 0u; /* 0 = uninit, 1 = initing, 2 = ready */

inline uint32_t mmioRd32(uintptr_t addr)
{
    uint32_t v = *reinterpret_cast<volatile uint32_t *>(addr);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

inline void mmioWr32(uintptr_t addr, uint32_t v)
{
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(addr) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

/* Non-coherent DMA cache sync: ALWAYS `dc civac` + `dsb sy`, ZERO `dc ivac`! */
inline void dmaCleanInvalidateRange(void *va, size_t len)
{
    if (va == nullptr || len == 0u) {
        return;
    }
    uintptr_t p = reinterpret_cast<uintptr_t>(va) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = reinterpret_cast<uintptr_t>(va) + len;
    __asm__ volatile("dsb sy" ::: "memory");
    for (; p < end; p += 64u) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

bool checkQemuMode()
{
    uint32_t q = 0u;
    (void)PE_parse_boot_argn("violin_qemu", &q, sizeof(q));
    return (q != 0u);
}

IOLock *ensureStateLock()
{
    IOLock *cur = __atomic_load_n(&gUsbHost.stateLock, __ATOMIC_ACQUIRE);
    if (cur != nullptr) {
        return cur;
    }
    IOLock *fresh = IOLockAlloc();
    if (fresh == nullptr) {
        return nullptr;
    }
    IOLock *expected = nullptr;
    if (__atomic_compare_exchange_n(&gUsbHost.stateLock, &expected, fresh,
                                    false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return fresh;
    }
    IOLockFree(fresh);
    return expected;
}

bool lookupArmIoReg(const char *nodePath, uint64_t *outPa, uint64_t *outSz)
{
    IORegistryEntry *soc = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    if (soc == nullptr) {
        return false;
    }
    IORegistryEntry *node = IORegistryEntry::fromPath(nodePath, gIODTPlane);
    if (node == nullptr) {
        soc->release();
        return false;
    }
    OSData *ranges = OSDynamicCast(OSData, soc->getProperty("ranges"));
    OSData *reg = OSDynamicCast(OSData, node->getProperty("reg"));
    uint64_t bus[3] = {};
    uint64_t region[2] = {};
    bool ok = (ranges != nullptr) && (ranges->getLength() >= sizeof(bus)) &&
              (reg != nullptr) && (reg->getLength() >= sizeof(region));
    if (ok) {
        memcpy(bus, ranges->getBytesNoCopy(), sizeof(bus));
        memcpy(region, reg->getBytesNoCopy(), sizeof(region));
    }
    soc->release();
    node->release();
    if (!ok) {
        return false;
    }
    if (region[0] < bus[0] || (region[0] - bus[0]) > bus[2] ||
        region[1] == 0u || region[1] > bus[2] - (region[0] - bus[0])) {
        return false;
    }
    *outPa = bus[1] + (region[0] - bus[0]);
    *outSz = region[1];
    return true;
}

bool mapPhysWindow(uint64_t pa, uint64_t sz, IOMemoryMap **outMap, uintptr_t *outBase)
{
    uint64_t pagePa = pa & ~0xFFFULL;
    uint64_t pageOff = pa - pagePa;
    uint64_t mapSz = ((pageOff + sz) + 0xFFFULL) & ~0xFFFULL;

    OSSharedPtr<IOMemoryDescriptor> desc(
        IOMemoryDescriptor::withPhysicalAddress(pagePa, mapSz, kIODirectionInOut), OSNoRetain);
    if (!desc) {
        return false;
    }
    IOMemoryMap *map = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
    if (map == nullptr || map->getVirtualAddress() == 0u) {
        if (map != nullptr) {
            map->release();
        }
        return false;
    }
    *outMap = map;
    *outBase = static_cast<uintptr_t>(map->getVirtualAddress()) + static_cast<uintptr_t>(pageOff);
    return true;
}

bool mapBlockFromAdt(XringUsbHostBlock blk, const char *adtPath, uint64_t minSize)
{
    size_t idx = static_cast<size_t>(blk);
    if (idx < XR_USBH_BLK_COUNT && gUsbHost.bases[idx] != 0u && gUsbHost.sizes[idx] >= minSize) {
        return true;
    }
    uint64_t pa = 0u, sz = 0u;
    if (!lookupArmIoReg(adtPath, &pa, &sz) || sz < minSize) {
        return false;
    }
    if (!mapPhysWindow(pa, sz, &gUsbHost.maps[idx], &gUsbHost.bases[idx])) {
        return false;
    }
    gUsbHost.sizes[idx] = sz;
    return true;
}

uint32_t readDwc3BringupStage()
{
    if (&xring_dwc3_stats[0] == nullptr) {
        return 0u;
    }
    return __atomic_load_n(&xring_dwc3_stats[0], __ATOMIC_ACQUIRE);
}

/*
 * Lazily map USB/CRG/LPIS windows and verify HSS1_CRG clocks, HSS1_CRG resets,
 * LPIS_ACTRL bus-idle exit, USB_SCTRL CTRL_RST_N_RO bit 0, and xring_dwc3_stats[0] >= 6
 * BEFORE allowing ANY DWC3 register read/write (prevents AXI SError on unclocked DWC3!).
 */
bool checkDwc3ClockedAndMappedLocked()
{
    if (gUsbHost.isQemu || checkQemuMode()) {
        return false;
    }
    uint32_t dwc3Stage = readDwc3BringupStage();
    if (dwc3Stage < XR_USBH_DWC3_MIN_LIVE_STAGE) {
        return false;
    }
    if (gUsbHost.hss1CrgBase == 0u) {
        uint64_t pa = 0u, sz = 0u;
        if (lookupArmIoReg("/arm-io/hss1-crg", &pa, &sz) && sz >= 0x40u) {
            (void)mapPhysWindow(pa, sz, &gUsbHost.hss1CrgMap, &gUsbHost.hss1CrgBase);
        }
    }
    if (gUsbHost.lpisActrlBase == 0u) {
        uint64_t pa = 0u, sz = 0u;
        if (lookupArmIoReg("/arm-io/lpis-actrl", &pa, &sz) && sz >= 0x500u) {
            (void)mapPhysWindow(pa, sz, &gUsbHost.lpisActrlMap, &gUsbHost.lpisActrlBase);
        }
    }
    if (gUsbHost.hss1CrgBase == 0u || gUsbHost.lpisActrlBase == 0u) {
        return false;
    }
    if (!gUsbHost.mmioReady) {
        bool okDwc = mapBlockFromAdt(XR_USBH_BLK_DWC3, "/arm-io/dwc3", 0xD000u);
        bool okSctrl = mapBlockFromAdt(XR_USBH_BLK_USB_SCTRL, "/arm-io/usb-sctrl", 0x300u);
        bool okTca = mapBlockFromAdt(XR_USBH_BLK_COMBOPHY_TCA, "/arm-io/usb-combophy-tca", 0x40u);
        (void)mapBlockFromAdt(XR_USBH_BLK_COMBOPHY_APB, "/arm-io/usb-combophy-apb", 0x1000u);
        gUsbHost.mmioReady = okDwc && okSctrl && okTca;
    }
    if (!gUsbHost.mmioReady) {
        return false;
    }

    uint32_t clk0 = mmioRd32(gUsbHost.hss1CrgBase + XR_USBH_HSS1_CLKGT0_RO);
    uint32_t rst0 = mmioRd32(gUsbHost.hss1CrgBase + XR_USBH_HSS1_RST0_RO);
    uint32_t idle = mmioRd32(gUsbHost.lpisActrlBase + XR_USBH_LPIS_BUS_PDOM_IDLE);
    if (!xring_usbhost_is_usb_sctrl_clocked(clk0, rst0, idle)) {
        return false;
    }

    uint32_t ctrlRst = mmioRd32(gUsbHost.bases[XR_USBH_BLK_USB_SCTRL] + XR_USBS_CTRL_RST_N_RO);
    return xring_usbhost_is_dwc3_accessible(clk0, rst0, idle, ctrlRst, dwc3Stage);
}

void probeGpio7SafeLocked()
{
    if (gUsbHost.gpio7Verified || gUsbHost.isQemu || checkQemuMode()) {
        return;
    }
    uint64_t pa = XR_USBH_GPIO7_PA;
    uint64_t sz = 0x80ULL;
    uint64_t adtPa = 0u, adtSz = 0u;
    if (lookupArmIoReg("/arm-io/gpio7", &adtPa, &adtSz) && adtSz >= 0x80ULL) {
        pa = adtPa;
        sz = adtSz;
    }
    /* dw_gpio7 @ 0xEC128200 verified NS 0-trap in XringPcie.cpp; verify VER_ID_CODE before any access */
    if (!mapPhysWindow(pa, sz, &gUsbHost.gpio7Map, &gUsbHost.gpio7Base)) {
        return;
    }
    uint32_t ver = mmioRd32(gUsbHost.gpio7Base + XR_DW_GPIO_VER_ID_OFF);
    if (ver == XR_USBH_DW_GPIO_VER_EXPECTED || ver == XR_USBH_DW_GPIO_VER_214A) {
        gUsbHost.gpio7Verified = true;
    } else {
        gUsbHost.gpio7Map->release();
        gUsbHost.gpio7Map = nullptr;
        gUsbHost.gpio7Base = 0u;
    }
}

void ensureNonI2c6BusesMappedLocked()
{
    if (gUsbHost.isQemu || checkQemuMode()) {
        return;
    }
    if (!gUsbHost.i2c12Ready) {
        gUsbHost.i2c12Ready = gUsbHost.i2c12.initFromAdt("/arm-io/i2c12", XR_USBH_I2C12_PERI_CRG_BIT, "i2c12-ptn3222");
    }
    if (!gUsbHost.i2c13Ready) {
        gUsbHost.i2c13Ready = gUsbHost.i2c13.initFromAdt("/arm-io/i2c13", XR_USBH_I2C13_PERI_CRG_BIT, "i2c13-fsa4480");
    }
}

bool isI2c6OwnedByBattery()
{
    /*
     * XringBatteryFastCharge runs an IOTimerEventSource polling I2C6 (SC6601A @ 0x61 +
     * SC660X @ 0x62) even when fcStageCfg_ == 0. Never touch I2C6 from a second XringI2cBus
     * instance unless XringBattery is absent OR has explicitly paused I2C6 via the arbiter hook.
     */
    if (gUsbHost.i2c6ExclusiveGranted) {
        return false;
    }
    return (&xring_battery_start != nullptr);
}

uint32_t cbMmioRd32(void *ctx, XringUsbHostBlock blk, uint32_t off)
{
    auto *u = static_cast<XringUsbHostContext *>(ctx);
    size_t idx = static_cast<size_t>(blk);
    if (idx >= XR_USBH_BLK_COUNT || u->bases[idx] == 0u || (static_cast<uint64_t>(off) + 4u) > u->sizes[idx]) {
        return 0u;
    }
    return mmioRd32(u->bases[idx] + off);
}

void cbMmioWr32(void *ctx, XringUsbHostBlock blk, uint32_t off, uint32_t val)
{
    auto *u = static_cast<XringUsbHostContext *>(ctx);
    size_t idx = static_cast<size_t>(blk);
    if (idx >= XR_USBH_BLK_COUNT || u->bases[idx] == 0u || (static_cast<uint64_t>(off) + 4u) > u->sizes[idx]) {
        return;
    }
    mmioWr32(u->bases[idx] + off, val);
}

bool cbI2cRd8(void *ctx, XringUsbHostI2cBusId bus, uint8_t addr7, uint8_t reg, uint8_t *out)
{
    auto *u = static_cast<XringUsbHostContext *>(ctx);
    if (bus == XR_USBH_I2C6) {
        if (isI2c6OwnedByBattery() || !u->i2c6Ready) {
            return false;
        }
        return u->i2c6.readReg8(addr7, reg, out);
    }
    if (bus == XR_USBH_I2C12) {
        return u->i2c12Ready ? u->i2c12.readReg8(addr7, reg, out) : false;
    }
    if (bus == XR_USBH_I2C13) {
        return u->i2c13Ready ? u->i2c13.readReg8(addr7, reg, out) : false;
    }
    return false;
}

bool cbI2cWr8(void *ctx, XringUsbHostI2cBusId bus, uint8_t addr7, uint8_t reg, uint8_t val)
{
    auto *u = static_cast<XringUsbHostContext *>(ctx);
    /* HARD SAFETY GUARD: NEVER write SC6601A @ 0x61 (FastCharge-owned!) */
    if (bus == XR_USBH_I2C6 && addr7 == XR_SC6601A_CHG_ADDR7) {
        return false;
    }
    if (bus == XR_USBH_I2C6) {
        if (isI2c6OwnedByBattery() || !u->i2c6Ready) {
            return false;
        }
        return u->i2c6.writeReg8(addr7, reg, val);
    }
    if (bus == XR_USBH_I2C12) {
        return u->i2c12Ready ? u->i2c12.writeReg8(addr7, reg, val) : false;
    }
    return false;
}

bool cbGpioRdBankBit(void *ctx, uint8_t bank, uint8_t bit, bool *outHigh)
{
    auto *u = static_cast<XringUsbHostContext *>(ctx);
    if (outHigh == nullptr || bit >= 32u) {
        return false;
    }
    if (bank < 7u) {
        uint32_t val = 0u;
        if (!xring_gpio_read_bank_bit(bank, bit, &val)) {
            return false;
        }
        *outHigh = (val != 0u);
        return true;
    }
    if (bank == 7u && bit < 20u && u->gpio7Verified && u->gpio7Base != 0u) {
        uint32_t ext = mmioRd32(u->gpio7Base + XR_DW_GPIO_EXT_PORTA_OFF);
        *outHigh = ((ext >> bit) & 1u) != 0u;
        return true;
    }
    return false;
}

bool cbGpioSetBankBit(void *ctx, uint8_t bank, uint8_t bit, bool high)
{
    auto *u = static_cast<XringUsbHostContext *>(ctx);
    /* HARD SAFETY GUARD: NEVER write vbusp-gpio (dw_gpio6[29], FastCharge-owned!) */
    if (bank == XR_USBH_GPIO_VBUSP_ISO_BANK && bit == XR_USBH_GPIO_VBUSP_ISO_BIT) {
        return false;
    }
    if (bank < 7u && bit < 32u) {
        return xring_gpio_set_bank_bit_output(bank, bit, high);
    }
    if (bank == 7u && bit < 20u && u->gpio7Verified && u->gpio7Base != 0u) {
        /*
         * XRING O1 custom DW APB GPIO output data uses hiword-masked DR0 (+0x08, bits 0..15)
         * and DR1 (+0x0C, bits 16..31) — NEVER +0x00! Write DR before DDR for glitch-free output.
         */
        uint32_t drOff = 0u, drVal = 0u;
        if (!xring_usbhost_encode_dw_gpio_dr(bit, high, &drOff, &drVal)) {
            return false;
        }
        mmioWr32(u->gpio7Base + drOff, drVal);
        uint32_t mask = (1u << bit);
        uint32_t ddr = mmioRd32(u->gpio7Base + XR_DW_GPIO_DDR_OFF);
        if ((ddr & mask) == 0u) {
            mmioWr32(u->gpio7Base + XR_DW_GPIO_DDR_OFF, ddr | mask);
        }
        return true;
    }
    return false;
}

void cbDelayUs(void *ctx, uint32_t us)
{
    (void)ctx;
    if (us > 0u) {
        IODelay(us);
    }
}

void cbDmaSyncDev(void *ctx, void *va, size_t len)
{
    (void)ctx;
    dmaCleanInvalidateRange(va, len);
}

void cbDmaSyncCpu(void *ctx, void *va, size_t len)
{
    (void)ctx;
    dmaCleanInvalidateRange(va, len);
}

XringUsbHostOps makeKernelOps()
{
    XringUsbHostOps ops = {};
    ops.ctx = &gUsbHost;
    ops.mmio_read32 = cbMmioRd32;
    ops.mmio_write32 = cbMmioWr32;
    ops.i2c_read8 = cbI2cRd8;
    ops.i2c_write8 = cbI2cWr8;
    ops.gpio_read_bank_bit = cbGpioRdBankBit;
    ops.gpio_set_bank_bit_output = cbGpioSetBankBit;
    ops.delay_us = cbDelayUs;
    ops.dma_sync_for_device = cbDmaSyncDev;
    ops.dma_sync_for_cpu = cbDmaSyncCpu;
    return ops;
}

bool allocDmaBuf(XringUsbHostDmaBuf *b, size_t bytes, uint64_t physMask)
{
    if (bytes == 0u) {
        return false;
    }
    if (b->desc != nullptr && b->len >= bytes) {
        return true;
    }
    if (b->desc != nullptr) {
        b->desc->complete();
        b->desc->release();
        b->desc = nullptr;
        b->va = nullptr;
        b->pa = 0u;
        b->len = 0u;
    }
    IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) |
        static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
        static_cast<IOOptionBits>(kIOMapWriteCombineCache),
        bytes,
        physMask);
    if (d == nullptr || d->prepare() != kIOReturnSuccess) {
        if (d != nullptr) {
            d->release();
        }
        return false;
    }
    void *va = d->getBytesNoCopy();
    IOByteCount segLen = 0u;
    uint64_t pa = d->getPhysicalSegment(0u, &segLen);
    uint64_t reqAlignMask = (physMask == kDmaMask4KAligned) ? XR_XHCI_PAGE_ALIGN_MASK : 63ULL;
    if (va == nullptr || segLen < bytes || (pa & reqAlignMask) != 0ULL) {
        d->complete();
        d->release();
        return false;
    }
    xring_usbhost_memzero(va, bytes);
    dmaCleanInvalidateRange(va, bytes);
    b->desc = d;
    b->va = va;
    b->pa = pa;
    b->len = bytes;
    return true;
}

void freeDmaBuf(XringUsbHostDmaBuf *b)
{
    if (b->desc != nullptr) {
        b->desc->complete();
        b->desc->release();
        b->desc = nullptr;
        b->va = nullptr;
        b->pa = 0u;
        b->len = 0u;
    }
}

void freeAllXhciDmaLocked()
{
    freeDmaBuf(&gUsbHost.erstBuf);
    freeDmaBuf(&gUsbHost.evtRingBuf);
    freeDmaBuf(&gUsbHost.cmdRingBuf);
    freeDmaBuf(&gUsbHost.scratchPagesBuf);
    freeDmaBuf(&gUsbHost.scratchArrBuf);
    freeDmaBuf(&gUsbHost.dcbaaBuf);
}

uint32_t readFastChargeActiveStage()
{
    if (&xring_fc_active_stage == nullptr) {
        return 0u;
    }
    return __atomic_load_n(&xring_fc_active_stage, __ATOMIC_ACQUIRE);
}

bool readFastChargeExtPower()
{
    if (&xring_fc_raw_ext_pub == nullptr) {
        return false;
    }
    return __atomic_load_n(&xring_fc_raw_ext_pub, __ATOMIC_ACQUIRE) != 0u;
}

void publishStatsLocked()
{
    uint32_t roleWord = static_cast<uint32_t>(gUsbHost.state.role) |
                        (gUsbHost.state.host_dwc3_active ? (1u << 8) : 0u) |
                        (gUsbHost.state.vbus_boost_active ? (1u << 9) : 0u);
    __atomic_store_n(&xring_usbhost_stats[0], roleWord, __ATOMIC_RELEASE);
    __atomic_store_n(&xring_usbhost_stats[1], gUsbHost.capsValid ? gUsbHost.cachedCaps.caplength_raw : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&xring_usbhost_stats[2], gUsbHost.state.last_deny_mask, __ATOMIC_RELEASE);
    __atomic_store_n(&xring_usbhost_stats[3], static_cast<uint32_t>(gUsbHost.state.last_error), __ATOMIC_RELEASE);
}

__attribute__((noinline))
void collectReadOnlySnapshotLocked(XringUsbHostDiagSnapshot *snap, bool allowI2c6)
{
    xring_usbhost_memzero(snap, sizeof(*snap));
    snap->host_knob = __atomic_load_n(&violin_knob_usb_host, __ATOMIC_ACQUIRE);
    snap->role = gUsbHost.state.role;
    snap->qemu_skipped = gUsbHost.isQemu;
    snap->vbus_boost_active = gUsbHost.state.vbus_boost_active;
    snap->fc_active_stage = readFastChargeActiveStage();
    snap->selftest_passed = (__atomic_load_n(&xring_usbhost_selftest_ok, __ATOMIC_ACQUIRE) != 0u)
                                ? XR_USBH_SELFTEST_EXPECTED
                                : 0u;

    if (gUsbHost.isQemu || checkQemuMode()) {
        snap->qemu_skipped = true;
        XringVbusInterlockInput in = {};
        in.host_mode_requested = (snap->host_knob != 0u);
        XringVbusInterlockDecision dec = {};
        xring_usbhost_eval_vbus_interlock(&in, &dec);
        snap->deny_mask = dec.deny_mask;
        return;
    }

    ensureNonI2c6BusesMappedLocked();
    probeGpio7SafeLocked();
    XringUsbHostOps ops = makeKernelOps();

    /* 1. Strictly read-only xHCI capability & DWC3 mode decode (clock/reset/stage gated!) */
    if (checkDwc3ClockedAndMappedLocked()) {
        if (xring_usbhost_xhci_decode_caps(&ops, &snap->xhci_caps) == XR_USBH_OK) {
            snap->xhci_ok = true;
            gUsbHost.cachedCaps = snap->xhci_caps;
            gUsbHost.capsValid = true;
            snap->portsc_u2 = cbMmioRd32(&gUsbHost, XR_USBH_BLK_DWC3,
                                         snap->xhci_caps.caplength + XR_XHCI_OP_PORTSC_BASE);
            if (snap->xhci_caps.max_ports >= 2u) {
                snap->portsc_u3 = cbMmioRd32(&gUsbHost, XR_USBH_BLK_DWC3,
                                             snap->xhci_caps.caplength + XR_XHCI_OP_PORTSC_BASE + 0x10u);
            }
        }
        snap->dwc3_gctl = cbMmioRd32(&gUsbHost, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GCTL);
    }

    /* 2. Read-only GPIO states (dw_gpio6[27/29] + dw_gpio7[14]) */
    (void)cbGpioRdBankBit(&gUsbHost, XR_USBH_GPIO_OTG_BOOST_EN_BANK, XR_USBH_GPIO_OTG_BOOST_EN_BIT, &snap->otg_boost_en_gpio);
    (void)cbGpioRdBankBit(&gUsbHost, XR_USBH_GPIO_OTG_EN_BANK, XR_USBH_GPIO_OTG_EN_BIT, &snap->otg_en_gpio);
    (void)cbGpioRdBankBit(&gUsbHost, XR_USBH_GPIO_VBUSP_ISO_BANK, XR_USBH_GPIO_VBUSP_ISO_BIT, &snap->vbusp_iso_gpio);

    /* 3. Read-only non-I2C6 probes (PTN3222 @ I2C12, FSA4480 @ I2C13) */
    XringUsbHostState tmpSt = gUsbHost.state;
    if (xring_usbhost_ptn3222_probe(&ops, &tmpSt) == XR_USBH_OK) {
        snap->ptn_ok = true;
        snap->ptn_chip_id = tmpSt.ptn_chip_id;
        snap->ptn_rev_id = tmpSt.ptn_rev_id;
        snap->ptn_mode = tmpSt.ptn_mode;
    }

    uint8_t fsaSt0 = 0u;
    if (xring_usbhost_fsa4480_probe_ro(&ops, &snap->fsa_dev_id, &snap->fsa_sw_sel, &fsaSt0) == XR_USBH_OK) {
        snap->fsa_ok = true;
    }

    /*
     * 4. I2C6 (SC660X @ 0x62 + HL7603 @ 0x77): ZERO access when passive (usb.host == 0)
     * or while XringBatteryFastCharge owns I2C6, preventing any TOCTOU collision with busChg_.
     */
    if (!allowI2c6 || snap->host_knob == 0u || isI2c6OwnedByBattery()) {
        snap->i2c6_fc_owned = true;
    } else {
        if (!gUsbHost.i2c6Ready) {
            gUsbHost.i2c6Ready = gUsbHost.i2c6.initFromAdt("/arm-io/i2c6", XR_USBH_I2C6_PERI_CRG_BIT, "i2c6-usbhost");
        }
        if (gUsbHost.i2c6Ready) {
            if (xring_usbhost_tcpc_probe_ro(&ops, &snap->tcpc) == XR_USBH_OK) {
                snap->tcpc_ok = true;
            }
            uint8_t hl1 = 0u;
            if (xring_usbhost_hl7603_probe_ro(&ops, &snap->hl7603_reg0, &hl1) == XR_USBH_OK) {
                snap->hl7603_ok = true;
            }
        }
    }

    /* 5. Evaluate 8-condition safety interlock (pure computation, zero writes!) */
    bool fcEarlyRace = (gUsbHost.fcBootStage != 0u) && (snap->fc_active_stage == 0u) &&
                       (!snap->tcpc_ok || snap->tcpc.vbus_present || snap->tcpc.cc_has_rp);
    XringVbusInterlockInput in = {};
    in.host_mode_requested = (snap->host_knob != 0u);
    in.tcpc_probed_ok = snap->tcpc_ok;
    in.vbus_external_present = snap->tcpc_ok ? snap->tcpc.vbus_present : true;
    in.cc_has_rp = snap->tcpc_ok ? snap->tcpc.cc_has_rp : true;
    in.cc_has_rd = snap->tcpc_ok ? snap->tcpc.cc_has_rd : false;
    in.fastcharge_active = (snap->fc_active_stage != 0u) || readFastChargeExtPower() ||
                           fcEarlyRace || snap->i2c6_fc_owned;
    in.vbusp_isolated = snap->vbusp_iso_gpio;
    in.fault_latched = gUsbHost.state.vbus_fault_latched || (snap->tcpc_ok && snap->tcpc.fault_active);
    in.vbus_boost_active = gUsbHost.state.vbus_boost_active;

    XringVbusInterlockDecision dec = {};
    xring_usbhost_eval_vbus_interlock(&in, &dec);
    snap->deny_mask = dec.deny_mask;
    gUsbHost.state.last_deny_mask = dec.deny_mask;
    publishStatsLocked();
}

void ensureBootInited()
{
    uint32_t st = __atomic_load_n(&sBootInitState, __ATOMIC_ACQUIRE);
    if (st == 2u) {
        return;
    }
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&sBootInitState, &expected, 1u,
                                     false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        /* Another CPU is initializing; wait boundedly until state reaches 2 */
        for (uint32_t i = 0u; i < 10000u; i++) {
            if (__atomic_load_n(&sBootInitState, __ATOMIC_ACQUIRE) == 2u) {
                return;
            }
            IODelay(10u);
        }
        return;
    }

    (void)ensureStateLock();
    gUsbHost.state.role = XR_USBH_ROLE_DEVICE_SAFE;
    gUsbHost.state.last_deny_mask = XR_USBH_DENY_DISABLED;
    gUsbHost.state.last_error = XR_USBH_OK;
    (void)PE_parse_boot_argn("xring-fc-stage", &gUsbHost.fcBootStage, sizeof(gUsbHost.fcBootStage));

    /* Run deterministic pure-C11 selftest if not already run by plugin boot hook */
    if (__atomic_load_n(&xring_usbhost_selftest_ok, __ATOMIC_ACQUIRE) == 0u) {
        uint32_t passed = 0u;
        int src = xring_usbhost_selftest(&passed);
        kprintf("[XRING_USBHOST] selftest=%s(%u/%u,rc=%d)\n",
                (src == 0 && passed == XR_USBH_SELFTEST_EXPECTED) ? "PASS" : "FAIL",
                passed, XR_USBH_SELFTEST_EXPECTED, src);
    }

    /* QEMU bypass FIRST — ZERO hardware MMIO/I2C/GPIO under QEMU! */
    gUsbHost.isQemu = checkQemuMode();
    if (gUsbHost.isQemu) {
        publishStatsLocked();
        __atomic_store_n(&sBootInitState, 2u, __ATOMIC_RELEASE);
        kprintf("[XRING_USBHOST] qemu_skip=1 usb.host=0 (passive)\n");
        return;
    }

    /*
     * Live O81A: STRICTLY ZERO-MMIO AT BOOT when usb.host == 0!
     * xring_usbhost_boot_init() runs at the top of xring_dwc3_boot_init(), BEFORE
     * xring_dwc3_bring_up() enables HSS1_CRG clocks / deasserts USB_SCTRL resets.
     * Reading unclocked DWC3 here causes an immediate AXI SError; all MMIO mapping
     * and clock/reset verification is deferred lazily to diag.usbhost / usb.host=1.
     */
    publishStatsLocked();
    __atomic_store_n(&sBootInitState, 2u, __ATOMIC_RELEASE);
    kprintf("[XRING_USBHOST] init passive usb.host=0 mmio=0 (zero-mmio boot; device+fastcharge intact)\n");
}

void releaseBatteryI2c6ArbitrationUnlocked(bool *pausedFlag)
{
    if (*pausedFlag) {
        (void)xring_battery_pause_i2c6_for_usbhost(false);
        *pausedFlag = false;
    }
}

} // namespace

extern "C" __attribute__((noinline)) int xring_usbhost_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;
    int rc = xring_usbhost_core_selftest(&passed);
    if (passed_out != nullptr) {
        *passed_out = passed;
    }
    __atomic_store_n(&xring_usbhost_selftest_ok,
                     (rc == 0 && passed == XR_USBH_SELFTEST_EXPECTED) ? 1u : 0u,
                     __ATOMIC_RELEASE);
    return rc;
}

extern "C" int xring_usbhost_boot_init(void)
{
    ensureBootInited();
    return 0;
}

extern "C" __attribute__((noinline)) size_t xring_usbhost_format_diag(char *out, size_t cap)
{
    ensureBootInited();
    XringUsbHostDiagSnapshot snap;
    IOLock *lk = ensureStateLock();
    if (lk != nullptr) {
        IOLockLock(lk);
    }
    /* Passive diag NEVER touches I2C6 when FastCharge owns it -> zero busChg_ race! */
    collectReadOnlySnapshotLocked(&snap, gUsbHost.i2c6ExclusiveGranted);
    if (lk != nullptr) {
        IOLockUnlock(lk);
    }
    return xring_usbhost_format_diag_snapshot(&snap, out, cap);
}

extern "C" __attribute__((noinline)) int xring_usbhost_apply_runtime_knob(void)
{
    ensureBootInited();
    uint32_t wantHost = __atomic_load_n(&violin_knob_usb_host, __ATOMIC_ACQUIRE);

    /* Acquire/release optional I2C6 battery pause hook strictly OUTSIDE stateLock */
    bool acquiredI2c6Pause = false;
    bool needReleasePause = false;
    if (wantHost != 0u && !gUsbHost.isQemu && !checkQemuMode() &&
        readFastChargeActiveStage() == 0u && !readFastChargeExtPower()) {
        acquiredI2c6Pause = xring_battery_pause_i2c6_for_usbhost(true);
    }

    IOLock *lk = ensureStateLock();
    if (lk != nullptr) {
        IOLockLock(lk);
    }

    int ret = 0;

    if (gUsbHost.isQemu || checkQemuMode()) {
        gUsbHost.state.role = (wantHost != 0u) ? XR_USBH_ROLE_HOST_DRP_WAIT : XR_USBH_ROLE_DEVICE_SAFE;
        gUsbHost.state.last_deny_mask = (wantHost != 0u) ? XR_USBH_DENY_NO_TCPC : XR_USBH_DENY_DISABLED;
        publishStatsLocked();
        goto out_unlock;
    }

    {
        XringUsbHostOps ops = makeKernelOps();

        /* Knob == 0: safely cut OTG 5V boost and revert back to Device/Sink mode (zero MMIO if inactive!) */
        if (wantHost == 0u) {
            if (gUsbHost.state.host_dwc3_active || gUsbHost.state.vbus_boost_active) {
                if (checkDwc3ClockedAndMappedLocked()) {
                    (void)xring_usbhost_revert_to_device(&ops, &gUsbHost.state);
                } else {
                    (void)xring_usbhost_vbus_cut_emergency(&ops, &gUsbHost.state);
                    gUsbHost.state.host_dwc3_active = false;
                }
                freeAllXhciDmaLocked();
                kprintf("[XRING_USBHOST] reverted to device/sink safe mode\n");
            }
            if (gUsbHost.i2c6ExclusiveGranted) {
                gUsbHost.i2c6ExclusiveGranted = false;
                needReleasePause = true;
            }
            gUsbHost.state.role = XR_USBH_ROLE_DEVICE_SAFE;
            gUsbHost.state.last_deny_mask = XR_USBH_DENY_DISABLED;
            gUsbHost.state.last_error = XR_USBH_OK;
            publishStatsLocked();
            goto out_unlock;
        }

        /* Knob == 1: verify DWC3 clocks/resets/bring-up stage BEFORE touching USB MMIO! */
        if (!checkDwc3ClockedAndMappedLocked()) {
            if (acquiredI2c6Pause) {
                needReleasePause = true;
            }
            gUsbHost.state.last_error = XR_USBH_ERR_IO;
            publishStatsLocked();
            ret = -1;
            goto out_unlock;
        }

        if (acquiredI2c6Pause) {
            gUsbHost.i2c6ExclusiveGranted = true;
        }

        /* Knob == 1: STRICT safety interlock check BEFORE touching DWC3/PTN3222/TCPC/VBUS! */
        XringUsbHostDiagSnapshot snap;
        collectReadOnlySnapshotLocked(&snap, true);

        uint32_t hardBlockMask = XR_USBH_DENY_NO_TCPC | XR_USBH_DENY_EXT_VBUS |
                                 XR_USBH_DENY_RP_ATTACHED | XR_USBH_DENY_FASTCHARGE_ACTIVE |
                                 XR_USBH_DENY_HV_ISOLATED | XR_USBH_DENY_FAULT_LATCHED;
        if ((snap.deny_mask & hardBlockMask) != 0u) {
            gUsbHost.state.last_deny_mask = snap.deny_mask;
            gUsbHost.state.last_error = XR_USBH_ERR_INTERLOCK;
            gUsbHost.state.role = ((snap.deny_mask & XR_USBH_DENY_FAULT_LATCHED) != 0u)
                                      ? XR_USBH_ROLE_FAULT_LOCKOUT
                                      : XR_USBH_ROLE_DEVICE_SAFE;
            if (acquiredI2c6Pause) {
                gUsbHost.i2c6ExclusiveGranted = false;
                needReleasePause = true;
            }
            publishStatsLocked();
            kprintf("[XRING_USBHOST] host_denied deny=0x%02x (device+fastcharge protected)\n", snap.deny_mask);
            ret = -1;
            goto out_unlock;
        }

        /* Decode xHCI caps first to size multi-scratchpad 4 KiB pages (O81A HCSPARAMS2 -> 2) */
        XringXhciCaps caps = {};
        XringUsbHostStatus rc = xring_usbhost_xhci_decode_caps(&ops, &caps);
        if (rc != XR_USBH_OK || caps.max_scratchpads > kMaxScratchpadsSupported) {
            gUsbHost.state.last_error = (rc != XR_USBH_OK) ? rc : XR_USBH_ERR_DMA_ALIGN;
            if (acquiredI2c6Pause) {
                gUsbHost.i2c6ExclusiveGranted = false;
                needReleasePause = true;
            }
            publishStatsLocked();
            ret = -1;
            goto out_unlock;
        }

        uint32_t spCount = caps.max_scratchpads;
        size_t spPagesBytes = (spCount > 0u) ? (static_cast<size_t>(spCount) * kXhciDmaPageBytes) : kXhciDmaPageBytes;
        size_t spArrBytes = kXhciDmaPageBytes;

        /* Allocate 64B-aligned rings/DCBAA + 4KiB-aligned scratchpad pages (xHCI §6.6) */
        if (!allocDmaBuf(&gUsbHost.dcbaaBuf, kXhciDmaPageBytes, kDmaMask64Aligned) ||
            !allocDmaBuf(&gUsbHost.scratchArrBuf, spArrBytes, kDmaMask64Aligned) ||
            !allocDmaBuf(&gUsbHost.scratchPagesBuf, spPagesBytes, kDmaMask4KAligned) ||
            !allocDmaBuf(&gUsbHost.cmdRingBuf, kXhciDmaPageBytes, kDmaMask64Aligned) ||
            !allocDmaBuf(&gUsbHost.evtRingBuf, kXhciDmaPageBytes, kDmaMask64Aligned) ||
            !allocDmaBuf(&gUsbHost.erstBuf, kXhciDmaPageBytes, kDmaMask64Aligned)) {
            freeAllXhciDmaLocked();
            if (acquiredI2c6Pause) {
                gUsbHost.i2c6ExclusiveGranted = false;
                needReleasePause = true;
            }
            gUsbHost.state.last_error = XR_USBH_ERR_DMA_ALIGN;
            publishStatsLocked();
            ret = -1;
            goto out_unlock;
        }

        /* Quiesce Device-mode driver cleanly if present */
        if (&xring_dwc3_quiesce_device != nullptr) {
            (void)xring_dwc3_quiesce_device();
        }

        rc = xring_usbhost_switch_to_host(&ops, snap.tcpc.polarity, &gUsbHost.state);
        if (rc != XR_USBH_OK) {
            (void)xring_usbhost_revert_to_device(&ops, &gUsbHost.state);
            freeAllXhciDmaLocked();
            if (acquiredI2c6Pause) {
                gUsbHost.i2c6ExclusiveGranted = false;
                needReleasePause = true;
            }
            publishStatsLocked();
            ret = static_cast<int>(rc);
            goto out_unlock;
        }

        XringXhciDmaConfig dma = {};
        dma.dcbaa_va = static_cast<uint64_t *>(gUsbHost.dcbaaBuf.va);
        dma.dcbaa_pa = gUsbHost.dcbaaBuf.pa;
        dma.dcbaa_entries = 256u;
        dma.scratchpad_array_va = static_cast<uint64_t *>(gUsbHost.scratchArrBuf.va);
        dma.scratchpad_array_pa = gUsbHost.scratchArrBuf.pa;
        dma.scratchpad_array_entries = static_cast<uint32_t>(spArrBytes / sizeof(uint64_t));
        dma.scratchpad_bufs_va = gUsbHost.scratchPagesBuf.va;
        dma.scratchpad_bufs_pa = gUsbHost.scratchPagesBuf.pa;
        dma.scratchpad_count = spCount;
        dma.scratchpad_page_size = kXhciDmaPageBytes;
        dma.cmd_ring_va = static_cast<XringXhciTrb *>(gUsbHost.cmdRingBuf.va);
        dma.cmd_ring_pa = gUsbHost.cmdRingBuf.pa;
        dma.cmd_ring_trbs = kXhciRingTrbs;
        dma.evt_ring_va = static_cast<XringXhciTrb *>(gUsbHost.evtRingBuf.va);
        dma.evt_ring_pa = gUsbHost.evtRingBuf.pa;
        dma.evt_ring_trbs = kXhciRingTrbs;
        dma.erst_va = static_cast<XringXhciErstEntry *>(gUsbHost.erstBuf.va);
        dma.erst_pa = gUsbHost.erstBuf.pa;

        rc = xring_usbhost_xhci_init(&ops, &dma, &gUsbHost.xhci);
        if (rc != XR_USBH_OK) {
            (void)xring_usbhost_revert_to_device(&ops, &gUsbHost.state);
            freeAllXhciDmaLocked();
            if (acquiredI2c6Pause) {
                gUsbHost.i2c6ExclusiveGranted = false;
                needReleasePause = true;
            }
            gUsbHost.state.last_error = rc;
            publishStatsLocked();
            ret = static_cast<int>(rc);
            goto out_unlock;
        }

        /* Build fresh interlock input for DRP / VBUS boost evaluation */
        bool fcEarlyRace = (gUsbHost.fcBootStage != 0u) && (snap.fc_active_stage == 0u) &&
                           (!snap.tcpc_ok || snap.tcpc.vbus_present || snap.tcpc.cc_has_rp);
        XringVbusInterlockInput vin = {};
        vin.host_mode_requested = true;
        vin.tcpc_probed_ok = snap.tcpc_ok;
        vin.vbus_external_present = snap.tcpc.vbus_present;
        vin.cc_has_rp = snap.tcpc.cc_has_rp;
        vin.cc_has_rd = snap.tcpc.cc_has_rd;
        vin.fastcharge_active = (snap.fc_active_stage != 0u) || readFastChargeExtPower() ||
                                fcEarlyRace || snap.i2c6_fc_owned;
        vin.vbusp_isolated = snap.vbusp_iso_gpio;
        vin.fault_latched = gUsbHost.state.vbus_fault_latched || snap.tcpc.fault_active;
        vin.vbus_boost_active = gUsbHost.state.vbus_boost_active;

        if (!vin.cc_has_rd) {
            (void)xring_usbhost_tcpc_enter_drp(&ops, &vin, &gUsbHost.state);
        } else {
            (void)xring_usbhost_vbus_step(&ops, &vin, &gUsbHost.state);
        }

        publishStatsLocked();
        kprintf("[XRING_USBHOST] xhci active ver=0x%04x slots=%u ports=%u sp=%u boost=%u deny=0x%02x\n",
                gUsbHost.xhci.caps.hciversion,
                gUsbHost.xhci.caps.max_slots,
                gUsbHost.xhci.caps.max_ports,
                gUsbHost.xhci.caps.max_scratchpads,
                gUsbHost.state.vbus_boost_active ? 1u : 0u,
                gUsbHost.state.last_deny_mask);
    }

out_unlock:
    if (lk != nullptr) {
        IOLockUnlock(lk);
    }
    if (needReleasePause) {
        releaseBatteryI2c6ArbitrationUnlocked(&needReleasePause);
    }
    return ret;
}

extern "C" uint32_t xring_usbhost_get_mode(void)
{
    ensureBootInited();
    return static_cast<uint32_t>(__atomic_load_n(&gUsbHost.state.role, __ATOMIC_ACQUIRE));
}

extern "C" int xring_usbhost_prepare_reboot(void)
{
    __atomic_store_n(&violin_knob_usb_host, 0u, __ATOMIC_RELEASE);
    ensureBootInited();
    if (gUsbHost.isQemu || checkQemuMode() || !gUsbHost.mmioReady) {
        return 0;
    }
    bool needReleasePause = false;
    IOLock *lk = ensureStateLock();
    if (lk != nullptr) {
        IOLockLock(lk);
    }
    if (gUsbHost.state.host_dwc3_active || gUsbHost.state.vbus_boost_active) {
        XringUsbHostOps ops = makeKernelOps();
        (void)xring_usbhost_revert_to_device(&ops, &gUsbHost.state);
        freeAllXhciDmaLocked();
        publishStatsLocked();
    }
    if (gUsbHost.i2c6ExclusiveGranted) {
        gUsbHost.i2c6ExclusiveGranted = false;
        needReleasePause = true;
    }
    if (lk != nullptr) {
        IOLockUnlock(lk);
    }
    if (needReleasePause) {
        releaseBatteryI2c6ArbitrationUnlocked(&needReleasePause);
    }
    return 0;
}
