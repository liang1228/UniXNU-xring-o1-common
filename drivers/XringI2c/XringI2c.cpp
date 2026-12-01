// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringI2c — CRG-Gated Polling Synopsys DW APB I2C Master for XRING O1
 */

#include "XringI2c.h"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSharedPtr.h>
#include <libkern/libkern.h>

extern "C" void kprintf(const char *fmt, ...);

namespace {

/* PERI_CRG offsets (0xEC001000, verified live in Stage-7A). */
constexpr uint32_t kPeriCrgClkgt1Ro = 0x018u;
constexpr uint32_t kPeriCrgClkgt2Ro = 0x028u;
constexpr uint32_t kPeriCrgRst1Ro   = 0x118u;
constexpr uint32_t kPeriCrgRst2Ro   = 0x128u;

/* DW APB I2C register offsets (platform/O1/DW_apb_i2c_header.h). */
constexpr uint32_t kRegCon          = 0x00u;
constexpr uint32_t kRegTar          = 0x04u;
constexpr uint32_t kRegDataCmd      = 0x10u;
constexpr uint32_t kRegFsSclHcnt    = 0x1Cu;
constexpr uint32_t kRegFsSclLcnt    = 0x20u;
constexpr uint32_t kRegIntrMask     = 0x30u;
constexpr uint32_t kRegRawIntrStat  = 0x34u;
constexpr uint32_t kRegClrIntr      = 0x40u;
constexpr uint32_t kRegClrTxAbrt    = 0x54u;
constexpr uint32_t kRegEnable       = 0x6Cu;
constexpr uint32_t kRegStatus       = 0x70u;
constexpr uint32_t kRegRxflr        = 0x78u;
constexpr uint32_t kRegTxAbrtSrc    = 0x80u;
constexpr uint32_t kRegEnableStatus = 0x9Cu;
constexpr uint32_t kRegCompVersion  = 0xF8u;
constexpr uint32_t kRegCompType     = 0xFCu;

constexpr uint32_t kCompTypeDwI2c   = 0x44570140u;

/* IC_CON: MASTER(0) | SPEED_FAST(2<<1) | RESTART_EN(5) | SLAVE_DISABLE(6) = 0x65. */
constexpr uint32_t kConFastMaster   = (1u << 0) | (2u << 1) | (1u << 5) | (1u << 6);

/* IC_DATA_CMD bits (O1 IC_EMPTYFIFO_HOLD_MASTER_EN requires explicit STOP & RESTART). */
constexpr uint32_t kCmdRead         = 0x100u;
constexpr uint32_t kCmdStop         = 0x200u;
constexpr uint32_t kCmdRestart      = 0x400u;

/* IC_STATUS bits. */
constexpr uint32_t kStatActivity    = 1u << 0;
constexpr uint32_t kStatTfe         = 1u << 2;
constexpr uint32_t kStatRfnf        = 1u << 3;
constexpr uint32_t kStatMstActivity = 1u << 5;

/* IC_RAW_INTR_STAT bits. */
constexpr uint32_t kIntrTxAbrt      = 1u << 6;
constexpr uint32_t kIntrStopDet     = 1u << 9;

/* Verified live 400 kHz Fast Mode timings from EDK2 litexdm I2C3 handoff. */
constexpr uint32_t kDefaultFsHcnt   = 0x58u;
constexpr uint32_t kDefaultFsLcnt   = 0xA4u;

constexpr uint32_t kTimeoutUs       = 25000u;

static IOMemoryMap *gPeriCrgMap = nullptr;
static uintptr_t gPeriCrgBase = 0;
static bool gPeriCrgChecked = false;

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

bool checkPeriCrgActive(uint32_t bit, uint32_t *clk1Out, uint32_t *clk2Out,
                        uint32_t *rst1Out, uint32_t *rst2Out)
{
    if (!gPeriCrgChecked) {
        gPeriCrgChecked = true;
        uint64_t crgPa = 0, crgSz = 0;
        if (lookupArmIoReg("/arm-io/peri-crg", &crgPa, &crgSz) && crgSz >= 0x300u) {
            OSSharedPtr<IOMemoryDescriptor> desc(
                IOMemoryDescriptor::withPhysicalAddress(crgPa, crgSz, kIODirectionInOut), OSNoRetain);
            if (desc) {
                gPeriCrgMap = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
                if (gPeriCrgMap != nullptr) {
                    gPeriCrgBase = static_cast<uintptr_t>(gPeriCrgMap->getVirtualAddress());
                }
            }
        }
    }
    if (gPeriCrgBase == 0u || bit >= 32u) {
        return false;
    }
    uint32_t mask = 1u << bit;
    uint32_t c1 = mmioRd32(gPeriCrgBase + kPeriCrgClkgt1Ro);
    uint32_t c2 = mmioRd32(gPeriCrgBase + kPeriCrgClkgt2Ro);
    uint32_t r1 = mmioRd32(gPeriCrgBase + kPeriCrgRst1Ro);
    uint32_t r2 = mmioRd32(gPeriCrgBase + kPeriCrgRst2Ro);
    if (clk1Out) *clk1Out = c1;
    if (clk2Out) *clk2Out = c2;
    if (rst1Out) *rst1Out = r1;
    if (rst2Out) *rst2Out = r2;
    return ((c1 & mask) != 0u) && ((c2 & mask) != 0u) &&
           ((r1 & mask) != 0u) && ((r2 & mask) != 0u);
}

} // namespace

