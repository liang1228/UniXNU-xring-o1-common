// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringGpio — Read-Only ADT-Driven XRING O1 DW APB GPIO Bank Probe & Reader
 */

#include "XringGpio.h"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSharedPtr.h>
#include <libkern/libkern.h>

extern "C" void kprintf(const char *fmt, ...);

volatile uint32_t xring_gpio_banks_ready = 0;

namespace {

constexpr uint32_t kNumBanks       = 6u;
constexpr uint32_t kPinsPerBank    = 32u;
constexpr uint32_t kRegDdr         = 0x04u;
constexpr uint32_t kRegDr0         = 0x08u;
constexpr uint32_t kRegDr1         = 0x0Cu;
constexpr uint32_t kRegExtPortA    = 0x50u;
constexpr uint32_t kRegVerIdCode   = 0x6Cu;
constexpr uint32_t kExpectedVer1   = 0x3231352Au; /* v2.15a observed live on violin */
constexpr uint32_t kExpectedVer2   = 0x3231342Au; /* v2.14a header reset value */

struct GpioBank {
    uint64_t pa = 0;
    IOMemoryMap *map = nullptr; /* retained for kernel lifetime */
    uintptr_t base = 0;
    bool ready = false;
};

static GpioBank gBanks[kNumBanks];
static bool gProbed = false;

inline uint32_t mmioRead32(uintptr_t addr)
{
    uint32_t val = *reinterpret_cast<volatile uint32_t *>(addr);
    __asm__ volatile("dsb ld" ::: "memory");
    return val;
}

inline void mmioWrite32(uintptr_t addr, uint32_t val)
{
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(addr) = val;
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

} // namespace

extern "C" uint32_t xring_gpio_probe_all(void)
{
    if (gProbed) {
        return xring_gpio_banks_ready;
    }
    gProbed = true;

    static const char *const kPaths[kNumBanks] = {
        "/arm-io/gpio0", "/arm-io/gpio1", "/arm-io/gpio2",
        "/arm-io/gpio3", "/arm-io/gpio4", "/arm-io/gpio5",
    };

    uint32_t foundNodes = 0;
    uint32_t readyCount = 0;

    for (uint32_t b = 0; b < kNumBanks; b++) {
        uint64_t pa = 0, sz = 0;
        if (!lookupArmIoReg(kPaths[b], &pa, &sz) || sz < 0x70u) {
            continue;
        }
        foundNodes++;
        uint64_t pagePa = pa & ~0xFFFULL;
        uint64_t pageOff = pa - pagePa;
        OSSharedPtr<IOMemoryDescriptor> desc(
            IOMemoryDescriptor::withPhysicalAddress(pagePa, 0x1000u, kIODirectionInOut), OSNoRetain);
        if (!desc) {
            kprintf("[XRING_GPIO] bank%u pa=0x%llx descriptor alloc failed\n",
                    b, static_cast<unsigned long long>(pa));
            continue;
        }
        IOMemoryMap *map = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
        if (map == nullptr) {
            kprintf("[XRING_GPIO] bank%u pa=0x%llx map failed\n",
                    b, static_cast<unsigned long long>(pa));
            continue;
        }
        uintptr_t base = static_cast<uintptr_t>(map->getVirtualAddress()) + static_cast<uintptr_t>(pageOff);
        uint32_t ver = mmioRead32(base + kRegVerIdCode);
        uint32_t ddr = mmioRead32(base + kRegDdr);
        uint32_t dr0 = mmioRead32(base + kRegDr0);
        uint32_t dr1 = mmioRead32(base + kRegDr1);
        uint32_t ext = mmioRead32(base + kRegExtPortA);

        if (ver != kExpectedVer1 && ver != kExpectedVer2) {
            kprintf("[XRING_GPIO] bank%u pa=0x%llx unexpected ver=0x%08x\n",
                    b, static_cast<unsigned long long>(pa), ver);
            map->release();
            continue;
        }
        gBanks[b].pa = pa;
        gBanks[b].map = map;
        gBanks[b].base = base;
        gBanks[b].ready = true;
        readyCount++;
        kprintf("[XRING_GPIO] bank%u pa=0x%llx ver=0x%08x ddr=0x%08x dr0=0x%04x dr1=0x%04x ext=0x%08x\n",
                b, static_cast<unsigned long long>(pa), ver, ddr, dr0 & 0xFFFFu, dr1 & 0xFFFFu, ext);
    }

    xring_gpio_banks_ready = readyCount;
    if (foundNodes == 0u) {
        kprintf("[XRING_GPIO] skipped (no /arm-io/gpio0..5 in ADT)\n");
        return 0u;
    }

    uint32_t lidHall = 0, tblHall = 0, lsEn = 0, lcdId = 0, ptnRst = 0;
    bool ok0 = xring_gpio_read_pin(4u, &lidHall);
    bool ok1 = xring_gpio_read_pin(10u, &tblHall);
    bool ok2 = xring_gpio_read_pin(88u, &lsEn);
    bool ok3 = xring_gpio_read_pin(91u, &lcdId);
    bool ok4 = xring_gpio_read_pin(154u, &ptnRst);
    kprintf("[XRING_GPIO] PASS: banks=%u/%u hall(g4=%u,g10=%u) ls_en(g88=%u) lcd_id(g91=%u) ptn_rst(g154=%u) ok=%u%u%u%u%u\n",
            readyCount, kNumBanks, lidHall, tblHall, lsEn, lcdId, ptnRst,
            ok0 ? 1u : 0u, ok1 ? 1u : 0u, ok2 ? 1u : 0u, ok3 ? 1u : 0u, ok4 ? 1u : 0u);
    return readyCount;
}

extern "C" bool xring_gpio_read_pin(uint32_t gpio, uint32_t *outVal)
{
    if (outVal == nullptr) {
        return false;
    }
    uint32_t bank = gpio / kPinsPerBank;
    uint32_t bit = gpio % kPinsPerBank;
    if (bank >= kNumBanks || !gBanks[bank].ready) {
        return false;
    }
    uint32_t ext = mmioRead32(gBanks[bank].base + kRegExtPortA);
    *outVal = (ext >> bit) & 1u;
    return true;
}

extern "C" bool xring_gpio_set_output(uint32_t gpio, bool high)
{
    uint32_t bank = gpio / kPinsPerBank;
    uint32_t bit = gpio % kPinsPerBank;
    if (bank >= kNumBanks || !gBanks[bank].ready) {
        return false;
    }
    uintptr_t base = gBanks[bank].base;
    /* XRING O1 DR0 (+0x08, pins 0..15) / DR1 (+0x0C, pins 16..31) use hiword write mask. */
    uint32_t sub = bit & 15u;
    uint32_t drOff = (bit < 16u) ? kRegDr0 : kRegDr1;
    uint32_t drVal = (1u << (sub + 16u)) | (high ? (1u << sub) : 0u);
    mmioWrite32(base + drOff, drVal);

    uint32_t ddr = mmioRead32(base + kRegDdr);
    ddr |= (1u << bit);
    mmioWrite32(base + kRegDdr, ddr);
    return true;
}
