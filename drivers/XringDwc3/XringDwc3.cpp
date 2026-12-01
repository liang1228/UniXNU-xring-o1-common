// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringDwc3 — XRING O1 Synopsys DWC_usb31 v2.00a USB2-HS Device Mode Driver
 *
 * Implements ADT-driven MMIO discovery, 6-gate HSS1_CRG/LPIS_ACTRL/PTN3222/USB_SCTRL/DWC3
 * bring-up, and explicit non-coherent DMA Event Buffer management (Write-Combine mapping +
 * explicit DC CIVAC) because XRING O1 USB has neither an SMMU nor dma-coherent.
 */

#include "XringDwc3.h"
#include "XringDwc3Core.h"
#include "XringUsbComboFirmware.h"
#include "XringGpio.h"
#include "XringI2c.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSharedPtr.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>

extern "C" void kprintf(const char *fmt, ...);

volatile uint32_t xring_dwc3_stats[4] = {0u, 0u, 0u, 0u};

namespace {

constexpr uint32_t kEventBufBytes = 4096u;
constexpr uint64_t kDmaMask64Aligned = 0x0000000FFFFFFFC0ULL;

struct XringDwc3Context {
    IOMemoryMap *maps[XR_USB_BLK_COUNT] = {};
    uintptr_t bases[XR_USB_BLK_COUNT] = {};
    uint64_t pas[XR_USB_BLK_COUNT] = {};
    uint64_t sizes[XR_USB_BLK_COUNT] = {};

    XringI2cBus i2c12;
    IOBufferMemoryDescriptor *evntDesc = nullptr;
    uint64_t evntPa = 0u;
    void *evntVa = nullptr;