XringI2cBus::~XringI2cBus()
{
    if (lock_ != nullptr) {
        IOLockFree(lock_);
        lock_ = nullptr;
    }
    if (map_ != nullptr) {
        map_->release();
        map_ = nullptr;
    }
    base_ = 0;
    ready_ = false;
}

uint32_t XringI2cBus::read32(uint32_t off) const
{
    return mmioRd32(base_ + off);
}

void XringI2cBus::write32(uint32_t off, uint32_t val) const
{
    mmioWr32(base_ + off, val);
}

bool XringI2cBus::initFromAdt(const char *adtPath, uint32_t periCrgBit, const char *label)
{
    if (ready_) {
        return true;
    }
    label_ = label ? label : "i2c";

    uint64_t pa = 0, sz = 0;
    if (!lookupArmIoReg(adtPath, &pa, &sz) || sz < 0x100u) {
        return false;
    }

    uint32_t c1 = 0, c2 = 0, r1 = 0, r2 = 0;
    if (!checkPeriCrgActive(periCrgBit, &c1, &c2, &r1, &r2)) {
        kprintf("[XRING_I2C] %s SKIPPED: PERI_CRG bit %u not active (c1=0x%08x c2=0x%08x r1=0x%08x r2=0x%08x)\n",
                label_, periCrgBit, c1, c2, r1, r2);
        return false;
    }

    OSSharedPtr<IOMemoryDescriptor> desc(
        IOMemoryDescriptor::withPhysicalAddress(pa, sz, kIODirectionInOut), OSNoRetain);
    if (!desc) {
        kprintf("[XRING_I2C] %s FAIL: descriptor alloc pa=0x%llx\n",
                label_, static_cast<unsigned long long>(pa));
        return false;
    }
    IOMemoryMap *map = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
    if (map == nullptr) {
        kprintf("[XRING_I2C] %s FAIL: map pa=0x%llx\n",
                label_, static_cast<unsigned long long>(pa));
        return false;
    }

    uintptr_t base = static_cast<uintptr_t>(map->getVirtualAddress());
    uint32_t ctype = mmioRd32(base + kRegCompType);
    uint32_t cver = mmioRd32(base + kRegCompVersion);
    uint32_t con = mmioRd32(base + kRegCon);
    uint32_t tar = mmioRd32(base + kRegTar);
    uint32_t fsh = mmioRd32(base + kRegFsSclHcnt);
    uint32_t fsl = mmioRd32(base + kRegFsSclLcnt);
    uint32_t stat = mmioRd32(base + kRegStatus);

    if (ctype != kCompTypeDwI2c) {
        kprintf("[XRING_I2C] %s FAIL: unexpected COMP_TYPE=0x%08x (want 0x%08x)\n",
                label_, ctype, kCompTypeDwI2c);
        map->release();
        return false;
    }

    lock_ = IOLockAlloc();
    if (lock_ == nullptr) {
        map->release();
        return false;
    }

    map_ = map;
    base_ = base;
    pa_ = pa;
    compType_ = ctype;
    compVer_ = cver;
    fsHcnt_ = (fsh >= 6u && fsh <= 0xFFFFu) ? fsh : kDefaultFsHcnt;
    fsLcnt_ = (fsl >= 8u && fsl <= 0xFFFFu) ? fsl : kDefaultFsLcnt;
    ready_ = true;

    kprintf("[XRING_I2C] %s ready pa=0x%llx type=0x%08x ver=0x%08x con=0x%x tar=0x%x fs=(0x%x,0x%x) stat=0x%x\n",
            label_, static_cast<unsigned long long>(pa_), compType_, compVer_, con, tar,
            fsHcnt_, fsLcnt_, stat);
    return true;
}

