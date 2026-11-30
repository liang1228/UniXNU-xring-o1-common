// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringBattery.cpp — XRING O1 IOPMPowerSource Subclass for Dual bq27z561 + SC6601A
 *
 * Security & Hardware Safety Rules:
 *   1. Strictly READ-ONLY I2C: NEVER writes charger control/OTG/ship-mode registers.
 *   2. Safe non-secure PERI_IOM mux ONLY for I2C9 (GPIO_205/206 at +0x190/+0x194 < 0x800).
 *      NEVER touches HSS2_IOM (+0x824/+0x828 >= 0x800); probes I2C20 directly as handed off.
 *   3. Subclasses in-tree IOPMPowerSource directly (PAC-audited against IOPMPowerSource.cpo).
 *   4. Populates all iPadOS 27 powerd keys and calls updateStatus() BEFORE registerService().
 */

#include "XringBattery.h"
#include "XringBatteryCore.h"
#include "XringI2c.h"
#include "XringPmic.h"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSharedPtr.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
void kprintf(const char *fmt, ...);

volatile uint32_t xring_batt_ready = 0u;
volatile uint32_t xring_batt_fg_mask = 0u;
volatile uint32_t xring_batt_soc = 0u;
volatile uint32_t xring_batt_mv = 0u;
volatile int32_t  xring_batt_ma = 0;
volatile uint32_t xring_batt_charging = 0u;
}