    XringDwc3State state = {};
    bool initialized = false;
    bool ready = false;
};

static XringDwc3Context gUsb;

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

inline void cleanInvalidateDmaRange(const void *va, size_t len)
{
    uintptr_t p = reinterpret_cast<uintptr_t>(va) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = reinterpret_cast<uintptr_t>(va) + len;
    __asm__ volatile("dsb sy" ::: "memory");
    for (; p < end; p += 64u) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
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

bool mapBlockFromAdt(XringUsbBlock blk, const char *adtPath, uint64_t minSize)
{
    uint64_t pa = 0u, sz = 0u;
    if (!lookupArmIoReg(adtPath, &pa, &sz) || sz < minSize) {
        return false;
    }
    uint64_t pagePa = pa & ~0xFFFULL;
    uint64_t pageOff = pa - pagePa;
    uint64_t mapSz = ((pageOff + sz) + 0xFFFULL) & ~0xFFFULL;

    OSSharedPtr<IOMemoryDescriptor> desc(
        IOMemoryDescriptor::withPhysicalAddress(pagePa, mapSz, kIODirectionInOut), OSNoRetain);
    if (!desc) {
        return false;
    }
    IOMemoryMap *map = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
    if (map == nullptr) {
        return false;
    }

    size_t idx = static_cast<size_t>(blk);
    gUsb.maps[idx] = map;
    gUsb.bases[idx] = static_cast<uintptr_t>(map->getVirtualAddress()) + static_cast<uintptr_t>(pageOff);
    gUsb.pas[idx] = pa;
    gUsb.sizes[idx] = sz;
    return true;
}

uint32_t cbMmioRead32(void *ctx, XringUsbBlock blk, uint32_t off)
{
    auto *u = static_cast<XringDwc3Context *>(ctx);
    size_t idx = static_cast<size_t>(blk);
    if (idx >= XR_USB_BLK_COUNT || u->bases[idx] == 0u || (static_cast<uint64_t>(off) + 4u) > u->sizes[idx]) {
        return 0u;
    }
    return mmioRd32(u->bases[idx] + off);
}

void cbMmioWrite32(void *ctx, XringUsbBlock blk, uint32_t off, uint32_t val)
{
    auto *u = static_cast<XringDwc3Context *>(ctx);
    size_t idx = static_cast<size_t>(blk);
    if (idx >= XR_USB_BLK_COUNT || u->bases[idx] == 0u || (static_cast<uint64_t>(off) + 4u) > u->sizes[idx]) {
        return;
    }
    mmioWr32(u->bases[idx] + off, val);
}

void cbDelayUs(void *ctx, uint32_t us)
{
    (void)ctx;
    if (us > 0u) {
        IODelay(us);
    }
}

bool cbGpioSetOutput(void *ctx, uint32_t gpio, bool high)
{
    (void)ctx;
    return xring_gpio_set_output(gpio, high);
}

bool cbI2cRead8(void *ctx, uint8_t addr7, uint8_t reg, uint8_t *outVal)
{
    auto *u = static_cast<XringDwc3Context *>(ctx);
    if (!u->i2c12.isReady()) {
        return false;
    }
    return u->i2c12.readReg8(addr7, reg, outVal);
}

bool cbI2cWrite8(void *ctx, uint8_t addr7, uint8_t reg, uint8_t val)
{
    auto *u = static_cast<XringDwc3Context *>(ctx);
    if (!u->i2c12.isReady()) {
        return false;
    }
    return u->i2c12.writeReg8(addr7, reg, val);
}

XringDwc3Ops makeKernelOps()
{
    XringDwc3Ops ops = {};
    ops.ctx = &gUsb;
    ops.mmio_read32 = cbMmioRead32;
    ops.mmio_write32 = cbMmioWrite32;
    ops.delay_us = cbDelayUs;
    ops.gpio_set_output = cbGpioSetOutput;
    ops.i2c_read8 = cbI2cRead8;
    ops.i2c_write8 = cbI2cWrite8;
    return ops;
}

void publishStats()
{
    xring_dwc3_stats[0] = gUsb.state.stage;
    xring_dwc3_stats[1] = gUsb.state.dwc3_ver_number;
    xring_dwc3_stats[2] = gUsb.state.ptn_chip_id;
    xring_dwc3_stats[3] = static_cast<uint32_t>(gUsb.state.last_error);
}

void releaseResources()
{
    if (gUsb.evntDesc != nullptr) {
        gUsb.evntDesc->complete();
        gUsb.evntDesc->release();
        gUsb.evntDesc = nullptr;
        gUsb.evntPa = 0u;
        gUsb.evntVa = nullptr;
    }
    for (size_t i = 0; i < XR_USB_BLK_COUNT; i++) {
        if (gUsb.maps[i] != nullptr) {
            gUsb.maps[i]->release();
            gUsb.maps[i] = nullptr;
            gUsb.bases[i] = 0u;
            gUsb.pas[i] = 0u;
            gUsb.sizes[i] = 0u;
        }
    }
}

} // namespace

extern "C" bool xring_dwc3_boot_init(void)
{
    if (gUsb.initialized) {
        return gUsb.ready;
    }
    gUsb.initialized = true;

    uint32_t enableArg = 0u;
    if (!PE_parse_boot_argn("xring-dwc3", &enableArg, sizeof(enableArg)) || enableArg == 0u) {
        kprintf("[XRING_DWC3] disabled (pass xring-dwc3=1 to enable USB2-HS Device bring-up)\n");
        return false;
    }

    uint32_t runArg = 0u;
    (void)PE_parse_boot_argn("xring-dwc3-run", &runArg, sizeof(runArg));

    if (!mapBlockFromAdt(XR_USB_BLK_HSS1_CRG, "/arm-io/hss1-crg", 0x40u) ||
        !mapBlockFromAdt(XR_USB_BLK_LPIS_ACTRL, "/arm-io/lpis-actrl", 0x500u) ||
        !mapBlockFromAdt(XR_USB_BLK_USB_SCTRL, "/arm-io/usb-sctrl", 0x300u) ||
        !mapBlockFromAdt(XR_USB_BLK_DWC3, "/arm-io/dwc3", 0xD000u) ||
        !mapBlockFromAdt(XR_USB_BLK_COMBOPHY_APB, "/arm-io/usb-combophy-apb", XR_USB_COMBOPHY_APB_SIZE) ||
        !mapBlockFromAdt(XR_USB_BLK_COMBOPHY_TCA, "/arm-io/usb-combophy-tca", XR_USB_TCA_TIMEOUT_REG + 4u)) {
        kprintf("[XRING_DWC3] skipped (missing USB register window in ADT)\n");
        releaseResources();
        return false;
    }

    /* Ensure GPIO banks & I2C12 (PTN3222 @ 0x4F) are ready before bring-up */
    (void)xring_gpio_probe_all();
    bool hasPtnPath = gUsb.i2c12.initFromAdt("/arm-io/i2c12", XR_USB_I2C12_PERI_CRG_BIT, "i2c12-ptn3222");

    /* Allocate 4 KiB 64B-aligned non-coherent Event Buffer (XRING O1 USB has no SMMU/dma-coherent) */
    gUsb.evntDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) |
        static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
        static_cast<IOOptionBits>(kIOMapWriteCombineCache),
        kEventBufBytes,
        kDmaMask64Aligned);
    if (gUsb.evntDesc == nullptr || gUsb.evntDesc->prepare() != kIOReturnSuccess) {
        kprintf("[XRING_DWC3] failed to allocate non-coherent Event Buffer (%u B)\n", kEventBufBytes);
        releaseResources();
        return false;
    }
    gUsb.evntVa = gUsb.evntDesc->getBytesNoCopy();
    IOByteCount segLen = 0u;
    gUsb.evntPa = gUsb.evntDesc->getPhysicalSegment(0u, &segLen);
    if (gUsb.evntVa == nullptr || segLen < kEventBufBytes ||
        !xring_dwc3_validate_event_buffer(gUsb.evntPa, kEventBufBytes)) {
        kprintf("[XRING_DWC3] invalid Event Buffer segment pa=0x%llx len=%llu\n",
                static_cast<unsigned long long>(gUsb.evntPa),
                static_cast<unsigned long long>(segLen));
        releaseResources();
        return false;
    }
    memset(gUsb.evntVa, 0, kEventBufBytes);
    cleanInvalidateDmaRange(gUsb.evntVa, kEventBufBytes);

    XringDwc3Ops ops = makeKernelOps();
    XringDwc3Config cfg = {};
    cfg.evnt_buf_pa = gUsb.evntPa;
    cfg.evnt_buf_size = kEventBufBytes;
    cfg.combophy_firmware = g_combophy_firmware;
    cfg.combophy_words = sizeof(g_combophy_firmware) / sizeof(g_combophy_firmware[0]);
    cfg.configure_ptn3222 = hasPtnPath;
    cfg.enable_acpu_irq = false; /* Polled bring-up until AppleUSBXDCI GIC SPI 48 bridge */
    cfg.assert_run_stop = (runArg != 0u);

    XringDwc3Status rc = xring_dwc3_bring_up(&ops, &cfg, &gUsb.state);
    publishStats();

    if (rc != XR_DWC3_OK) {
        kprintf("[XRING_DWC3] bring-up failed stage=%u err=%d sctrl=0x%08x ver=0x%08x ptn=0x%06x\n",
                gUsb.state.stage,
                static_cast<int>(rc),
                gUsb.state.sctrl_version,
                gUsb.state.dwc3_ver_number,
                gUsb.state.ptn_chip_id);
        kprintf("[XRING_DWC3_DBG] dbg=0x%x pclk=0x%x gctl=0x%08x u2=0x%08x u3=0x%08x dctl=0x%08x\n",
                gUsb.state.sctrl_debug,
                gUsb.state.sctrl_pclk_ready,
                gUsb.state.dwc3_gctl,
                gUsb.state.dwc3_gusb2phycfg0,
                gUsb.state.dwc3_gusb3pipectl0,
                gUsb.state.dwc3_dctl);
        return false;
    }

    gUsb.ready = true;
    kprintf("[XRING_DWC3] ready stage=%u ver=0x%08x/%08x gsnpsid=0x%08x eps=%u ptn=0x%06x(rev=0x%02x) evnt=0x%llx dsts=0x%08x run=%u\n",
            gUsb.state.stage,
            gUsb.state.dwc3_ver_number,
            gUsb.state.dwc3_ver_type,
            gUsb.state.dwc3_gsnpsid,
            gUsb.state.dwc3_num_eps,
            gUsb.state.ptn_chip_id,
            gUsb.state.ptn_rev_id,
            static_cast<unsigned long long>(gUsb.evntPa),
            gUsb.state.dwc3_dsts,
            runArg != 0u ? 1u : 0u);
    return true;
}

extern "C" bool xring_dwc3_quiesce_device(void)
{
    if (!gUsb.ready) {
        return false;
    }
    XringDwc3Ops ops = makeKernelOps();
    XringDwc3Status rc = xring_dwc3_quiesce(&ops, &gUsb.state);
    publishStats();
    if (rc != XR_DWC3_OK) {
        kprintf("[XRING_DWC3] quiesce failed err=%d dsts=0x%08x\n",
                static_cast<int>(rc), gUsb.state.dwc3_dsts);
        return false;
    }
    kprintf("[XRING_DWC3] quiesced cleanly dsts=0x%08x\n", gUsb.state.dwc3_dsts);
    return true;
}

extern "C" uint64_t xring_dwc3_event_buffer_pa(void)
{
    return gUsb.ready ? gUsb.evntPa : 0ULL;
}

extern "C" uint32_t xring_dwc3_event_buffer_size(void)
{
    return gUsb.ready ? kEventBufBytes : 0u;
}