bool XringI2cBus::disableController()
{
    for (uint32_t attempt = 0; attempt < 100u; attempt++) {
        write32(kRegEnable, 0u);
        if ((read32(kRegEnableStatus) & 1u) == 0u) {
            return true;
        }
        IODelay(25);
    }
    return false;
}

bool XringI2cBus::enableController()
{
    write32(kRegEnable, 1u);
    for (uint32_t i = 0; i < 400u; i++) {
        if ((read32(kRegEnableStatus) & 1u) != 0u) {
            return true;
        }
        IODelay(10);
    }
    return false;
}

bool XringI2cBus::waitBusIdle(uint32_t timeoutUs)
{
    for (uint32_t elapsed = 0; elapsed < timeoutUs; elapsed += 10u) {
        uint32_t st = read32(kRegStatus);
        if ((st & (kStatActivity | kStatMstActivity)) == 0u) {
            return true;
        }
        IODelay(10);
    }
    return false;
}

bool XringI2cBus::prepareTransfer(uint8_t addr7)
{
    lastAbortSource_ = 0u;
    if (!waitBusIdle(kTimeoutUs)) {
        return false;
    }
    if (!disableController()) {
        return false;
    }
    write32(kRegIntrMask, 0u);
    write32(kRegCon, kConFastMaster);
    write32(kRegFsSclHcnt, fsHcnt_);
    write32(kRegFsSclLcnt, fsLcnt_);
    write32(kRegTar, static_cast<uint32_t>(addr7 & 0x7Fu));
    (void)read32(kRegEnableStatus);
    (void)read32(kRegClrIntr);
    if (!enableController()) {
        return false;
    }
    /* Drain any stale RX FIFO entries defensively. */
    for (uint32_t i = 0; i < 64u && (read32(kRegRxflr) != 0u); i++) {
        (void)read32(kRegDataCmd);
    }
    return true;
}

bool XringI2cBus::readReg8(uint8_t addr7, uint8_t reg, uint8_t *outVal)
{
    return readBlock(addr7, reg, outVal, 1u);
}

bool XringI2cBus::readWord16LE(uint8_t addr7, uint8_t reg, uint16_t *outVal)
{
    if (outVal == nullptr) {
        return false;
    }
    uint8_t buf[2] = {};
    if (!readBlock(addr7, reg, buf, 2u)) {
        return false;
    }
    *outVal = static_cast<uint16_t>(buf[0]) | (static_cast<uint16_t>(buf[1]) << 8);
    return true;
}