namespace {

constexpr uint32_t kPeriCrgI2c6Bit  = 6u;
constexpr uint32_t kPeriCrgI2c9Bit  = 9u;
constexpr uint32_t kPeriCrgI2c20Bit = 14u; /* Verified in peri_crg.h (NOT bit 20!) */
constexpr uint32_t kPollIntervalMs  = 5000u;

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

/* Safely mux non-secure PERI_IOM GPIO_205/206 (+0x190/+0x194 < 0x800) to func 1 (I2C9). */
static void ensureI2c9PinmuxNonSecure()
{
    uint64_t pa = 0u, sz = 0u;
    if (!lookupArmIoReg("/arm-io/peri-iom", &pa, &sz) || sz < 0x200u) {
        return;
    }
    if (!xring_peri_iom_offset_is_ns_safe(XRING_PERI_IOM_GPIO205_MUX) ||
        !xring_peri_iom_offset_is_ns_safe(XRING_PERI_IOM_GPIO206_MUX)) {
        return;
    }
    uint64_t mapSz = (sz > XRING_PERI_IOM_NS_LIMIT) ? XRING_PERI_IOM_NS_LIMIT : sz;
    OSSharedPtr<IOMemoryDescriptor> desc(
        IOMemoryDescriptor::withPhysicalAddress(pa, mapSz, kIODirectionInOut), OSNoRetain);
    if (!desc) return;
    IOMemoryMap *map = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
    if (!map) return;

    uintptr_t base = static_cast<uintptr_t>(map->getVirtualAddress());
    volatile uint32_t *m205 = reinterpret_cast<volatile uint32_t *>(base + XRING_PERI_IOM_GPIO205_MUX);
    volatile uint32_t *m206 = reinterpret_cast<volatile uint32_t *>(base + XRING_PERI_IOM_GPIO206_MUX);
    uint32_t before205 = *m205;
    uint32_t before206 = *m206;
    __asm__ volatile("dsb ld" ::: "memory");

    if ((before205 & 0x7u) != XRING_PERI_IOM_FUNC_I2C9 ||
        (before206 & 0x7u) != XRING_PERI_IOM_FUNC_I2C9) {
        *m205 = (before205 & ~0x7u) | XRING_PERI_IOM_FUNC_I2C9;
        *m206 = (before206 & ~0x7u) | XRING_PERI_IOM_FUNC_I2C9;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    uint32_t after205 = *m205;
    uint32_t after206 = *m206;
    kprintf("[XRING_BATT] PERI_IOM I2C9 mux (0x%x,0x%x)->(0x%x,0x%x)\n",
            before205, before206, after205, after206);
    map->release();
}

static bool sampleBq27z561(XringI2cBus *bus, xring_fg_sample_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!bus || !bus->isReady()) return false;

    uint16_t volt = 0u, soc = 0u, temp = 0u, curr = 0u, avg = 0u;
    uint16_t flags = 0u, rm = 0u, fcc = 0u, dc = 0u, cc = 0u, tte = 0xFFFFu, ttf = 0xFFFFu;

    if (!bus->readWord16LE(XRING_BQ27Z561_ADDR7, XRING_BQ_REG_VOLT, &volt)) return false;
    if (!bus->readWord16LE(XRING_BQ27Z561_ADDR7, XRING_BQ_REG_SOC, &soc)) return false;
    if (!bus->readWord16LE(XRING_BQ27Z561_ADDR7, XRING_BQ_REG_TEMP, &temp)) return false;
    (void)bus->readWord16LE(XRING_BQ27Z561_ADDR7, XRING_BQ_REG_CURR, &curr);
    (void)bus->readWord16LE(XRING_BQ27Z561_ADDR7, XRING_BQ_REG_AI, &avg);
    (void)bus->readWord16LE(XRING_BQ27Z561_ADDR7, XRING_BQ_REG_FLAGS, &flags);
    (void)bus->readWord16LE(XRING_BQ27Z561_ADDR7, XRING_BQ_REG_RM, &rm);
    (void)bus->readWord16LE(XRING_BQ27Z561_ADDR7, XRING_BQ_REG_FCC, &fcc);
    (void)bus->readWord16LE(XRING_BQ27Z561_ADDR7, XRING_BQ_REG_DC, &dc);
    (void)bus->readWord16LE(XRING_BQ27Z561_ADDR7, XRING_BQ_REG_CC, &cc);
    (void)bus->readWord16LE(XRING_BQ27Z561_ADDR7, XRING_BQ_REG_TTE, &tte);
    (void)bus->readWord16LE(XRING_BQ27Z561_ADDR7, XRING_BQ_REG_TTF, &ttf);

    out->valid = true;
    out->voltage_mv = volt;
    out->rsoc_pct = soc;
    out->raw_temp_0p1k = temp;
    out->current_ma = static_cast<int16_t>(curr);
    out->avg_current_ma = static_cast<int16_t>(avg);
    out->flags = flags;
    out->rm_mah = rm;
    out->fcc_mah = fcc;
    out->dc_mah = dc;
    out->cycle_count = cc;
    out->tte_min = tte;
    out->ttf_min = ttf;
    return xring_fg_sample_is_plausible(out);
}

static bool sampleSc6601a(XringI2cBus *bus, xring_sc6601a_sample_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!bus || !bus->isReady()) return false;

    uint8_t devId = 0u, hkStat = 0u, chg0 = 0u, chg1 = 0u;
    if (!bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_DEV_ID, &devId)) return false;
    if (!xring_sc6601a_id_valid(devId)) return false;
    (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_INT_STAT, &hkStat);
    (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_CHG_INT_STAT0, &chg0);
    (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_CHG_INT_STAT1, &chg1);

    uint8_t b2[2] = {};
    if (bus->readBlock(XRING_SC6601A_ADDR7, XRING_SC_REG_VBUS_ADC, b2, 2u)) {
        out->vbus_adc_be = static_cast<uint16_t>((static_cast<uint16_t>(b2[0]) << 8) | b2[1]);
    }
    if (bus->readBlock(XRING_SC6601A_ADDR7, XRING_SC_REG_IBUS_ADC, b2, 2u)) {
        out->ibus_adc_be = static_cast<uint16_t>((static_cast<uint16_t>(b2[0]) << 8) | b2[1]);
    }
    if (bus->readBlock(XRING_SC6601A_ADDR7, XRING_SC_REG_VBAT_ADC, b2, 2u)) {
        out->vbat_adc_be = static_cast<uint16_t>((static_cast<uint16_t>(b2[0]) << 8) | b2[1]);
    }
    out->dev_id = devId;
    out->hk_int_stat = hkStat;
    out->chg_stat0 = chg0;
    out->chg_stat1 = chg1;
    out->valid = true;
    return true;
}

} // namespace

class XringBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(XringBattery)

    IOWorkLoop *workLoop_ = nullptr;
    IOTimerEventSource *pollTimer_ = nullptr;
    XringI2cBus busChg_;
    XringI2cBus busFgMaster_;
    XringI2cBus busFgSlave_;
    bool qemuMode_ = false;
    bool stopping_ = false;
    uint32_t sampleCount_ = 0u;

    const OSSymbol *symFullyCharged_ = nullptr;
    const OSSymbol *symTemperature_ = nullptr;
    const OSSymbol *symInstantAmperage_ = nullptr;
    const OSSymbol *symRawCurrCap_ = nullptr;
    const OSSymbol *symRawMaxCap_ = nullptr;
    const OSSymbol *symNominalCap_ = nullptr;
    const OSSymbol *symDesignCap_ = nullptr;
    const OSSymbol *symAdapterDetails_ = nullptr;

    void setPSNumberU32(const OSSymbol *sym, uint32_t val)
    {
        if (!sym) return;
        OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(val), 32u);
        if (n) {
            setPSProperty(sym, n);
            n->release();
        }
    }

    void setPSNumberS32(const OSSymbol *sym, int32_t val)
    {
        if (!sym) return;
        OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(static_cast<int64_t>(val)), 32u);
        if (n) {
            setPSProperty(sym, n);
            n->release();
        }
    }

    void publishSnapshot(const xring_battery_snapshot_t &snap)
    {
        setBatteryInstalled(snap.battery_installed);
        setExternalConnected(snap.external_connected);
        setExternalChargeCapable(snap.external_charge_capable);
        setIsCharging(snap.is_charging);
        setAtWarnLevel(snap.at_warn);
        setAtCriticalLevel(snap.at_critical);
        setCurrentCapacity(snap.soc_pct);
        setMaxCapacity(100u);
        setVoltage(snap.voltage_mv);
        setAmperage(snap.current_ma);
        setCycleCount(snap.cycle_count);
        setTimeRemaining(snap.time_remaining_min);

        if (symFullyCharged_) {
            setPSProperty(symFullyCharged_, snap.fully_charged ? kOSBooleanTrue : kOSBooleanFalse);
        }
        setPSNumberS32(symTemperature_, snap.temp_centi_c);
        setPSNumberS32(symInstantAmperage_, snap.current_ma);
        setPSNumberU32(symRawCurrCap_, snap.raw_rm_mah);
        setPSNumberU32(symRawMaxCap_, snap.raw_fcc_mah);
        setPSNumberU32(symNominalCap_, snap.raw_fcc_mah);
        setPSNumberU32(symDesignCap_, snap.design_cap_mah);

        if (symAdapterDetails_) {
            OSDictionary *ad = OSDictionary::withCapacity(5u);
            if (ad) {
                if (snap.external_connected) {
                    OSNumber *w = OSNumber::withNumber(snap.adapter_watts, 32u);
                    OSNumber *v = OSNumber::withNumber(snap.adapter_mv, 32u);
                    OSNumber *a = OSNumber::withNumber(snap.adapter_ma, 32u);
                    OSNumber *fc = OSNumber::withNumber(0xE000400AuLL, 32u);
                    OSString *desc = OSString::withCString("usb charger");
                    if (w) { ad->setObject(kIOPMPSAdapterDetailsWattsKey, w); w->release(); }
                    if (v) { ad->setObject(kIOPMPSAdapterDetailsVoltage, v); v->release(); }
                    if (a) { ad->setObject(kIOPMPSAdapterDetailsAmperageKey, a); a->release(); }
                    if (fc) { ad->setObject(kIOPMPSAdapterDetailsFamilyKey, fc); fc->release(); }
                    if (desc) { ad->setObject(kIOPMPSAdapterDetailsDescriptionKey, desc); desc->release(); }
                }
                setPSProperty(symAdapterDetails_, ad);
                ad->release();
            }
        }

        updateStatus();

        xring_batt_fg_mask = snap.fg_mask;
        xring_batt_soc = snap.soc_pct;
        xring_batt_mv = snap.voltage_mv;
        xring_batt_ma = snap.current_ma;
        xring_batt_charging = snap.is_charging ? 1u : 0u;
    }

    void pollOnce()
    {
        xring_battery_snapshot_t snap;
        if (qemuMode_) {
            xring_battery_make_qemu_synthetic(&snap);
        } else {
            xring_fg_sample_t fgM = {}, fgS = {};
            xring_sc6601a_sample_t chg = {};
            (void)sampleBq27z561(&busFgMaster_, &fgM);
            (void)sampleBq27z561(&busFgSlave_, &fgS);
            (void)sampleSc6601a(&busChg_, &chg);
            xring_battery_combine(&fgM, &fgS, &chg, xring_pmic_is_chg_det(), &snap);
        }
        publishSnapshot(snap);
        sampleCount_++;
        if (sampleCount_ <= 3u) {
            kprintf("[XRING_BATT] sample #%u qemu=%u fg=0x%x sc=%u soc=%u%% mv=%u ma=%d temp=%d ext=%u chg=%u full=%u\n",
                    sampleCount_, qemuMode_ ? 1u : 0u, snap.fg_mask,
                    snap.charger_ic_present ? 1u : 0u, snap.soc_pct, snap.voltage_mv,
                    snap.current_ma, snap.temp_centi_c,
                    snap.external_connected ? 1u : 0u,
                    snap.is_charging ? 1u : 0u,
                    snap.fully_charged ? 1u : 0u);
        }
    }

    static void onTimer(OSObject *owner, IOTimerEventSource *src)
    {
        auto *self = OSDynamicCast(XringBattery, owner);
        if (!self || __atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) {
            return;
        }
        self->pollOnce();
        if (!__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) {
            src->setTimeoutMS(kPollIntervalMs);
        }
    }

