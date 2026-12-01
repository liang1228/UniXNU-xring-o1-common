// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringPmic.cpp — XRING O1 SPMI Ch1 Volume/Power Buttons + Hardware PMIC RTC
 *
 * Security invariants:
 *   - Strictly non-secure Channel 1 (0x01A0..0x01B0) & PMIC addr < 0x2000.
 *   - Read-only Extended Register Read Long (0x38) ONLY; zero PMIC writes.
 *   - Safe standby under violin_qemu=1 or when /arm-io/spmi is absent.
 */

#include "XringPmic.h"
#include "XringSpmiCore.h"
#include "XringPmicKeyCore.h"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSharedPtr.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
void kprintf(const char *fmt, ...);
void violin_buttons_publish(uint8_t mask);

volatile uint32_t xring_pmic_ready = 0u;
volatile uint32_t xring_pmic_key_mask = 0u;
volatile uint32_t xring_pmic_events = 0u;
volatile uint32_t xring_pmic_rtc_synced = 0u;
volatile uint32_t xring_pmic_chg_det_state = 0u;
}

namespace {

constexpr uint32_t kPollIntervalMs = 20u;

struct PmicState {
    IOMemoryMap *map = nullptr;
    uintptr_t base = 0u;
    uint64_t pa = 0u;
    IOWorkLoop *workLoop = nullptr;
    IOTimerEventSource *timer = nullptr;
    xring_pmic_debouncer_t debouncer = {};
    bool running = false;
    bool stopping = false;
    uint32_t errCount = 0u;
};

static PmicState gPmic;

static uint32_t spmiRd32(void *ctx, uint32_t off)
{
    uintptr_t base = *static_cast<uintptr_t *>(ctx);
    uint32_t v = *reinterpret_cast<volatile uint32_t *>(base + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static void spmiWr32(void *ctx, uint32_t off, uint32_t val)
{
    uintptr_t base = *static_cast<uintptr_t *>(ctx);
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(base + off) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void spmiDelayUs(void *, uint32_t us)
{
    IODelay(us);
}

static bool lookupArmIoReg(const char *nodePath, uint64_t *outPa, uint64_t *outSz)
{
    IORegistryEntry *soc = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    if (!soc) return false;
    IORegistryEntry *node = IORegistryEntry::fromPath(nodePath, gIODTPlane);
    if (!node) {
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
    if (!ok) return false;
    if (region[0] < bus[0] || (region[0] - bus[0]) > bus[2] ||
        region[1] == 0u || region[1] > bus[2] - (region[0] - bus[0])) {
        return false;
    }
    *outPa = bus[1] + (region[0] - bus[0]);
    *outSz = region[1];
    return true;
}

static void syncHardwareRtcOnce()
{
    uint8_t rawA[4] = {};
    uint8_t rawB[4] = {};
    uint32_t epochA = 0u, epochB = 0u;

    for (unsigned attempt = 0u; attempt < 3u; ++attempt) {
        xring_spmi_status_t r1 = xring_spmi_ch1_read_extl(
            spmiRd32, spmiWr32, spmiDelayUs, &gPmic.base,
            XRING_SPMI_USID_MPMIC, XRING_PMIC_REG_RTC_TIME_0, rawA, 4u);
        xring_spmi_status_t r2 = xring_spmi_ch1_read_extl(
            spmiRd32, spmiWr32, spmiDelayUs, &gPmic.base,
            XRING_SPMI_USID_MPMIC, XRING_PMIC_REG_RTC_TIME_0, rawB, 4u);
        if (r1 == XRING_SPMI_OK && r2 == XRING_SPMI_OK &&
            xring_pmic_decode_rtc_epoch(rawA, &epochA) &&
            xring_pmic_decode_rtc_epoch(rawB, &epochB) &&
            epochB >= epochA && (epochB - epochA) <= 1u) {
            clock_set_calendar_microtime(static_cast<clock_sec_t>(epochB), 0);
            xring_pmic_rtc_synced = 1u;
            kprintf("[XRING_PMIC] RTC synced via SPMI Ch1: epoch=%u (raw=%02x%02x%02x%02x)\n",
                    epochB, rawB[0], rawB[1], rawB[2], rawB[3]);
            return;
        }
        IODelay(200);
    }
    kprintf("[XRING_PMIC] RTC read skipped/invalid (rawA=%02x%02x%02x%02x)\n",
            rawA[0], rawA[1], rawA[2], rawA[3]);
}

static void pmicPollTick(OSObject *, IOTimerEventSource *src)
{
    if (__atomic_load_n(&gPmic.stopping, __ATOMIC_ACQUIRE) || !gPmic.running) {
        return;
    }
    uint8_t stat3 = 0u;
    xring_spmi_status_t rc = xring_spmi_ch1_read_extl(
        spmiRd32, spmiWr32, spmiDelayUs, &gPmic.base,
        XRING_SPMI_USID_MPMIC, XRING_PMIC_REG_PCTRL_STATUS3, &stat3, 1u);
    if (rc == XRING_SPMI_OK) {
        uint8_t rawMask = 0u;
        bool chgDet = false;
        if (xring_pmic_decode_status3(stat3, &rawMask, &chgDet)) {
            xring_pmic_chg_det_state = chgDet ? 1u : 0u;
            uint8_t stable = 0u;
            if (xring_pmic_debouncer_feed(&gPmic.debouncer, rawMask, &stable)) {
                xring_pmic_key_mask = stable;
                uint32_t ev = __atomic_add_fetch(&xring_pmic_events, 1u, __ATOMIC_RELAXED);
                violin_buttons_publish(stable);
                if (ev <= 32u) {
                    kprintf("[XRING_PMIC] key event #%u stat3=0x%02x hid_mask=0x%x chg_det=%u\n",
                            ev, static_cast<unsigned>(stat3), static_cast<unsigned>(stable),
                            chgDet ? 1u : 0u);
                }
            }
        }
    } else {
        gPmic.errCount++;
        if (gPmic.errCount <= 4u) {
            kprintf("[XRING_PMIC] poll read err=%d (cnt=%u)\n", static_cast<int>(rc), gPmic.errCount);
        }
    }
    if (!__atomic_load_n(&gPmic.stopping, __ATOMIC_ACQUIRE)) {
        src->setTimeoutMS(kPollIntervalMs);
    }
}

} // namespace

extern "C" bool xring_pmic_is_chg_det(void)
{
    return xring_pmic_chg_det_state != 0u;
}

extern "C" void xring_pmic_start(IOService *)
{
    if (gPmic.running) return;

    uint32_t en = 0u;
    if (!PE_parse_boot_argn("xring-pmic", &en, sizeof(en)) || en != 1u) {
        kprintf("[XRING_PMIC] disabled (pass xring-pmic=1 to enable)\n");
        return;
    }

    uint32_t isQemu = 0u;
    (void)PE_parse_boot_argn("violin_qemu", &isQemu, sizeof(isQemu));
    uint64_t pa = 0u, sz = 0u;
    if (isQemu == 1u || !lookupArmIoReg("/arm-io/spmi", &pa, &sz) || sz < 0x200u) {
        kprintf("[XRING_PMIC] PASS: safe standby (qemu=%u spmi_adt=%u)\n",
                isQemu, (pa != 0u) ? 1u : 0u);
        return;
    }

    OSSharedPtr<IOMemoryDescriptor> desc(
        IOMemoryDescriptor::withPhysicalAddress(pa, sz, kIODirectionInOut), OSNoRetain);
    if (!desc) {
        kprintf("[XRING_PMIC] FAIL: descriptor alloc pa=0x%llx\n", static_cast<unsigned long long>(pa));
        return;
    }
    IOMemoryMap *map = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
    if (!map) {
        kprintf("[XRING_PMIC] FAIL: map pa=0x%llx\n", static_cast<unsigned long long>(pa));
        return;
    }

    gPmic.map = map;
    gPmic.pa = pa;
    gPmic.base = static_cast<uintptr_t>(map->getVirtualAddress());

    uint8_t stat3 = 0u;
    xring_spmi_status_t rc = xring_spmi_ch1_read_extl(
        spmiRd32, spmiWr32, spmiDelayUs, &gPmic.base,
        XRING_SPMI_USID_MPMIC, XRING_PMIC_REG_PCTRL_STATUS3, &stat3, 1u);
    uint8_t initMask = 0u;
    bool initChg = false;
    if (rc != XRING_SPMI_OK || !xring_pmic_decode_status3(stat3, &initMask, &initChg)) {
        kprintf("[XRING_PMIC] FAIL: initial SPMI Ch1 read 0x0e04 rc=%d val=0x%02x\n",
                static_cast<int>(rc), static_cast<unsigned>(stat3));
        gPmic.map->release();
        gPmic.map = nullptr;
        gPmic.base = 0u;
        return;
    }

    xring_pmic_debouncer_init(&gPmic.debouncer);
    uint8_t stable = 0u;
    (void)xring_pmic_debouncer_feed(&gPmic.debouncer, initMask, &stable);
    xring_pmic_key_mask = stable;
    xring_pmic_chg_det_state = initChg ? 1u : 0u;

    /* Sync kernel wall clock once from hardware PMIC RTC (0x0228..0x022B). */
    syncHardwareRtcOnce();

    gPmic.workLoop = IOWorkLoop::workLoop();
    if (!gPmic.workLoop) {
        kprintf("[XRING_PMIC] FAIL: workLoop alloc\n");
        return;
    }
    gPmic.timer = IOTimerEventSource::timerEventSource(gPmic.workLoop, &pmicPollTick);
    if (!gPmic.timer || gPmic.workLoop->addEventSource(gPmic.timer) != kIOReturnSuccess) {
        kprintf("[XRING_PMIC] FAIL: timer alloc\n");
        OSSafeReleaseNULL(gPmic.timer);
        OSSafeReleaseNULL(gPmic.workLoop);
        return;
    }

    gPmic.stopping = false;
    gPmic.running = true;
    xring_pmic_ready = 1u;
    gPmic.timer->setTimeoutMS(kPollIntervalMs);
    kprintf("[XRING_PMIC] PASS: SPMI Ch1 live pa=0x%llx stat3=0x%02x mask=0x%x chg_det=%u rtc=%u\n",
            static_cast<unsigned long long>(gPmic.pa), static_cast<unsigned>(stat3),
            static_cast<unsigned>(stable), initChg ? 1u : 0u, xring_pmic_rtc_synced);
}

extern "C" void xring_pmic_prepare_reboot(void)
{
    __atomic_store_n(&gPmic.stopping, true, __ATOMIC_RELEASE);
    if (gPmic.timer) {
        gPmic.timer->cancelTimeout();
    }
    gPmic.running = false;
}