bool XringI2cBus::readBlock(uint8_t addr7, uint8_t reg, uint8_t *outBuf, size_t len)
{
    if (!ready_ || outBuf == nullptr || len == 0u || len > 64u) {
        return false;
    }
    IOLockLock(lock_);

    bool ok = false;
    if (prepareTransfer(addr7)) {
        /* Phase 1: write register index (no STOP); Phase 2: RESTART + len READs + STOP on final byte. */
        write32(kRegDataCmd, static_cast<uint32_t>(reg));

        size_t txIssued = 0u;
        size_t rxReceived = 0u;
        bool aborted = false;
        uint32_t totalBudgetUs = kTimeoutUs + static_cast<uint32_t>(len) * 2000u;
        uint32_t elapsed = 0u;

        while (rxReceived < len && elapsed < totalBudgetUs) {
            uint32_t raw = read32(kRegRawIntrStat);
            if ((raw & kIntrTxAbrt) != 0u) {
                lastAbortSource_ = read32(kRegTxAbrtSrc);
                (void)read32(kRegClrTxAbrt);
                aborted = true;
                break;
            }
            /* Keep <= 8 reads in flight so TX/RX FIFOs never overflow on 16-entry DW APB I2C. */
            while (txIssued < len && (txIssued - rxReceived) < 8u) {
                uint32_t cmd = kCmdRead;
                if (txIssued == 0u) {
                    cmd |= kCmdRestart;
                }
                if (txIssued + 1u == len) {
                    cmd |= kCmdStop;
                }
                write32(kRegDataCmd, cmd);
                txIssued++;
            }
            bool gotAny = false;
            while (rxReceived < len && (read32(kRegStatus) & kStatRfnf) != 0u) {
                outBuf[rxReceived++] = static_cast<uint8_t>(read32(kRegDataCmd) & 0xFFu);
                gotAny = true;
            }
            if (!gotAny && rxReceived < len) {
                IODelay(10);
                elapsed += 10u;
            }
        }

        if (!aborted && rxReceived == len) {
            for (uint32_t stopElapsed = 0u; stopElapsed < kTimeoutUs; stopElapsed += 10u) {
                uint32_t raw = read32(kRegRawIntrStat);
                if ((raw & kIntrTxAbrt) != 0u) {
                    lastAbortSource_ = read32(kRegTxAbrtSrc);
                    (void)read32(kRegClrTxAbrt);
                    aborted = true;
                    break;
                }
                if ((raw & kIntrStopDet) != 0u && (read32(kRegStatus) & kStatMstActivity) == 0u) {
                    ok = true;
                    break;
                }
                IODelay(10);
            }
        }
        (void)read32(kRegClrIntr);
        (void)disableController();
    }

    IOLockUnlock(lock_);
    return ok;
}

bool XringI2cBus::writeReg8(uint8_t addr7, uint8_t reg, uint8_t val)
{
    if (!ready_) {
        return false;
    }
    IOLockLock(lock_);

    bool ok = false;
    if (prepareTransfer(addr7)) {
        write32(kRegDataCmd, static_cast<uint32_t>(reg));
        write32(kRegDataCmd, static_cast<uint32_t>(val) | kCmdStop);

        for (uint32_t elapsed = 0; elapsed < kTimeoutUs; elapsed += 10u) {
            uint32_t raw = read32(kRegRawIntrStat);
            if ((raw & kIntrTxAbrt) != 0u) {
                lastAbortSource_ = read32(kRegTxAbrtSrc);
                (void)read32(kRegClrTxAbrt);
                break;
            }
            uint32_t st = read32(kRegStatus);
            if ((raw & kIntrStopDet) != 0u && (st & kStatTfe) != 0u && (st & kStatMstActivity) == 0u) {
                ok = true;
                break;
            }
            IODelay(10);
        }
        (void)read32(kRegClrIntr);
        (void)disableController();
    }

    IOLockUnlock(lock_);
    return ok;
}