public:
    void prepareReboot()
    {
        __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
        if (pollTimer_) {
            pollTimer_->cancelTimeout();
        }
    }

    bool init(void) override
    {
        if (!IOPMPowerSource::init()) {
            return false;
        }
        symFullyCharged_    = OSSymbol::withCStringNoCopy(kIOPMFullyChargedKey);
        symTemperature_     = OSSymbol::withCStringNoCopy(kIOPMPSBatteryTemperatureKey);
        symInstantAmperage_ = OSSymbol::withCStringNoCopy("InstantAmperage");
        symRawCurrCap_      = OSSymbol::withCStringNoCopy("AppleRawCurrentCapacity");
        symRawMaxCap_       = OSSymbol::withCStringNoCopy("AppleRawMaxCapacity");
        symNominalCap_      = OSSymbol::withCStringNoCopy("NominalChargeCapacity");
        symDesignCap_       = OSSymbol::withCStringNoCopy(kIOPMPSDesignCapacityKey);
        symAdapterDetails_  = OSSymbol::withCStringNoCopy(kIOPMPSAdapterDetailsKey);
        return true;
    }

    bool start(IOService *provider) override
    {
        if (!IOPMPowerSource::start(provider)) {
            return false;
        }

        uint32_t isQemu = 0u;
        (void)PE_parse_boot_argn("violin_qemu", &isQemu, sizeof(isQemu));
        qemuMode_ = (isQemu == 1u);

        if (!qemuMode_) {
            ensureI2c9PinmuxNonSecure();
            bool ok6  = busChg_.initFromAdt("/arm-io/i2c6", kPeriCrgI2c6Bit, "i2c6");
            bool ok9  = busFgSlave_.initFromAdt("/arm-io/i2c9", kPeriCrgI2c9Bit, "i2c9");
            bool ok20 = busFgMaster_.initFromAdt("/arm-io/i2c20", kPeriCrgI2c20Bit, "i2c20");
            kprintf("[XRING_BATT] buses init i2c6(sc)=%u i2c9(fg_s)=%u i2c20(fg_m)=%u\n",
                    ok6 ? 1u : 0u, ok9 ? 1u : 0u, ok20 ? 1u : 0u);
        }

        const OSSymbol *mfg = OSSymbol::withCString("Xiaomi");
        const OSSymbol *mod = OSSymbol::withCString("O81A_10610mAh");
        if (mfg) { setManufacturer(const_cast<OSSymbol *>(mfg)); mfg->release(); }
        if (mod) { setModel(const_cast<OSSymbol *>(mod)); mod->release(); }

        /* Populate initial state & updateStatus() BEFORE registerService() per IOPMPowerSource.h */
        pollOnce();

        workLoop_ = IOWorkLoop::workLoop();
        if (workLoop_) {
            pollTimer_ = IOTimerEventSource::timerEventSource(this, &XringBattery::onTimer);
            if (pollTimer_ && workLoop_->addEventSource(pollTimer_) == kIOReturnSuccess) {
                pollTimer_->setTimeoutMS(kPollIntervalMs);
            } else {
                OSSafeReleaseNULL(pollTimer_);
            }
        }

        registerService();
        xring_batt_ready = 1u;
        kprintf("[XRING_BATT] PASS: XringBattery IOPMPowerSource registered (qemu=%u soc=%u%% mv=%u fg=0x%x)\n",
                qemuMode_ ? 1u : 0u, xring_batt_soc, xring_batt_mv, xring_batt_fg_mask);
        return true;
    }

    void stop(IOService *provider) override
    {
        prepareReboot();
        if (pollTimer_) {
            if (workLoop_) {
                workLoop_->removeEventSource(pollTimer_);
            }
            OSSafeReleaseNULL(pollTimer_);
        }
        IOPMPowerSource::stop(provider);
    }

    void free(void) override
    {
        OSSafeReleaseNULL(workLoop_);
        OSSafeReleaseNULL(symFullyCharged_);
        OSSafeReleaseNULL(symTemperature_);
        OSSafeReleaseNULL(symInstantAmperage_);
        OSSafeReleaseNULL(symRawCurrCap_);
        OSSafeReleaseNULL(symRawMaxCap_);
        OSSafeReleaseNULL(symNominalCap_);
        OSSafeReleaseNULL(symDesignCap_);
        OSSafeReleaseNULL(symAdapterDetails_);
        IOPMPowerSource::free();
    }
};

OSDefineMetaClassAndStructors(XringBattery, IOPMPowerSource)

static XringBattery *gXringBattery = nullptr;

extern "C" void xring_battery_start(IOService *nub)
{
    if (gXringBattery != nullptr) return;
    uint32_t en = 0u;
    if (!PE_parse_boot_argn("xring-batt", &en, sizeof(en)) || en != 1u) {
        kprintf("[XRING_BATT] disabled (pass xring-batt=1 to enable)\n");
        return;
    }
    IOService *prov = nub ? nub : IOService::getPlatform();
    if (!prov) return;

    auto *dev = new XringBattery;
    if (!dev || !dev->init() || !dev->attach(prov) || !dev->start(prov)) {
        kprintf("[XRING_BATT] FAIL: XringBattery alloc/attach/start failed\n");
        if (dev) {
            dev->detach(prov);
            dev->release();
        }
        return;
    }
    gXringBattery = dev;
}

extern "C" void xring_battery_prepare_reboot(void)
{
    if (gXringBattery != nullptr) {
        gXringBattery->prepareReboot();
    }
}
