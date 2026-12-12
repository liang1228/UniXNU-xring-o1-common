// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringBatteryFastCharge.cpp — XRING O1 IOPMPowerSource + Staged Fast-Charge Driver
 *
 * Boot-arg gated stages (same sealed arm64e kernel):
 *   - xring-fc-stage=0 (default): Strictly READ-ONLY on all charger/TCPC/CP/FG chips.
 *   - xring-fc-stage=1: Safe SC6601A Buck (40s WDT, 14V VAC/VBUS OVP, JEITA derating,
 *       ADC_FREEZE live reads) + Standard USB-PD 3.0 Sink Fixed 9V (<= 9.5V ceiling,
 *       SC660X +4 CRC TX quirk, zero Hard-Reset PC USB-C coexistence, 32-entry offline
 *       charge-curve ring buffer, synchronous 5V teardown in prepareReboot()).
 *       ZERO writes to SC8585 charge pumps or GPIO_107/119/212 in Stage 1.
 *
 * PAC Safety: ZERO virtual method additions -> 100% vtable parity with IOPMPowerSource.cpo.
 */

#include "XringBattery.h"
#include "XringBatteryCore.h"
#include "XringBatteryV2FixCore.h"
#include "XringBuckCtrlCore.h"
#include "XringChargePumpCore.h"
#include "XringFastChargeCore.h"
#include "XringGpio.h"
#include "XringI2c.h"
#include "XringMiPpsAuthCore.h"
#include "XringPdSinkCore.h"
#include "XringPmic.h"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <kern/clock.h>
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
volatile int32_t  xring_batt_temp_centi_c = (-2147483647 - 1);
volatile uint32_t xring_batt_ext_conn = 0u;
volatile uint32_t xring_batt_v2_selftest_ok = 0u;
volatile uint32_t xring_fc_stage0_selftest_ok = 0u;
volatile uint32_t xring_fc_stage1_selftest_ok = 0u;
volatile uint32_t xring_fc_stage2_selftest_ok = 0u;
volatile uint32_t xring_fc_stage3_selftest_ok = 0u;
volatile uint32_t xring_fc_active_stage = 0u;
volatile uint32_t xring_fc_v2_selftest_ok = 0u;
volatile uint32_t xring_fc_raw_ext_pub = 0u;
volatile uint32_t xring_fc_v22_selftest_ok = 0u;
volatile uint32_t violin_knob_fc_usb_opt = 1u;
int xring_fc_v22_run_selftest_c(uint32_t *passed_out);
int xring_fc_v22_apply_knob(void);
size_t xring_fc_v22_format_diag(char *out, size_t cap);

size_t xring_charger_diag_snapshot_text(char *out, size_t cap);
size_t xring_fc_format_hb_line(char *out, size_t cap);
}

namespace {

constexpr uint32_t kPeriCrgI2c6Bit    = 6u;
constexpr uint32_t kPeriCrgI2c9Bit    = 9u;
constexpr uint32_t kPeriCrgI2c20Bit   = 14u; /* Verified in peri_crg.h (NOT bit 20!) */
constexpr uint32_t kBattPollMs        = 2000u;
constexpr uint32_t kPdFastPollMs      = 20u;
constexpr uint32_t kPdSteadyPollMs    = 250u;
constexpr uint32_t kWdtKickIntervalMs = 4000u;
constexpr uint32_t kHistIntervalMs    = 5000u;

struct Fc1DiagState {
    uint32_t selftest_ok;
    uint32_t active_stage;
    uint32_t ovp_ready_14v;
    uint32_t pd_state;
    uint32_t pd_contract_active;
    uint32_t pd_mv;
    uint32_t pd_ma;
    uint32_t pd_num_pdos;
    uint32_t pd_num_pps;
    uint32_t pd_rx_cnt;
    uint32_t pd_tx_cnt;
    uint32_t pd_tx_fail;
    uint32_t pd_hrst_cnt;
    uint32_t buck_reason;
    uint32_t buck_chg_en;
    uint32_t buck_iin_set;
    uint32_t buck_ichg_set;
    uint32_t buck_vbat_set;
    uint32_t buck_vindpm_set;
    uint32_t wdt_kicks;
    uint32_t i2c_err_streak;
    /* Stage 2: Dual SC8585 Charge Pump diagnostics */
    uint32_t fc2_selftest_ok;
    uint32_t cp_state;
    uint32_t cp_exit_reason;
    uint32_t cp_ratio;
    uint32_t cp_dual;
    uint32_t cp_vbusp_iso;
    uint32_t cp_vbus_mv;
    uint32_t cp_ibus_m_ma;
    uint32_t cp_ibus_s_ma;
    int32_t  cp_tdie_m_decic;
    int32_t  cp_tdie_s_decic;
    uint32_t cp_wdt_kicks;
    uint32_t cp_fault_m;
    uint32_t cp_fault_s;
    /* Stage 3: Xiaomi MiPPS 0x2717 + Dual bq27z561 Auth diagnostics */
    uint32_t fc3_selftest_ok;
    uint32_t mipps_state;
    uint32_t mipps_verified;
    uint32_t mipps_adapter_id;
    uint32_t mipps_caps_refreshed;
    uint32_t fg_auth_mask; /* bit0=master, bit1=slave */
    uint32_t ffc_authorized;
    /* FastCharge v2.2 PC USB-C diagnostic telemetry */
    uint32_t v22_selftest_ok;
    uint32_t usb_opt_enabled;
    uint32_t last_rp_ma;
    uint8_t  sc_stat2;
    uint8_t  sc_reg33_vindpm;
    uint8_t  sc_reg34_iindpm;
    uint8_t  sc_reg35_ico;
};

static volatile uint32_t gFc22ReapplyPending = 0u;

struct CombinedDiagCache {
    xring_charger_diag_cache_t batt;
    xring_fc_stage0_probe_t    fc0;
    Fc1DiagState               fc1;
    xring_fc_hist_ring_t       hist;
};

static volatile uint32_t gChargerDiagSeq = 0u;
static CombinedDiagCache gChargerDiag = {};

static uint32_t monotonicNowMs()
{
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return static_cast<uint32_t>(ns / 1000000ULL);
}

static void publishChargerDiagCache(const CombinedDiagCache &c)
{
    __atomic_add_fetch(&gChargerDiagSeq, 1u, __ATOMIC_ACQ_REL);
    gChargerDiag = c;
    __atomic_add_fetch(&gChargerDiagSeq, 1u, __ATOMIC_RELEASE);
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

static void ensureI2c9PinmuxNonSecure()
{
    uint64_t pa = 0u, sz = 0u;
    if (!lookupArmIoReg("/arm-io/peri-iom", &pa, &sz) || sz < 0x200u) return;
    if (!xring_peri_iom_offset_is_ns_safe(XRING_PERI_IOM_GPIO205_MUX) ||
        !xring_peri_iom_offset_is_ns_safe(XRING_PERI_IOM_GPIO206_MUX)) return;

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
    kprintf("[XRING_BATT] PERI_IOM I2C9 mux (0x%x,0x%x)->(0x%x,0x%x)\n",
            before205, before206, *m205, *m206);
    map->release();
}

static void samplePeriIomFcMuxRo(xring_fc_gpio_ro_t *out)
{
    out->mux_valid_mask = 0u;
    out->mux_g107 = 0u;
    out->mux_g119 = 0u;
    out->mux_g212 = 0u;

    uint64_t pa = 0u, sz = 0u;
    if (!lookupArmIoReg("/arm-io/peri-iom", &pa, &sz) || sz < 0x200u) return;
    if (!xring_peri_iom_offset_is_ns_safe(XRING_FC_PERI_IOM_GPIO107_MUX) ||
        !xring_peri_iom_offset_is_ns_safe(XRING_FC_PERI_IOM_GPIO119_MUX) ||
        !xring_peri_iom_offset_is_ns_safe(XRING_FC_PERI_IOM_GPIO212_MUX)) return;

    uint64_t mapSz = (sz > XRING_PERI_IOM_NS_LIMIT) ? XRING_PERI_IOM_NS_LIMIT : sz;
    OSSharedPtr<IOMemoryDescriptor> desc(
        IOMemoryDescriptor::withPhysicalAddress(pa, mapSz, kIODirectionInOut), OSNoRetain);
    if (!desc) return;
    IOMemoryMap *map = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
    if (!map) return;

    uintptr_t base = static_cast<uintptr_t>(map->getVirtualAddress());
    out->mux_g107 = *reinterpret_cast<volatile uint32_t *>(base + XRING_FC_PERI_IOM_GPIO107_MUX);
    out->mux_g119 = *reinterpret_cast<volatile uint32_t *>(base + XRING_FC_PERI_IOM_GPIO119_MUX);
    out->mux_g212 = *reinterpret_cast<volatile uint32_t *>(base + XRING_FC_PERI_IOM_GPIO212_MUX);
    __asm__ volatile("dsb ld" ::: "memory");
    out->mux_valid_mask = 0x07u;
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

static bool sampleSc6601a(XringI2cBus *bus, bool activeFreeze,
                          xring_sc6601a_sample_t *out, xring_fc_sc6601a_cfg_ro_t *cfgOut)
{
    memset(out, 0, sizeof(*out));
    if (cfgOut != nullptr) memset(cfgOut, 0, sizeof(*cfgOut));
    if (!bus || !bus->isReady()) return false;

    uint8_t devId = 0u, hkStat = 0u, chg0 = 0u, chg1 = 0u;
    if (!bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_DEV_ID, &devId)) return false;
    if (!xring_sc6601a_id_valid(devId)) return false;
    (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_INT_STAT, &hkStat);
    (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_CHG_INT_STAT0, &chg0);
    (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_CHG_INT_STAT1, &chg1);

    uint8_t adcCtrl0 = 0u;
    bool froze = false;
    if (activeFreeze && bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_ADC_CTRL, &adcCtrl0)) {
        if (bus->writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_ADC_CTRL,
                           static_cast<uint8_t>(adcCtrl0 | XRING_SC_ADC_EN_BIT | XRING_SC_ADC_FREEZE_BIT))) {
            froze = true;
        }
    }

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

    if (froze) {
        uint8_t unfrozen = static_cast<uint8_t>((adcCtrl0 & ~XRING_SC_ADC_FREEZE_BIT) | XRING_SC_ADC_EN_BIT);
        (void)bus->writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_ADC_CTRL, unfrozen);
    }

    out->dev_id = devId;
    out->hk_int_stat = hkStat;
    out->chg_stat0 = chg0;
    out->chg_stat1 = chg1;
    out->valid = true;

    if (cfgOut != nullptr) {
        (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VAC_VBUS_OVP, &cfgOut->reg04_ovp);
        (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_CTRL, &cfgOut->reg07_hk_ctrl);
        (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_CTRL2, &cfgOut->reg08_hk_ctrl2);
        (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_FLT_STAT, &cfgOut->reg0c_hk_flt);
        if (bus->readBlock(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_ADC_CTRL, b2, 2u)) {
            cfgOut->reg0f_adc_ctrl0 = b2[0];
            cfgOut->reg10_adc_ctrl1 = b2[1];
        }
        (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VBAT, &cfgOut->reg31_vbat);
        (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_ICHG_CC, &cfgOut->reg32_ichg);
        (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VINDPM, &cfgOut->reg33_vindpm);
        (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_IINDPM, &cfgOut->reg34_iindpm);
        (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_CHG_CTRL, &cfgOut->reg3c_chg_ctrl);
        (void)bus->readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_CHG_FLT_STAT, &cfgOut->reg50_chg_flt);
        cfgOut->valid = true;
    }
    return true;
}

static bool sampleTcpcRo(XringI2cBus *bus, xring_fc_tcpc_ro_t *out, uint32_t *abortOut)
{
    memset(out, 0, sizeof(*out));
    if (abortOut != nullptr) *abortOut = 0u;
    if (!bus || !bus->isReady()) return false;

    uint16_t vid = 0u, pid = 0u;
    if (!bus->readWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_VID, &vid)) {
        if (abortOut != nullptr) *abortOut = bus->lastAbortSource();
        return false;
    }
    if (!bus->readWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_PID, &pid)) {
        if (abortOut != nullptr) *abortOut = bus->lastAbortSource();
        return false;
    }
    out->vid = vid;
    out->pid = pid;
    (void)bus->readWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_DID, &out->did);
    (void)bus->readWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_TYPEC_REV, &out->typec_rev);
    (void)bus->readWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_PD_REV, &out->pd_rev);
    (void)bus->readWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT, &out->alert);
    (void)bus->readWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT_MASK, &out->alert_mask);
    (void)bus->readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_TCPC_CTRL, &out->tcpc_ctrl);
    (void)bus->readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ROLE_CTRL, &out->role_ctrl);
    (void)bus->readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_POWER_CTRL, &out->power_ctrl);
    (void)bus->readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_CC_STATUS, &out->cc_status);
    (void)bus->readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_POWER_STATUS, &out->power_status);
    (void)bus->readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_FAULT_STATUS, &out->fault_status);
    (void)bus->readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_MSG_HDR_INFO, &out->msg_hdr_info);
    (void)bus->readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_RX_DETECT, &out->rx_detect);
    out->valid = xring_fc_tcpc_id_valid(vid, pid);
    return out->valid;
}

static bool sampleSc8585Ro(XringI2cBus *bus, uint8_t addr7, xring_fc_cp_ro_t *out, uint32_t *abortOut)
{
    memset(out, 0, sizeof(*out));
    out->addr7 = addr7;
    if (abortOut != nullptr) *abortOut = 0u;
    if (!bus || !bus->isReady()) return false;

    uint8_t devId = 0u;
    if (!bus->readReg8(addr7, XRING_CP_REG_DEV_ID, &devId)) {
        if (abortOut != nullptr) *abortOut = bus->lastAbortSource();
        return false;
    }
    out->dev_id = devId;
    if (!xring_fc_cp_id_valid(devId)) return false;

    (void)bus->readReg8(addr7, XRING_CP_REG_BAT_OVP, &out->reg01_bat_ovp);
    (void)bus->readReg8(addr7, XRING_CP_REG_USB_OVP, &out->reg03_usb_ovp);
    (void)bus->readReg8(addr7, XRING_CP_REG_BUS_OVP, &out->reg05_bus_ovp);
    (void)bus->readReg8(addr7, XRING_CP_REG_BUS_OCP, &out->reg06_bus_ocp);
    (void)bus->readReg8(addr7, XRING_CP_REG_STAT0, &out->reg0a_stat0);
    (void)bus->readReg8(addr7, XRING_CP_REG_CTRL0, &out->reg0b_ctrl0);
    (void)bus->readReg8(addr7, XRING_CP_REG_FSW, &out->reg0c_fsw);
    (void)bus->readReg8(addr7, XRING_CP_REG_WDT_SS, &out->reg0d_wdt);
    (void)bus->readReg8(addr7, XRING_CP_REG_MODE, &out->reg0e_mode);
    (void)bus->readReg8(addr7, XRING_CP_REG_OVPGATE_STAT, &out->reg0f_ovpgate);
    (void)bus->readReg8(addr7, XRING_CP_REG_INSERT_STAT, &out->reg10_insert);
    (void)bus->readReg8(addr7, XRING_CP_REG_FLT_FLAG, &out->reg13_flt);
    (void)bus->readReg8(addr7, XRING_CP_REG_ADC_CTRL, &out->reg15_adc_ctrl);

    uint8_t b2[2] = {};
    if (bus->readBlock(addr7, XRING_CP_REG_ADC_IBUS_H, b2, 2u)) {
        out->raw_ibus_be = static_cast<uint16_t>((static_cast<uint16_t>(b2[0]) << 8) | b2[1]);
    }
    if (bus->readBlock(addr7, XRING_CP_REG_ADC_VBUS_H, b2, 2u)) {
        out->raw_vbus_be = static_cast<uint16_t>((static_cast<uint16_t>(b2[0]) << 8) | b2[1]);
    }
    if (bus->readBlock(addr7, XRING_CP_REG_ADC_VUSB_H, b2, 2u)) {
        out->raw_vusb_be = static_cast<uint16_t>((static_cast<uint16_t>(b2[0]) << 8) | b2[1]);
    }
    if (bus->readBlock(addr7, XRING_CP_REG_ADC_VBAT_H, b2, 2u)) {
        out->raw_vbat_be = static_cast<uint16_t>((static_cast<uint16_t>(b2[0]) << 8) | b2[1]);
    }
    if (bus->readBlock(addr7, XRING_CP_REG_ADC_TDIE_H, b2, 2u)) {
        out->raw_tdie_be = static_cast<uint16_t>((static_cast<uint16_t>(b2[0]) << 8) | b2[1]);
    }
    out->valid = true;
    return true;
}

static void sampleFcGpiosRo(xring_fc_gpio_ro_t *out)
{
    memset(out, 0, sizeof(*out));
    out->banks_ready_count = xring_gpio_banks_ready;
    out->banks_ready_mask = xring_gpio_banks_mask;

    uint32_t v = 0u;
    if (xring_gpio_read_bank_bit(XRING_FC_GPIO_CP_M_NLPM_BANK, XRING_FC_GPIO_CP_M_NLPM_BIT, &v)) {
        out->g107_cp_m_nlpm = static_cast<uint8_t>(v & 1u);
        out->valid_bits_mask |= (1u << 0);
    }
    if (xring_gpio_read_bank_bit(XRING_FC_GPIO_CP_S_NLPM_BANK, XRING_FC_GPIO_CP_S_NLPM_BIT, &v)) {
        out->g119_cp_s_nlpm = static_cast<uint8_t>(v & 1u);
        out->valid_bits_mask |= (1u << 1);
    }
    if (xring_gpio_read_bank_bit(XRING_FC_GPIO_VBUSP_BANK, XRING_FC_GPIO_VBUSP_BIT, &v)) {
        out->g212_vbusp = static_cast<uint8_t>(v & 1u);
        out->valid_bits_mask |= (1u << 2);
    }
    if (xring_gpio_read_bank_bit(XRING_FC_GPIO_TCPC_INT_BANK, XRING_FC_GPIO_TCPC_INT_BIT, &v)) {
        out->g071_tcpc_int = static_cast<uint8_t>(v & 1u);
        out->valid_bits_mask |= (1u << 3);
    }
    if (xring_gpio_read_bank_bit(XRING_FC_GPIO_SC6601A_INT_BANK, XRING_FC_GPIO_SC6601A_INT_BIT, &v)) {
        out->g072_sc_int = static_cast<uint8_t>(v & 1u);
        out->valid_bits_mask |= (1u << 4);
    }
    if (xring_gpio_read_bank_bit(XRING_FC_GPIO_CP_M_INT_BANK, XRING_FC_GPIO_CP_M_INT_BIT, &v)) {
        out->g047_cp_m_int = static_cast<uint8_t>(v & 1u);
        out->valid_bits_mask |= (1u << 5);
    }
    if (xring_gpio_read_bank_bit(XRING_FC_GPIO_CP_S_INT_BANK, XRING_FC_GPIO_CP_S_INT_BIT, &v)) {
        out->g002_cp_s_int = static_cast<uint8_t>(v & 1u);
        out->valid_bits_mask |= (1u << 6);
    }
    (void)xring_gpio_read_bank_regs(XRING_FC_GPIO_VBUSP_BANK, &out->g6_ddr, nullptr, nullptr, &out->g6_ext);
    samplePeriIomFcMuxRo(out);
}

static size_t appendFc1DiagText(const Fc1DiagState &s, char *out, size_t cap, size_t pos)
{
    xring_cdiag_puts(out, cap, &pos, "fc1: stg=");
    xring_cdiag_putu(out, cap, &pos, s.active_stage);
    xring_cdiag_puts(out, cap, &pos, " st=");
    xring_cdiag_putu(out, cap, &pos, s.selftest_ok);
    xring_cdiag_puts(out, cap, &pos, " ovp14=");
    xring_cdiag_putu(out, cap, &pos, s.ovp_ready_14v);
    xring_cdiag_puts(out, cap, &pos, " pd_st=");
    xring_cdiag_putu(out, cap, &pos, s.pd_state);
    xring_cdiag_puts(out, cap, &pos, " pd_ok=");
    xring_cdiag_putu(out, cap, &pos, s.pd_contract_active);
    xring_cdiag_puts(out, cap, &pos, " pd=");
    xring_cdiag_putu(out, cap, &pos, s.pd_mv);
    xring_cdiag_puts(out, cap, &pos, "mV/");
    xring_cdiag_putu(out, cap, &pos, s.pd_ma);
    xring_cdiag_puts(out, cap, &pos, "mA pdos=");
    xring_cdiag_putu(out, cap, &pos, s.pd_num_pdos);
    xring_cdiag_puts(out, cap, &pos, "(pps=");
    xring_cdiag_putu(out, cap, &pos, s.pd_num_pps);
    xring_cdiag_puts(out, cap, &pos, ") rx=");
    xring_cdiag_putu(out, cap, &pos, s.pd_rx_cnt);
    xring_cdiag_puts(out, cap, &pos, " tx=");
    xring_cdiag_putu(out, cap, &pos, s.pd_tx_cnt);
    xring_cdiag_puts(out, cap, &pos, "/");
    xring_cdiag_putu(out, cap, &pos, s.pd_tx_fail);
    xring_cdiag_puts(out, cap, &pos, " hrst=");
    xring_cdiag_putu(out, cap, &pos, s.pd_hrst_cnt);
    xring_cdiag_puts(out, cap, &pos, "\nfc1_buck: en=");
    xring_cdiag_putu(out, cap, &pos, s.buck_chg_en);
    xring_cdiag_puts(out, cap, &pos, " rsn=");
    xring_cdiag_putu(out, cap, &pos, s.buck_reason);
    xring_cdiag_puts(out, cap, &pos, " iin=");
    xring_cdiag_putu(out, cap, &pos, s.buck_iin_set);
    xring_cdiag_puts(out, cap, &pos, " ichg=");
    xring_cdiag_putu(out, cap, &pos, s.buck_ichg_set);
    xring_cdiag_puts(out, cap, &pos, " vbat=");
    xring_cdiag_putu(out, cap, &pos, s.buck_vbat_set);
    xring_cdiag_puts(out, cap, &pos, " vindpm=");
    xring_cdiag_putu(out, cap, &pos, s.buck_vindpm_set);
    xring_cdiag_puts(out, cap, &pos, " wdt_k=");
    xring_cdiag_putu(out, cap, &pos, s.wdt_kicks);
    xring_cdiag_puts(out, cap, &pos, " i2c_err=");
    xring_cdiag_putu(out, cap, &pos, s.i2c_err_streak);
    xring_cdiag_puts(out, cap, &pos, "\nfc2_cp: st_ok=");
    xring_cdiag_putu(out, cap, &pos, s.fc2_selftest_ok);
    xring_cdiag_puts(out, cap, &pos, " cp_st=");
    xring_cdiag_putu(out, cap, &pos, s.cp_state);
    xring_cdiag_puts(out, cap, &pos, " exit=");
    xring_cdiag_putu(out, cap, &pos, s.cp_exit_reason);
    xring_cdiag_puts(out, cap, &pos, " r=");
    xring_cdiag_putu(out, cap, &pos, s.cp_ratio);
    xring_cdiag_puts(out, cap, &pos, " dual=");
    xring_cdiag_putu(out, cap, &pos, s.cp_dual);
    xring_cdiag_puts(out, cap, &pos, " iso=");
    xring_cdiag_putu(out, cap, &pos, s.cp_vbusp_iso);
    xring_cdiag_puts(out, cap, &pos, " vb=");
    xring_cdiag_putu(out, cap, &pos, s.cp_vbus_mv);
    xring_cdiag_puts(out, cap, &pos, " ib=(");
    xring_cdiag_putu(out, cap, &pos, s.cp_ibus_m_ma);
    xring_cdiag_puts(out, cap, &pos, ",");
    xring_cdiag_putu(out, cap, &pos, s.cp_ibus_s_ma);
    xring_cdiag_puts(out, cap, &pos, ") tdie=(");
    xring_cdiag_puti(out, cap, &pos, s.cp_tdie_m_decic);
    xring_cdiag_puts(out, cap, &pos, ",");
    xring_cdiag_puti(out, cap, &pos, s.cp_tdie_s_decic);
    xring_cdiag_puts(out, cap, &pos, ") wdt_k=");
    xring_cdiag_putu(out, cap, &pos, s.cp_wdt_kicks);
    xring_cdiag_puts(out, cap, &pos, " flt=(0x");
    xring_cdiag_putx(out, cap, &pos, s.cp_fault_m);
    xring_cdiag_puts(out, cap, &pos, ",0x");
    xring_cdiag_putx(out, cap, &pos, s.cp_fault_s);
    xring_cdiag_puts(out, cap, &pos, ")\nfc3_auth: st_ok=");
    xring_cdiag_putu(out, cap, &pos, s.fc3_selftest_ok);
    xring_cdiag_puts(out, cap, &pos, " mi_st=");
    xring_cdiag_putu(out, cap, &pos, s.mipps_state);
    xring_cdiag_puts(out, cap, &pos, " mi_ok=");
    xring_cdiag_putu(out, cap, &pos, s.mipps_verified);
    xring_cdiag_puts(out, cap, &pos, " adp_id=0x");
    xring_cdiag_putx(out, cap, &pos, s.mipps_adapter_id);
    xring_cdiag_puts(out, cap, &pos, " cap_ref=");
    xring_cdiag_putu(out, cap, &pos, s.mipps_caps_refreshed);
    xring_cdiag_puts(out, cap, &pos, " fg_auth=0x");
    xring_cdiag_putx(out, cap, &pos, s.fg_auth_mask);
    xring_cdiag_puts(out, cap, &pos, " ffc=");
    xring_cdiag_putu(out, cap, &pos, s.ffc_authorized);
    xring_cdiag_puts(out, cap, &pos, "\nfc22_usb: opt=");
    xring_cdiag_putu(out, cap, &pos, s.usb_opt_enabled);
    xring_cdiag_puts(out, cap, &pos, " st=");
    xring_cdiag_putu(out, cap, &pos, s.v22_selftest_ok);
    xring_cdiag_puts(out, cap, &pos, " rp=");
    xring_cdiag_putu(out, cap, &pos, s.last_rp_ma);
    xring_cdiag_puts(out, cap, &pos, " s2=0x");
    xring_cdiag_putx(out, cap, &pos, s.sc_stat2);
    xring_cdiag_puts(out, cap, &pos, " r33=0x");
    xring_cdiag_putx(out, cap, &pos, s.sc_reg33_vindpm);
    xring_cdiag_puts(out, cap, &pos, " r35=0x");
    xring_cdiag_putx(out, cap, &pos, s.sc_reg35_ico);
    xring_cdiag_puts(out, cap, &pos, "\n");
    out[pos] = '\0';
    return pos;
}

} // namespace

class XringBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(XringBattery)

    IOWorkLoop *workLoop_ = nullptr;
    IOTimerEventSource *pollTimer_ = nullptr;
    IOLock *fcLock_ = nullptr;
    XringI2cBus busChg_;
    XringI2cBus busFgMaster_;
    XringI2cBus busFgSlave_;
    bool qemuMode_ = false;
    bool stopping_ = false;
    bool fc1HwInited_ = false;
    bool ovpReady14v_ = false;
    bool lastSinkAttached_ = false;
    bool lastVbusPresent_ = false;
    uint32_t sampleCount_ = 0u;
    uint32_t fcStageCfg_ = 0u;
    uint32_t fcProbeCount_ = 0u;
    uint32_t lastBattPollMs_ = 0u;
    uint32_t lastWdtKickMs_ = 0u;
    uint32_t lastHistPushMs_ = 0u;
    uint32_t wdtKicks_ = 0u;
    uint32_t i2cErrStreak_ = 0u;
    uint32_t lastRpMa_ = 0u;
    xring_pd_sink_ctx_t pdCtx_ = {};
    xring_buck_target_t lastBuckTarget_ = {};
    xring_battery_snapshot_t lastBattSnap_ = {};
    CombinedDiagCache diagScratch_ = {};

    /* Stage 2: Dual SC8585 Charge Pump state */
    xring_cp_ctrl_t cpCtrl_ = {};
    xring_sc8585_adc_t lastCpAdcM_ = {};
    xring_sc8585_adc_t lastCpAdcS_ = {};
    uint32_t lastCpStepMs_ = 0u;
    uint32_t lastCpFaultM_ = 0u;
    uint32_t lastCpFaultS_ = 0u;
    uint32_t cpI2cErrStreak_ = 0u;
    uint32_t lastFgVbatMaxMv_ = 4000u;
    uint32_t lastFgMasterVbatMv_ = 4000u;
    uint32_t lastFgSlaveVbatMv_ = 4000u;
    int32_t  lastFgMasterTempDeciC_ = 250;
    int32_t  lastFgSlaveTempDeciC_ = 250;
    int32_t  lastFgTbatMinDeciC_ = 250;
    int32_t  lastFgTbatMaxDeciC_ = 250;
    uint8_t  seenFgMask_ = 0u;
    bool     lastFgDualValid_ = false;
    uint32_t lastFixed9vReqMs_ = 0u;
    uint8_t  lastScStat2_ = 0u;
    uint8_t  lastScReg35Ico_ = 0u;
    bool     cpNlpmActive_ = false;
    bool     cpHwPrepared_ = false;
    bool     cpSuspendBuck_ = false;
    bool     lastCpMasterEn_ = false;
    bool     lastCpSlaveEn_ = false;
    bool     lastVbuspHi_ = false;
    bool     lastDataRoleDfp_ = false;

    /* Stage 3: Xiaomi MiPPS 0x2717 + Dual bq27z561 Auth state */
    xring_mipps_auth_ctx_t mippsAuth_ = {};
    uint32_t fgAuthMask_ = 0u;       /* bit0=master, bit1=slave */
    uint8_t  fgAuthPhase_ = 0u;      /* 0=idle, 1=sent, 2=done */
    uint8_t  fgAuthAttempts_ = 0u;
    uint32_t fgAuthSentMs_ = 0u;
    uint8_t  fgAuthChalM_[32] = {};
    uint8_t  fgAuthChalS_[32] = {};

    const OSSymbol *symFullyCharged_ = nullptr;
    const OSSymbol *symRawExtConn_ = nullptr;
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
        if (symRawExtConn_) {
            setPSProperty(symRawExtConn_, snap.external_connected ? kOSBooleanTrue : kOSBooleanFalse);
            __atomic_store_n(&xring_fc_raw_ext_pub, 1u, __ATOMIC_RELEASE);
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
                    const char *descStr = "usb charger";
                    if (fcStageCfg_ >= 3u && mippsAuth_.adapter_verified) {
                        descStr = "xiaomi 120w mipps charger";
                    } else if (fcStageCfg_ >= 2u && cpCtrl_.state == XRING_CP_ST_REGULATE) {
                        descStr = "usb-c pps fast charger";
                    } else if (fcStageCfg_ >= 1u && pdCtx_.contract_active) {
                        descStr = "usb-c pd charger";
                    } else if (fcStageCfg_ >= 1u && lastRpMa_ >= 3000u && __atomic_load_n(&violin_knob_fc_usb_opt, __ATOMIC_ACQUIRE) != 0u) {
                        descStr = "usb-c 3a charger";
                    } else if (fcStageCfg_ >= 1u && lastRpMa_ >= 1500u && __atomic_load_n(&violin_knob_fc_usb_opt, __ATOMIC_ACQUIRE) != 0u) {
                        descStr = "usb-c 1.5a charger";
                    }
                    OSNumber *w = OSNumber::withNumber(snap.adapter_watts, 32u);
                    OSNumber *v = OSNumber::withNumber(snap.adapter_mv, 32u);
                    OSNumber *a = OSNumber::withNumber(snap.adapter_ma, 32u);
                    OSNumber *fc = OSNumber::withNumber(0xE000400AuLL, 32u);
                    OSString *desc = OSString::withCString(descStr);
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
        xring_batt_temp_centi_c = snap.temp_centi_c;
        xring_batt_ext_conn = snap.external_connected ? 1u : 0u;
    }

    /* Stage 1: SC660X TCPC transmit helper (enforces verified +4 CRC byte layout). */
    bool tcpcTransmitFrame(const xring_pd_tx_frame_t &tx)
    {
        if (!tx.has_tx || tx.tx_len < 3u || tx.tx_len > sizeof(tx.tx_buf)) {
            return false;
        }
        if (!busChg_.writeBlock(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_TX_BYTE_CNT, tx.tx_buf, tx.tx_len)) {
            return false;
        }
        return busChg_.writeReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_TRANSMIT, tx.transmit_reg);
    }

    /* Keep dual SC8585 out of LPM (nlpm=1, sc8581.c:2429) and program input USB_OVP + OVPGATE
     * BEFORE requesting PD > 5V so Master SC8585 POR default (7.5V) never trips OVPGATE! */
    __attribute__((noinline)) bool ensureCpInputPathSafe(uint32_t usbOvpMv)
    {
        if (qemuMode_) return false;
        bool woke = false;
        if (xring_gpio_bank_is_ready(XRING_FC_GPIO_CP_M_NLPM_BANK)) {
            (void)xring_gpio_set_bank_bit_output(XRING_FC_GPIO_CP_M_NLPM_BANK, XRING_FC_GPIO_CP_M_NLPM_BIT, true);
            woke = true;
        }
        if (xring_gpio_bank_is_ready(XRING_FC_GPIO_CP_S_NLPM_BANK)) {
            (void)xring_gpio_set_bank_bit_output(XRING_FC_GPIO_CP_S_NLPM_BANK, XRING_FC_GPIO_CP_S_NLPM_BIT, true);
            woke = true;
        }
        if (woke && !cpNlpmActive_) {
            cpNlpmActive_ = true;
            IOSleep(5);
        }

        uint8_t wantUovp = xring_sc8585_encode_usb_ovp(usbOvpMv); /* 0x03 = 14V, 20ms dg */
        uint8_t busOut21 = xring_sc8585_encode_bus_out_ovp(2u, XRING_O81A_CP_BUS_OVP_2_1_MV, XRING_O81A_CP_OUT_OVP_MV);
        bool masterOk = false;
        if (busFgMaster_.isReady()) {
            uint8_t devId = 0u, uovpRb = 0u, ctrl1 = 0u;
            if (busFgMaster_.readReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_DEV_ID, &devId) &&
                devId == XRING_SC8585_DEV_ID) {
                (void)busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_USB_OVP, wantUovp);
                (void)busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_WPC_OVP,
                                             xring_sc8585_encode_usb_ovp(XRING_O81A_CP_WPC_OVP_MV));
                (void)busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_BUS_OUT_OVP, busOut21);
                (void)busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_CTRL4_MODE, XRING_SC8585_MODE_2_1);
                /* Preserve CHG_EN=0 while ensuring ACDRV_MANUAL + OVPGATE_EN = 0x28 (sc8581.c:1625) */
                if (!busFgMaster_.readReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_CTRL1, &ctrl1)) ctrl1 = 0u;
                uint8_t wantC1 = static_cast<uint8_t>((ctrl1 & XRING_SC8585_CTRL1_CHG_EN) |
                                                      XRING_SC8585_CTRL1_ACDRV_MANUAL |
                                                      XRING_SC8585_CTRL1_OVPGATE_EN);
                (void)busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_CTRL1, wantC1);
                if (busFgMaster_.readReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_USB_OVP, &uovpRb)) {
                    masterOk = ((uovpRb & 0x0Fu) == (wantUovp & 0x0Fu));
                }
            }
        }
        if (busFgSlave_.isReady()) {
            uint8_t devId = 0u, ctrl1 = 0u;
            if (busFgSlave_.readReg8(XRING_SC8585_SLAVE_ADDR7, XRING_SC8585_REG_DEV_ID, &devId) &&
                devId == XRING_SC8585_DEV_ID) {
                (void)busFgSlave_.writeReg8(XRING_SC8585_SLAVE_ADDR7, XRING_SC8585_REG_USB_OVP, wantUovp);
                (void)busFgSlave_.writeReg8(XRING_SC8585_SLAVE_ADDR7, XRING_SC8585_REG_BUS_OUT_OVP, busOut21);
                (void)busFgSlave_.writeReg8(XRING_SC8585_SLAVE_ADDR7, XRING_SC8585_REG_CTRL4_MODE, XRING_SC8585_MODE_2_1);
                if (!busFgSlave_.readReg8(XRING_SC8585_SLAVE_ADDR7, XRING_SC8585_REG_CTRL1, &ctrl1)) ctrl1 = 0u;
                uint8_t wantC1 = static_cast<uint8_t>((ctrl1 & XRING_SC8585_CTRL1_CHG_EN) |
                                                      XRING_SC8585_CTRL1_ACDRV_MANUAL |
                                                      XRING_SC8585_CTRL1_WPCGATE_EN |
                                                      XRING_SC8585_CTRL1_OVPGATE_EN);
                (void)busFgSlave_.writeReg8(XRING_SC8585_SLAVE_ADDR7, XRING_SC8585_REG_CTRL1, wantC1);
            }
        }
        return masterOk;
    }

    /* Stage 1: Passive-safe SC6601A Buck + SC8585 OVPGATE + SC660X TCPC hardware initialization. */
    void initStage1Hardware(uint32_t nowMs)
    {
        if (fc1HwInited_ || qemuMode_ || !busChg_.isReady()) return;
        fc1HwInited_ = true;

        /* 1. SC6601A: Arm 40s hardware watchdog FIRST, disable ICO, raise VAC/VBUS OVP to 14V/14V, enable ADC */
        uint8_t hk07 = 0u, ico35 = 0u, ovpRb = 0u;
        bool scOvpOk = false;
        if (busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_CTRL, &hk07)) {
            uint8_t new07 = xring_sc6601a_encode_hk_ctrl_wdt(hk07, XRING_SC_WDT_40S, true);
            if (busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_CTRL, new07)) {
                wdtKicks_++;
                lastWdtKickMs_ = nowMs;
            }
        }
        if (busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_ICO_CTRL, &ico35)) {
            (void)busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_ICO_CTRL,
                                    static_cast<uint8_t>(ico35 & ~(1u << 6)));
        }
        uint8_t wantOvp = xring_sc6601a_encode_ovp(14000u, 14000u); /* 0x43 */
        (void)busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VAC_VBUS_OVP, wantOvp);
        if (busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VAC_VBUS_OVP, &ovpRb)) {
            scOvpOk = (ovpRb == wantOvp);
        }
        uint8_t adcPair[2] = { XRING_SC_ADC_EN_BIT, XRING_SC_ADC_CH_DIS_TSBAT_ONLY };
        (void)busChg_.writeBlock(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_ADC_CTRL, adcPair, 2u);

        /* 1b. Dual SC8585: Wake NLPM=1 & set Master USB_OVP=14V + OVPGATE=ON (CHG_EN=0) */
        bool cpOvpOk = ensureCpInputPathSafe(14000u);
        ovpReady14v_ = scOvpOk && cpOvpOk;

        /* 2. SC660X TCPC: Passive-safe setup (ZERO SW reset, ZERO DRP toggle, preserve Rd/Rd!) */
        uint8_t cc = 0u, pwr = 0u, ctrl = 0u, role = 0u;
        bool tcpcOk = busChg_.readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_CC_STATUS, &cc) &&
                      busChg_.readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_POWER_STATUS, &pwr) &&
                      busChg_.readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_TCPC_CTRL, &ctrl) &&
                      busChg_.readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ROLE_CTRL, &role);
        if (tcpcOk) {
            uint8_t pol = xring_fc_tcpc_polarity(cc, ctrl);
            if (pol == 1u || pol == 2u) {
                uint8_t wantOrient = (pol == 2u) ? 1u : 0u;
                if ((ctrl & 1u) != wantOrient) {
                    (void)busChg_.writeReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_TCPC_CTRL,
                                            static_cast<uint8_t>((ctrl & ~1u) | wantOrient));
                }
            }
            /* Only set Rd/Rd if not already 0x0A and not attached (never glitch active USB!) */
            if (role != 0x0Au && !xring_fc_tcpc_sink_attached(cc)) {
                (void)busChg_.writeReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ROLE_CTRL, 0x0Au);
            }
            (void)busChg_.writeReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_MSG_HDR_INFO,
                                    XRING_TCPCI_MSG_HDR_SNK_UFP_PD20);
            (void)busChg_.writeWord16LE(XRING_SC660X_TCPC_ADDR7, 0x52u, 0x0000u);
            /* Clear stale alerts EXCEPT RX_STATUS (handled immediately on first poll) */
            (void)busChg_.writeWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT,
                                        static_cast<uint16_t>(0xFFFFu & ~XRING_TCPCI_ALERT_RX_STATUS));
            (void)busChg_.writeReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_RX_DETECT,
                                    XRING_TCPCI_RX_DETECT_SOP_HRST);
        }

        kprintf("[XRING_FC1] hw_init ovp14=%u(sc=%u/0x%02x,cp=%u) wdt=40s tcpc_ok=%u cc=0x%02x pwr=0x%02x role=0x%02x\n",
                ovpReady14v_ ? 1u : 0u, scOvpOk ? 1u : 0u, ovpRb, cpOvpOk ? 1u : 0u,
                tcpcOk ? 1u : 0u, cc, pwr, role);
    }

    /* Stage 1: Kick SC6601A 40s WDT and apply Buck target registers safely. */
    void applyStage1BuckPolicy(uint32_t nowMs, bool forceApply)
    {
        if (fcStageCfg_ < 1u || qemuMode_ || !busChg_.isReady()) return;

        bool vbusPresent = lastVbusPresent_ ||
                           ((diagScratch_.batt.sc_hk & (XRING_SC_HK_VBUS_PRESENT | XRING_SC_HK_VAC_PRESENT)) != 0u);
        uint32_t vbatMv = (lastBattSnap_.voltage_mv >= 2500u) ? lastBattSnap_.voltage_mv : 4000u;
        int32_t tempCC = (lastBattSnap_.fg_mask != 0u) ? lastBattSnap_.temp_centi_c : 2500;
        if (seenFgMask_ != 0u && (lastFgTbatMaxDeciC_ * 10) > tempCC) {
            tempCC = lastFgTbatMaxDeciC_ * 10;
        }

        bool usbOpt = (__atomic_load_n(&violin_knob_fc_usb_opt, __ATOMIC_ACQUIRE) != 0u);
        xring_buck_target_t want = {};
        xring_buck_compute_policy_ex(vbusPresent, vbatMv, tempCC,
                                     pdCtx_.contract_active, pdCtx_.contract_mv, pdCtx_.contract_ma,
                                     lastRpMa_, i2cErrStreak_, cpSuspendBuck_, usbOpt, &want);
        if (usbOpt && want.chg_enable) {
            want.vindpm_mv = xring_buck_v22_apply_vindpm_hyst(vbatMv, want.vindpm_mv, lastBuckTarget_.vindpm_mv);
        }

        bool needKick = (nowMs - lastWdtKickMs_) >= kWdtKickIntervalMs;
        bool changed = forceApply ||
                       (want.chg_enable != lastBuckTarget_.chg_enable) ||
                       (want.iindpm_ma != lastBuckTarget_.iindpm_ma) ||
                       (want.ichg_ma != lastBuckTarget_.ichg_ma) ||
                       (want.vbat_reg_mv != lastBuckTarget_.vbat_reg_mv) ||
                       (want.vindpm_mv != lastBuckTarget_.vindpm_mv) ||
                       (want.reason != lastBuckTarget_.reason);

        if (!needKick && !changed) return;

        bool ok = true;
        /* Always refresh 40s WDT first */
        uint8_t hk07 = 0u;
        if (busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_CTRL, &hk07)) {
            uint8_t new07 = xring_sc6601a_encode_hk_ctrl_wdt(hk07, want.wdt_code, true);
            ok = ok && busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_CTRL, new07);
            if (ok) {
                wdtKicks_++;
                lastWdtKickMs_ = nowMs;
            }
        } else {
            ok = false;
        }

        if (ok && changed) {
            uint8_t ovpCode = xring_sc6601a_encode_ovp(want.vac_ovp_mv, want.vbus_ovp_mv);
            ok = ok && busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VAC_VBUS_OVP, ovpCode);

            uint8_t r31 = 0u, r33 = 0u, r3c = 0u;
            if (ok && busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VBAT, &r31)) {
                ok = ok && busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VBAT,
                                             xring_sc6601a_encode_vbat(want.vbat_reg_mv, r31));
            }
            if (ok && busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VINDPM, &r33)) {
                ok = ok && busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VINDPM,
                                             xring_sc6601a_encode_vindpm(want.vindpm_mv, r33));
            }
            if (ok) {
                ok = ok && busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_IINDPM,
                                             xring_sc6601a_encode_iindpm(want.iindpm_ma));
                ok = ok && busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_ICHG_CC,
                                             xring_sc6601a_encode_ichg(want.ichg_ma));
            }
            if (ok && busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_CHG_CTRL, &r3c)) {
                ok = ok && busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_CHG_CTRL,
                                             xring_sc6601a_encode_chg_ctrl(r3c, want.chg_enable, want.hiz_enable));
            }
            if (ok) {
                kprintf("[XRING_FC1] buck_apply en=%u rsn=%u iin=%umA ichg=%umA vbat=%umV vindpm=%umV pd=%u(%umV/%umA) rp=%umA opt=%u\n",
                        want.chg_enable ? 1u : 0u, static_cast<unsigned>(want.reason),
                        want.iindpm_ma, want.ichg_ma, want.vbat_reg_mv, want.vindpm_mv,
                        pdCtx_.contract_active ? 1u : 0u, pdCtx_.contract_mv, pdCtx_.contract_ma, lastRpMa_,
                        usbOpt ? 1u : 0u);
                lastBuckTarget_ = want;
            }
        }

        if (ok) {
            i2cErrStreak_ = 0u;
        } else {
            i2cErrStreak_++;
            kprintf("[XRING_FC1] WARN: SC6601A I2C err streak=%u abrt=0x%x\n",
                    i2cErrStreak_, busChg_.lastAbortSource());
        }
    }

    void dumpRecentHistory(const char *tag, uint32_t maxRows)
    {
        uint32_t cnt = xring_fc_hist_count(&diagScratch_.hist);
        if (cnt == 0u) return;
        uint32_t startI = (cnt > maxRows) ? (cnt - maxRows) : 0u;
        kprintf("[XRING_FC1_HIST] %s total=%u showing=%u\n", tag, diagScratch_.hist.total_written, cnt - startI);
        for (uint32_t i = startI; i < cnt; ++i) {
            const xring_fc_hist_entry_t *e = xring_fc_hist_get_oldest(&diagScratch_.hist, i);
            if (!e) continue;
            kprintf("[XRING_FC1_HIST] t=%us pd=%u(%u/%u) vb=%u ib=%u bat=%umV/%dmA soc=%u%% T=%d set=%u/%u\n",
                    e->uptime_s, e->pd_state, e->pd_mv, e->pd_ma, e->sc_vbus_mv, e->sc_ibus_ma,
                    e->batt_mv, static_cast<int>(e->batt_ma), e->soc_pct, static_cast<int>(e->temp_deci_c),
                    e->iin_set_ma, e->ichg_set_ma);
        }
    }

    __attribute__((noinline)) void runBootSelftests(bool isQemu)
    {
        if (isQemu) {
            uint32_t v2Pass = 0u;
            int v2Rc = xring_battery_v2_run_selftest(&v2Pass);
            xring_batt_v2_selftest_ok = (v2Rc == 0 && v2Pass == 6u) ? 1u : 0u;
            kprintf("[XRING_BATT] v2_fix_selftest=%s(%u/6,rc=%d)\n",
                    xring_batt_v2_selftest_ok ? "PASS" : "FAIL", v2Pass, v2Rc);
        }
        uint32_t fc0Pass = 0u;
        int fc0Rc = xring_fc_stage0_run_selftest(&fc0Pass);
        xring_fc_stage0_selftest_ok = (fc0Rc == 0 && fc0Pass == 8u) ? 1u : 0u;
        if (isQemu) {
            kprintf("[XRING_FC0] selftest=%s(%u/8,rc=%d) stage=%u qemu=1\n",
                    xring_fc_stage0_selftest_ok ? "PASS" : "FAIL", fc0Pass, fc0Rc, fcStageCfg_);
        }
        uint32_t bPass = 0u, pdPass = 0u;
        int bRc = xring_buck_ctrl_run_selftest(&bPass);
        int pdRc = xring_pd_sink_run_selftest(&pdPass);
        xring_fc_stage1_selftest_ok = (bRc == 0 && bPass == 8u && pdRc == 0 && pdPass == 10u) ? 1u : 0u;
        if (isQemu) {
            kprintf("[XRING_FC1] selftest=%s(buck=%u/8,pd=%u/10,rc=%d)\n",
                    xring_fc_stage1_selftest_ok ? "PASS" : "FAIL", bPass, pdPass, (bRc != 0) ? bRc : pdRc);
        } else {
            kprintf("[XRING_FC1] selftest=%s(buck=%u/8,pd=%u/10,rc=%d) active_stage=%u\n",
                    xring_fc_stage1_selftest_ok ? "PASS" : "FAIL", bPass, pdPass,
                    (bRc != 0) ? bRc : pdRc, fcStageCfg_);
        }
        uint32_t cpPass = 0u, miPass = 0u;
        int cpRc = xring_cp_run_selftest(&cpPass);
        int miRc = xring_mipps_auth_run_selftest(&miPass);
        xring_fc_stage2_selftest_ok = (cpRc == 0 && cpPass == 10u) ? 1u : 0u;
        xring_fc_stage3_selftest_ok = (miRc == 0 && miPass == 8u) ? 1u : 0u;
        kprintf("[XRING_FC2] selftest=%s(cp=%u/10,rc=%d)\n",
                xring_fc_stage2_selftest_ok ? "PASS" : "FAIL", cpPass, cpRc);
        kprintf("[XRING_FC3] selftest=%s(mipps=%u/8,rc=%d)\n",
                xring_fc_stage3_selftest_ok ? "PASS" : "FAIL", miPass, miRc);
        uint32_t pdv2 = 0u, cpv2 = 0u, bv2 = 0u;
        int pdv2Rc = xring_pd_sink_v2_run_selftest(&pdv2);
        int cpv2Rc = xring_cp_v2_run_selftest(&cpv2);
        int bv2Rc  = xring_buck_v2_run_selftest(&bv2);
        xring_fc_v2_selftest_ok = (pdv2Rc == 0 && pdv2 == 4u && cpv2Rc == 0 && cpv2 == 4u && bv2Rc == 0 && bv2 == 2u) ? 1u : 0u;
        kprintf("[XRING_FC_V2] selftest=%s(pd_v2=%u/4,cp_v2=%u/4,buck_v2=%u/2,rc=%d)\n",
                xring_fc_v2_selftest_ok ? "PASS" : "FAIL", pdv2, cpv2, bv2,
                (pdv2Rc != 0) ? pdv2Rc : ((cpv2Rc != 0) ? cpv2Rc : bv2Rc));
        uint32_t bv22 = 0u;
        int bv22Rc = xring_buck_v22_run_selftest(&bv22);
        __atomic_store_n(&xring_fc_v22_selftest_ok, (bv22Rc == 0 && bv22 == 6u) ? 1u : 0u, __ATOMIC_RELEASE);
        kprintf("[XRING_FC_V22] buck_usb_opt=%s(%u/6,rc=%d,opt=%u)\n",
                (bv22Rc == 0 && bv22 == 6u) ? "PASS" : "FAIL", bv22, bv22Rc,
                __atomic_load_n(&violin_knob_fc_usb_opt, __ATOMIC_ACQUIRE));
    }

    /* =========================================================================
     * Stage 2 & Stage 3 Hardware Helpers (Dual SC8585 + Dual bq27z561 + MiPPS)
     * ========================================================================= */
    __attribute__((noinline)) bool cpConfigureChip(XringI2cBus *bus, uint8_t addr7, uint8_t ratio, bool isMaster)
    {
        if (!bus || !bus->isReady()) return false;
        uint8_t devId = 0u;
        if (!bus->readReg8(addr7, XRING_SC8585_REG_DEV_ID, &devId) || devId != XRING_SC8585_DEV_ID) {
            return false;
        }
        /* 1. Arm 5s hardware WDT FIRST before touching any charge control registers! */
        if (!bus->writeReg8(addr7, XRING_SC8585_REG_CTRL3_WDT, XRING_SC8585_CTRL3_WDT_5S)) {
            return false;
        }
        /* 2. O81A board DTS hardware protection thresholds */
        bool ok = true;
        uint32_t busOvp = (ratio == 4u) ? XRING_O81A_CP_BUS_OVP_4_1_MV : XRING_O81A_CP_BUS_OVP_2_1_MV;
        uint32_t usbOvp = (ratio == 4u) ? XRING_O81A_CP_USB_OVP_4_1_MV : XRING_O81A_CP_USB_OVP_2_1_MV;
        uint32_t busOcp = (ratio == 4u) ? XRING_O81A_CP_BUS_OCP_4_1_MA : XRING_O81A_CP_BUS_OCP_2_1_MA;

        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_BAT_OVP, xring_sc8585_encode_bat_ovp(XRING_O81A_CP_BAT_OVP_MV));
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_USB_OVP, xring_sc8585_encode_usb_ovp(usbOvp));
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_WPC_OVP, xring_sc8585_encode_usb_ovp(XRING_O81A_CP_WPC_OVP_MV));
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_BUS_OUT_OVP,
                                  xring_sc8585_encode_bus_out_ovp(ratio, busOvp, XRING_O81A_CP_OUT_OVP_MV));
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_BUS_OCP, xring_sc8585_encode_bus_ocp(busOcp));
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_BUS_UCP, xring_sc8585_encode_bus_ucp(true));
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_PMID2OUT_OVP, xring_sc8585_encode_pmid2out_ovp(XRING_O81A_CP_PMID2OUT_OVP_MV));
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_PMID2OUT_UVP, xring_sc8585_encode_pmid2out_uvp(XRING_O81A_CP_PMID2OUT_UVP_MV));
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_CTRL2_FSW, xring_sc8585_encode_fsw(XRING_O81A_CP_FSW_DEFAULT_KHZ));
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_CTRL4_MODE, xring_sc8585_encode_mode_reg(ratio));
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_RESONANCE, 0x82u); /* sc8581.c:1663 resonance */
        /* Preserve OVPGATE_EN + ACDRV_MANUAL with CHG_EN=0 */
        uint8_t ctrl1 = isMaster ? (XRING_SC8585_CTRL1_ACDRV_MANUAL | XRING_SC8585_CTRL1_OVPGATE_EN)
                                 : (XRING_SC8585_CTRL1_ACDRV_MANUAL | XRING_SC8585_CTRL1_WPCGATE_EN | XRING_SC8585_CTRL1_OVPGATE_EN);
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_CTRL1, ctrl1);
        /* Continuous ADC scan: enable IBUS/VBUS/VUSB/VWPC/VOUT/VBAT/TDIE (skip IBAT/TBAT on SC8585) */
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_ADC_CTRL2, 0x06u);
        ok = ok && bus->writeReg8(addr7, XRING_SC8585_REG_ADC_CTRL1, 0x80u);
        return ok;
    }

    __attribute__((noinline)) bool cpReadChipState(XringI2cBus *bus, uint8_t addr7,
                                                   xring_sc8585_adc_t *adcOut, bool *chgEnOut, uint32_t *fltOut)
    {
        if (!bus || !bus->isReady()) return false;
        uint8_t raw18[18] = {};
        if (!bus->readBlock(addr7, XRING_SC8585_REG_ADC_IBUS_H, raw18, 18u)) return false;
        xring_sc8585_decode_adc_burst(raw18, adcOut);

        xring_sc8585_status_regs_t sr = {};
        if (!bus->readReg8(addr7, XRING_SC8585_REG_BAT_OVP, &sr.bat_ovp) ||
            !bus->readReg8(addr7, XRING_SC8585_REG_USB_OVP, &sr.usb_ovp) ||
            !bus->readReg8(addr7, XRING_SC8585_REG_BUS_OCP, &sr.bus_ocp) ||
            !bus->readReg8(addr7, XRING_SC8585_REG_PMID2OUT_OVP, &sr.pmid2out_ovp) ||
            !bus->readReg8(addr7, XRING_SC8585_REG_PMID2OUT_UVP, &sr.pmid2out_uvp) ||
            !bus->readReg8(addr7, XRING_SC8585_REG_CONV_STATE, &sr.conv_state) ||
            !bus->readReg8(addr7, XRING_SC8585_REG_CTRL1, &sr.ctrl1) ||
            !bus->readReg8(addr7, XRING_SC8585_REG_FLT_FLAG, &sr.flt_flag)) {
            return false;
        }
        if (chgEnOut) *chgEnOut = ((sr.ctrl1 & XRING_SC8585_CTRL1_CHG_EN) != 0u);
        if (fltOut)   *fltOut   = xring_sc8585_fault_mask(&sr);
        return true;
    }

    bool cpSetChgEnable(XringI2cBus *bus, uint8_t addr7, bool en)
    {
        if (!bus || !bus->isReady()) return false;
        uint8_t c1 = 0u;
        if (!bus->readReg8(addr7, XRING_SC8585_REG_CTRL1, &c1)) return false;
        uint8_t next = en ? static_cast<uint8_t>(c1 | XRING_SC8585_CTRL1_CHG_EN)
                          : static_cast<uint8_t>(c1 & ~XRING_SC8585_CTRL1_CHG_EN);
        if (next == c1) return true;
        return bus->writeReg8(addr7, XRING_SC8585_REG_CTRL1, next);
    }

    bool cpSetVbuspIsolated(bool isolate, uint32_t liveVbusMv, bool mEn, bool sEn)
    {
        if (!xring_gpio_bank_is_ready(XRING_FC_GPIO_VBUSP_BANK)) return false;
        if (isolate) {
            if (!xring_gpio_set_bank_bit_output(XRING_FC_GPIO_VBUSP_BANK, XRING_FC_GPIO_VBUSP_BIT, true)) return false;
        } else {
            if (!xring_fc_vbusp_reconnect_allowed(liveVbusMv, mEn, sEn)) return false;
            if (!xring_gpio_set_bank_bit_output(XRING_FC_GPIO_VBUSP_BANK, XRING_FC_GPIO_VBUSP_BIT, false)) return false;
        }
        uint32_t rb = 0u;
        if (!xring_gpio_read_bank_bit(XRING_FC_GPIO_VBUSP_BANK, XRING_FC_GPIO_VBUSP_BIT, &rb)) return false;
        lastVbuspHi_ = (rb != 0u);
        return (lastVbuspHi_ == isolate);
    }

    /* Synchronous hardware teardown of both SC8585 chips + 5V drop + vbusp=0 (safe on detach/reboot). */
    __attribute__((noinline)) void cpSafeShutdownHw(const char *tag)
    {
        if (fcStageCfg_ < 2u || qemuMode_) return;
        bool wasActive = cpHwPrepared_ || lastCpMasterEn_ || lastCpSlaveEn_ || lastVbuspHi_ ||
                         cpCtrl_.state != XRING_CP_ST_OFF;
        if (!wasActive) return;

        (void)cpSetChgEnable(&busFgMaster_, XRING_SC8585_MASTER_ADDR7, false);
        (void)cpSetChgEnable(&busFgSlave_,  XRING_SC8585_SLAVE_ADDR7,  false);
        lastCpMasterEn_ = false;
        lastCpSlaveEn_ = false;

        /* Request 5V Fixed PD if still in PPS or HV contract (updates state -> SENT_REQUEST) */
        xring_pd_tx_frame_t tx5v = {};
        if (xring_pd_sink_build_safe_5v_request_at(&pdCtx_, monotonicNowMs(), &tx5v)) {
            (void)tcpcTransmitFrame(tx5v);
        }

        /* Wait up to 600ms for VBUS to fall below 12.0V before reconnecting vbusp-gpio=0 */
        uint32_t vbusMv = lastCpAdcM_.vbus_mv;
        for (uint32_t ms = 0u; ms < 600u; ms += 50u) {
            xring_sc8585_adc_t tmpAdc = {};
            bool mEn = false;
            uint32_t flt = 0u;
            if (cpReadChipState(&busFgMaster_, XRING_SC8585_MASTER_ADDR7, &tmpAdc, &mEn, &flt)) {
                vbusMv = tmpAdc.vbus_mv;
                lastCpMasterEn_ = mEn;
            }
            if (xring_fc_vbusp_reconnect_allowed(vbusMv, lastCpMasterEn_, lastCpSlaveEn_)) break;
            IOSleep(50);
        }

        /* Restore 2:1 mode, disable CP ADCs & WDT, clear vbusp-gpio=0 if VBUS < 12V */
        (void)busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_CTRL4_MODE, XRING_SC8585_MODE_2_1);
        (void)busFgSlave_.writeReg8(XRING_SC8585_SLAVE_ADDR7,   XRING_SC8585_REG_CTRL4_MODE, XRING_SC8585_MODE_2_1);
        (void)busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_ADC_CTRL1, 0x00u);
        (void)busFgSlave_.writeReg8(XRING_SC8585_SLAVE_ADDR7,   XRING_SC8585_REG_ADC_CTRL1, 0x00u);
        (void)busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_CTRL3_WDT, XRING_SC8585_CTRL3_WDT_OFF);
        (void)busFgSlave_.writeReg8(XRING_SC8585_SLAVE_ADDR7,   XRING_SC8585_REG_CTRL3_WDT, XRING_SC8585_CTRL3_WDT_OFF);

        bool vbuspCleared = true;
        if (lastVbuspHi_) {
            vbuspCleared = cpSetVbuspIsolated(false, vbusMv, lastCpMasterEn_, lastCpSlaveEn_);
        }
        /* Keep NLPM=1 during runtime detach so SC8585 retains USB_OVP=14V; drop NLPM=0 ONLY on reboot */
        if (tag != nullptr && strcmp(tag, "prepare_reboot") == 0) {
            if (xring_gpio_bank_is_ready(XRING_FC_GPIO_CP_M_NLPM_BANK)) {
                (void)xring_gpio_set_bank_bit_output(XRING_FC_GPIO_CP_M_NLPM_BANK, XRING_FC_GPIO_CP_M_NLPM_BIT, false);
            }
            if (xring_gpio_bank_is_ready(XRING_FC_GPIO_CP_S_NLPM_BANK)) {
                (void)xring_gpio_set_bank_bit_output(XRING_FC_GPIO_CP_S_NLPM_BANK, XRING_FC_GPIO_CP_S_NLPM_BIT, false);
            }
            cpNlpmActive_ = false;
        } else {
            (void)ensureCpInputPathSafe(14000u);
        }
        cpHwPrepared_ = false;
        cpSuspendBuck_ = false;
        xring_cp_ctrl_init(&cpCtrl_);
        kprintf("[XRING_FC2] cpSafeShutdownHw(%s) vbus=%umV vbusp_clr=%u\n",
                tag, vbusMv, vbuspCleared ? 1u : 0u);
    }

    /* Stage 3: Non-blocking dual bq27z561 HMAC-SHA256 authentication (450ms async wait). */
    __attribute__((noinline)) void stepStage3FgAuth(uint32_t nowMs)
    {
        if (fcStageCfg_ < 3u || qemuMode_ || fgAuthPhase_ == 2u) return;
        if (fgAuthPhase_ == 0u) {
            if (!busFgMaster_.isReady() && !busFgSlave_.isReady()) return;
            xring_mipps_fill_rand(&mippsAuth_, fgAuthChalM_, 32u);
            xring_mipps_fill_rand(&mippsAuth_, fgAuthChalS_, 32u);
            uint8_t blkM[36], blkS[36];
            xring_fg_auth_build_block36(fgAuthChalM_, blkM);
            xring_fg_auth_build_block36(fgAuthChalS_, blkS);
            bool okM = busFgMaster_.isReady() &&
                       busFgMaster_.writeBlock(XRING_BQ27Z561_ADDR7, XRING_BQ27Z561_REG_ALT_MAC, blkM, 36u);
            bool okS = busFgSlave_.isReady() &&
                       busFgSlave_.writeBlock(XRING_BQ27Z561_ADDR7, XRING_BQ27Z561_REG_ALT_MAC, blkS, 36u);
            fgAuthAttempts_++;
            if (okM || okS) {
                fgAuthPhase_ = 1u;
                fgAuthSentMs_ = nowMs;
            } else if (fgAuthAttempts_ >= 3u) {
                fgAuthPhase_ = 2u;
                kprintf("[XRING_FC3] bq27z561 auth write failed after %u attempts\n", fgAuthAttempts_);
            }
            return;
        }
        if ((nowMs - fgAuthSentMs_) < XRING_BQ27Z561_AUTH_WAIT_MS) return;

        uint8_t digM[32] = {}, digS[32] = {};
        uint8_t keyM = 0xFFu, keyS = 0xFFu;
        bool passM = ((fgAuthMask_ & 1u) != 0u);
        bool passS = ((fgAuthMask_ & 2u) != 0u);
        if (!passM && busFgMaster_.isReady() &&
            busFgMaster_.readBlock(XRING_BQ27Z561_ADDR7, XRING_BQ27Z561_REG_MAC_DATA, digM, 32u)) {
            if (xring_fg_auth_verify_digest(fgAuthChalM_, digM, &keyM)) {
                fgAuthMask_ |= 1u;
                passM = true;
            }
        }
        if (!passS && busFgSlave_.isReady() &&
            busFgSlave_.readBlock(XRING_BQ27Z561_ADDR7, XRING_BQ27Z561_REG_MAC_DATA, digS, 32u)) {
            if (xring_fg_auth_verify_digest(fgAuthChalS_, digS, &keyS)) {
                fgAuthMask_ |= 2u;
                passS = true;
            }
        }
        memset(digM, 0, sizeof(digM));
        memset(digS, 0, sizeof(digS));
        if (fgAuthMask_ == 0x3u || fgAuthAttempts_ >= 3u) {
            fgAuthPhase_ = 2u;
            kprintf("[XRING_FC3] bq27z561 auth done master=%u(k=%u) slave=%u(k=%u) mask=0x%x tries=%u\n",
                    passM ? 1u : 0u, keyM, passS ? 1u : 0u, keyS, fgAuthMask_, fgAuthAttempts_);
        } else {
            fgAuthPhase_ = 0u; /* retry once */
        }
    }

    /* Stage 3: Xiaomi MiPPS SVID 0x2717 mutual auth step (runs ONLY on confirmed PD chargers). */
    __attribute__((noinline)) void stepStage3MiPpsAuth(uint32_t nowMs)
    {
        if (fcStageCfg_ < 3u || qemuMode_ || !pdCtx_.contract_active || pdCtx_.num_pdos < 2u) return;

        /* Sync TCPC MSG_HDR_INFO (0x2E) immediately if DR_Swap promoted us to DFP */
        if (pdCtx_.data_role_dfp != lastDataRoleDfp_) {
            lastDataRoleDfp_ = pdCtx_.data_role_dfp;
            (void)busChg_.writeReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_MSG_HDR_INFO,
                                    lastDataRoleDfp_ ? XRING_TCPCI_MSG_HDR_SNK_DFP_PD20
                                                     : XRING_TCPCI_MSG_HDR_SNK_UFP_PD20);
            kprintf("[XRING_FC3] TCPC data_role -> %s (0x2E=0x%02x)\n",
                    lastDataRoleDfp_ ? "DFP" : "UFP",
                    lastDataRoleDfp_ ? XRING_TCPCI_MSG_HDR_SNK_DFP_PD20 : XRING_TCPCI_MSG_HDR_SNK_UFP_PD20);
        }

        xring_mipps_state_t prevSt = mippsAuth_.state;
        xring_mipps_tx_action_t act = {};
        xring_mipps_auth_step(&mippsAuth_,
                              pdCtx_.contract_active, pdCtx_.num_pdos,
                              pdCtx_.data_role_dfp, pdCtx_.dr_swap_rejected,
                              pdCtx_.vdm_rx_seq, pdCtx_.last_vdm_vdos, pdCtx_.last_vdm_cnt,
                              pdCtx_.src_cap_count, nowMs, &act);

        xring_pd_tx_frame_t tx = {};
        if (act.send_dr_swap && xring_pd_sink_build_dr_swap(&pdCtx_, nowMs, &tx)) {
            (void)tcpcTransmitFrame(tx);
        } else if (act.send_vdm && xring_pd_sink_build_vdm(&pdCtx_, act.vdm_vdos, act.vdm_cnt, &tx)) {
            (void)tcpcTransmitFrame(tx);
        } else if (act.send_get_src_cap && xring_pd_sink_build_get_source_cap(&pdCtx_, nowMs, &tx)) {
            (void)tcpcTransmitFrame(tx);
        }

        if (mippsAuth_.state != prevSt) {
            kprintf("[XRING_FC3] MiPPS st %u -> %u vid=0x%04x id=0x%04x svid2717=%u ver=0x%x verified=%u cap_ref=%u\n",
                    static_cast<unsigned>(prevSt), static_cast<unsigned>(mippsAuth_.state),
                    mippsAuth_.adapter_vid, mippsAuth_.adapter_id,
                    mippsAuth_.has_mi_svid ? 1u : 0u, mippsAuth_.ta_version,
                    mippsAuth_.adapter_verified ? 1u : 0u, mippsAuth_.caps_refreshed ? 1u : 0u);
        }
    }

    /* Stage 2/3: Dual-SC8585 PPS Charge Pump closed-loop step (250ms startup / 500ms steady). */
    __attribute__((noinline)) void stepStage2ChargePump(uint32_t nowMs)
    {
        if (fcStageCfg_ < 2u || qemuMode_) return;
        uint32_t minPeriod = (cpCtrl_.state == XRING_CP_ST_REGULATE) ? 500u : 250u;
        if ((nowMs - lastCpStepMs_) < minPeriod) return;
        lastCpStepMs_ = nowMs;

        /* In Stage 3, wait for MiPPS 0x2717 auth to settle before engaging Charge Pump
         * so 20V/6A 120W APDO is selected directly instead of starting in 2:1 early. */
        if (fcStageCfg_ >= 3u && pdCtx_.contract_active && pdCtx_.num_pdos >= 2u &&
            mippsAuth_.state < XRING_MIPPS_ST_VERIFIED && cpCtrl_.state == XRING_CP_ST_OFF) {
            return;
        }

        /* Select best PPS APDO (4:1 allowed only if gpio6 bank is ready) */
        bool gpio6Ok = xring_gpio_bank_is_ready(XRING_FC_GPIO_VBUSP_BANK);
        uint8_t apdoPos = 0u, apdoRatio = 0u;
        uint32_t apdoMin = 0u, apdoMax = 0u, apdoMa = 0u;
        bool hasPps = pdCtx_.contract_active && (pdCtx_.num_pps_apdos > 0u) &&
                      xring_pd_select_pps_apdo(pdCtx_.pdos, pdCtx_.num_pdos, gpio6Ok,
                                               &apdoPos, &apdoRatio, &apdoMin, &apdoMax, &apdoMa);

        if (!hasPps && cpCtrl_.state == XRING_CP_ST_OFF) return;

        /* Refresh live CP ADC & fault telemetry whenever CP is prepared or active */
        if (cpHwPrepared_ || cpCtrl_.state != XRING_CP_ST_OFF) {
            bool okM = cpReadChipState(&busFgMaster_, XRING_SC8585_MASTER_ADDR7,
                                       &lastCpAdcM_, &lastCpMasterEn_, &lastCpFaultM_);
            bool okS = cpReadChipState(&busFgSlave_, XRING_SC8585_SLAVE_ADDR7,
                                       &lastCpAdcS_, &lastCpSlaveEn_, &lastCpFaultS_);
            if (okM && okS) {
                cpI2cErrStreak_ = 0u;
            } else {
                cpI2cErrStreak_++;
            }
            if (gpio6Ok) {
                uint32_t rb = 0u;
                if (xring_gpio_read_bank_bit(XRING_FC_GPIO_VBUSP_BANK, XRING_FC_GPIO_VBUSP_BIT, &rb)) {
                    lastVbuspHi_ = (rb != 0u);
                }
            }
        }

        bool ffcAuth = (fcStageCfg_ >= 3u) && mippsAuth_.adapter_verified && (fgAuthMask_ == 0x3u);
        xring_cp_inputs_t in = {};
        in.pd_pps_available  = hasPps;
        in.apdo_pos          = apdoPos;
        in.apdo_ratio        = apdoRatio;
        in.apdo_min_mv       = apdoMin;
        in.apdo_max_mv       = apdoMax;
        in.apdo_max_ma       = apdoMa;
        in.ffc_authorized    = ffcAuth;
        in.cp_hw_ready       = cpHwPrepared_;
        in.gpio6_ready       = gpio6Ok;
        in.vbusp_readback_hi = lastVbuspHi_;
        in.master_chg_en     = lastCpMasterEn_;
        in.slave_chg_en      = lastCpSlaveEn_;
        in.master_fault_mask = lastCpFaultM_;
        in.slave_fault_mask  = lastCpFaultS_;
        in.adc_m             = lastCpAdcM_;
        in.adc_s             = lastCpAdcS_;
        in.fg_vbat_max_mv    = lastFgVbatMaxMv_;
        in.fg_ibat_total_ma  = lastBattSnap_.current_ma;
        in.fg_soc_pct        = lastBattSnap_.soc_pct;
        in.fg_tbat_min_decic = lastFgTbatMinDeciC_;
        in.fg_tbat_max_decic = lastFgTbatMaxDeciC_;
        in.fg_dual_valid     = lastFgDualValid_;
        in.consec_i2c_err    = cpI2cErrStreak_;

        xring_cp_state_t prevSt = cpCtrl_.state;
        xring_cp_actions_t act = {};
        xring_cp_ctrl_step(&cpCtrl_, &in, nowMs, &act);

        /* Execute hardware actions in strict safety order */
        if (act.want_prepare_hw) {
            if (xring_gpio_bank_is_ready(XRING_FC_GPIO_CP_M_NLPM_BANK)) {
                (void)xring_gpio_set_bank_bit_output(XRING_FC_GPIO_CP_M_NLPM_BANK, XRING_FC_GPIO_CP_M_NLPM_BIT, true);
            }
            if (xring_gpio_bank_is_ready(XRING_FC_GPIO_CP_S_NLPM_BANK)) {
                (void)xring_gpio_set_bank_bit_output(XRING_FC_GPIO_CP_S_NLPM_BANK, XRING_FC_GPIO_CP_S_NLPM_BIT, true);
            }
            bool mOk = cpConfigureChip(&busFgMaster_, XRING_SC8585_MASTER_ADDR7, cpCtrl_.active_ratio, true);
            bool sOk = cpConfigureChip(&busFgSlave_,  XRING_SC8585_SLAVE_ADDR7,  cpCtrl_.active_ratio, false);
            cpHwPrepared_ = (mOk && sOk);
            kprintf("[XRING_FC2] cp_prepare ratio=%u:1 master=%u slave=%u ffc=%u\n",
                    cpCtrl_.active_ratio, mOk ? 1u : 0u, sOk ? 1u : 0u, ffcAuth ? 1u : 0u);
        }

        if (act.want_wdt_kick && cpHwPrepared_) {
            bool kM = busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_CTRL3_WDT, XRING_SC8585_CTRL3_WDT_5S);
            bool kS = busFgSlave_.writeReg8(XRING_SC8585_SLAVE_ADDR7,   XRING_SC8585_REG_CTRL3_WDT, XRING_SC8585_CTRL3_WDT_5S);
            if (kM && kS) cpCtrl_.wdt_kicks++;
        }

        if (act.want_vbusp_high) {
            bool isoOk = cpSetVbuspIsolated(true, lastCpAdcM_.vbus_mv, lastCpMasterEn_, lastCpSlaveEn_);
            kprintf("[XRING_FC2] vbusp-gpio=HIGH iso_rb=%u\n", isoOk ? 1u : 0u);
        }

        if (act.want_buck_suspend != cpSuspendBuck_) {
            cpSuspendBuck_ = act.want_buck_suspend;
            applyStage1BuckPolicy(nowMs, true);
        }

        if (cpHwPrepared_ && (cpCtrl_.state == XRING_CP_ST_OPEN_MASTER || cpCtrl_.state == XRING_CP_ST_REGULATE)) {
            (void)busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_BUS_UCP,
                                         xring_sc8585_encode_bus_ucp(act.want_busucp_en));
        }

        if (cpHwPrepared_) {
            if (act.want_master_en != lastCpMasterEn_) {
                (void)cpSetChgEnable(&busFgMaster_, XRING_SC8585_MASTER_ADDR7, act.want_master_en);
                lastCpMasterEn_ = act.want_master_en;
            }
            if (act.want_slave_en != lastCpSlaveEn_) {
                (void)cpSetChgEnable(&busFgSlave_, XRING_SC8585_SLAVE_ADDR7, act.want_slave_en);
                lastCpSlaveEn_ = act.want_slave_en;
            }
        }

        /* PPS Request / Keepalive (ONLY while CP active) OR Safe-5V / 9V-Fixed Buck Recovery (FC-1) */
        bool pdTxBusy = (pdCtx_.state == XRING_PD_ST_SENT_REQUEST ||
                         pdCtx_.state == XRING_PD_ST_WAIT_PS_RDY ||
                         pdCtx_.state == XRING_PD_ST_SENT_GET_SRC_CAP);
        bool cpNeedsPps = (cpCtrl_.state >= XRING_CP_ST_TUNE_VBUS && cpCtrl_.state <= XRING_CP_ST_REGULATE);
        if (act.want_safe_5v_exit) {
            xring_pd_tx_frame_t tx5v = {};
            if (xring_pd_sink_build_safe_5v_request_at(&pdCtx_, nowMs, &tx5v)) {
                (void)tcpcTransmitFrame(tx5v);
            }
        } else if (cpNeedsPps && !pdTxBusy && (act.want_pps_req || xring_pd_sink_needs_pps_keepalive(&pdCtx_, nowMs))) {
            uint8_t pos = act.want_pps_req ? act.pps_pos : cpCtrl_.apdo_pos;
            uint32_t mv = act.want_pps_req ? act.pps_req_mv : cpCtrl_.req_mv;
            uint32_t ma = act.want_pps_req ? act.pps_req_ma : cpCtrl_.req_ma;
            xring_pd_tx_frame_t txPps = {};
            if (xring_pd_sink_build_pps_request(&pdCtx_, pos, mv, ma, lastVbuspHi_, nowMs, &txPps)) {
                (void)tcpcTransmitFrame(txPps);
            }
        } else if (cpCtrl_.state == XRING_CP_ST_OFF && !lastVbuspHi_ && !cpSuspendBuck_ &&
                   !pdTxBusy && pdCtx_.contract_active && pdCtx_.state == XRING_PD_ST_CONTRACT_ACTIVE) {
            if (pdCtx_.contract_is_pps || pdCtx_.contract_mv > 9500u) {
                xring_pd_tx_frame_t tx5v = {};
                if (xring_pd_sink_build_safe_5v_request_at(&pdCtx_, nowMs, &tx5v)) {
                    (void)tcpcTransmitFrame(tx5v);
                }
            } else if (pdCtx_.contract_mv <= 5500u && pdCtx_.ovp_ready_14v &&
                       (nowMs - lastFixed9vReqMs_) >= 2000u) {
                xring_pd_tx_frame_t tx9v = {};
                if (xring_pd_sink_build_fixed_buck_request(&pdCtx_, nowMs, &tx9v)) {
                    lastFixed9vReqMs_ = nowMs;
                    bool txOk = tcpcTransmitFrame(tx9v);
                    kprintf("[XRING_FC2] buck_9v_reneg req=%umV/%umA sent=%u tlat=%u exit=%u\n",
                            pdCtx_.req_mv, pdCtx_.req_ma, txOk ? 1u : 0u,
                            cpCtrl_.thermal_latched ? 1u : 0u,
                            static_cast<unsigned>(cpCtrl_.last_exit));
                }
            }
        }

        if (act.want_restore_2_1_mode) {
            (void)busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_CTRL4_MODE, XRING_SC8585_MODE_2_1);
            (void)busFgSlave_.writeReg8(XRING_SC8585_SLAVE_ADDR7,   XRING_SC8585_REG_CTRL4_MODE, XRING_SC8585_MODE_2_1);
            (void)busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_ADC_CTRL1, 0x00u);
            (void)busFgSlave_.writeReg8(XRING_SC8585_SLAVE_ADDR7,   XRING_SC8585_REG_ADC_CTRL1, 0x00u);
            (void)busFgMaster_.writeReg8(XRING_SC8585_MASTER_ADDR7, XRING_SC8585_REG_CTRL3_WDT, XRING_SC8585_CTRL3_WDT_OFF);
            (void)busFgSlave_.writeReg8(XRING_SC8585_SLAVE_ADDR7,   XRING_SC8585_REG_CTRL3_WDT, XRING_SC8585_CTRL3_WDT_OFF);
            cpHwPrepared_ = false;
        }
        if (act.want_vbusp_low && lastVbuspHi_) {
            bool clrOk = cpSetVbuspIsolated(false, lastCpAdcM_.vbus_mv, lastCpMasterEn_, lastCpSlaveEn_);
            kprintf("[XRING_FC2] vbusp-gpio=LOW clr_ok=%u\n", clrOk ? 1u : 0u);
        }

        if (cpCtrl_.state != prevSt) {
            kprintf("[XRING_FC2] CP st %u -> %u exit=%u r=%u dual=%u req=%umV/%umA vb=%umV ib=(%u,%u) tdie=(%d,%d) flt=(0x%x,0x%x)\n",
                    static_cast<unsigned>(prevSt), static_cast<unsigned>(cpCtrl_.state),
                    static_cast<unsigned>(cpCtrl_.last_exit), cpCtrl_.active_ratio,
                    cpCtrl_.dual_active ? 1u : 0u, cpCtrl_.req_mv, cpCtrl_.req_ma,
                    lastCpAdcM_.vbus_mv, lastCpAdcM_.ibus_ma, lastCpAdcS_.ibus_ma,
                    lastCpAdcM_.tdie_decic, lastCpAdcS_.tdie_decic, lastCpFaultM_, lastCpFaultS_);
        }
    }

    /* Stage 1: Fast TCPC / USB-PD 3.0 Sink poll step (20 ms negotiation / 250 ms steady). */
    __attribute__((noinline)) void stepStage1Pd(uint32_t nowMs)
    {
        if (fcStageCfg_ < 1u || qemuMode_ || !busChg_.isReady()) return;

        uint8_t cc = 0u, pwr = 0u, ctrl = 0u;
        uint16_t alert = 0u;
        if (!busChg_.readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_CC_STATUS, &cc) ||
            !busChg_.readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_POWER_STATUS, &pwr) ||
            !busChg_.readReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_TCPC_CTRL, &ctrl) ||
            !busChg_.readWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT, &alert)) {
            i2cErrStreak_++;
            return;
        }
        i2cErrStreak_ = 0u;

        bool sinkAttached = xring_fc_tcpc_sink_attached(cc);
        bool vbusPresent = ((pwr & (1u << 2)) != 0u);
        lastRpMa_ = xring_fc_tcpc_rp_current_ma(cc);

        bool connected = sinkAttached || vbusPresent;
        bool wasConnected = lastSinkAttached_ || lastVbusPresent_;
        lastSinkAttached_ = sinkAttached;
        lastVbusPresent_ = vbusPresent;

        if (!connected) {
            if (wasConnected || pdCtx_.state != XRING_PD_ST_DETACHED) {
                kprintf("[XRING_FC1] USB-C DETACHED (cc=0x%02x pwr=0x%02x)\n", cc, pwr);
                cpSafeShutdownHw("detach");
                xring_pd_sink_on_detach(&pdCtx_, nowMs);
                xring_mipps_auth_reset(&mippsAuth_, mach_absolute_time());
                lastDataRoleDfp_ = false;
                applyStage1BuckPolicy(nowMs, true);
            }
            if (alert != 0u) {
                (void)busChg_.writeWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT, alert);
            }
            return;
        }

        if (!wasConnected || pdCtx_.state == XRING_PD_ST_DETACHED) {
            uint8_t pol = xring_fc_tcpc_polarity(cc, ctrl);
            if (pol == 1u || pol == 2u) {
                uint8_t wantOrient = (pol == 2u) ? 1u : 0u;
                if ((ctrl & 1u) != wantOrient) {
                    (void)busChg_.writeReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_TCPC_CTRL,
                                            static_cast<uint8_t>((ctrl & ~1u) | wantOrient));
                }
            }
            (void)busChg_.writeReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_MSG_HDR_INFO,
                                    XRING_TCPCI_MSG_HDR_SNK_UFP_PD20);
            (void)busChg_.writeReg8(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_RX_DETECT,
                                    XRING_TCPCI_RX_DETECT_SOP_HRST);
            /* Re-verify SC6601A & Master SC8585 14V OVP + OVPGATE BEFORE negotiating PD > 5V! */
            uint8_t wantOvp = xring_sc6601a_encode_ovp(14000u, 14000u);
            uint8_t ovpRb = 0u;
            (void)busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VAC_VBUS_OVP, wantOvp);
            bool scOvpOk = busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VAC_VBUS_OVP, &ovpRb) &&
                           (ovpRb == wantOvp);
            bool cpOvpOk = ensureCpInputPathSafe(14000u);
            ovpReady14v_ = scOvpOk && cpOvpOk;
            kprintf("[XRING_FC1] USB-C ATTACHED cc=0x%02x pwr=0x%02x pol=%u rp=%umA ovp14=%u(sc=%u,cp=%u)\n",
                    cc, pwr, pol, lastRpMa_, ovpReady14v_ ? 1u : 0u, scOvpOk ? 1u : 0u, cpOvpOk ? 1u : 0u);
            if (xring_fc_hist_count(&diagScratch_.hist) > 0u) {
                dumpRecentHistory("on_attach", 16u);
            }
            xring_pd_sink_on_attach(&pdCtx_, nowMs, ovpReady14v_);
            applyStage1BuckPolicy(nowMs, true);
        }

        xring_pd_state_t prevSt = pdCtx_.state;

        /* 1. Handle RX Hard Reset alert */
        if ((alert & XRING_TCPCI_ALERT_RX_HARD_RST) != 0u) {
            kprintf("[XRING_FC1] PD RX_HARD_RESET alert=0x%04x\n", alert);
            cpSafeShutdownHw("hard_reset");
            xring_pd_sink_on_hard_reset(&pdCtx_, nowMs);
            xring_mipps_auth_reset(&mippsAuth_, mach_absolute_time());
            lastDataRoleDfp_ = false;
            (void)busChg_.writeWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT,
                                        XRING_TCPCI_ALERT_RX_HARD_RST);
            applyStage1BuckPolicy(nowMs, true);
        }

        /* 2. Handle TX status alerts */
        uint16_t txBits = static_cast<uint16_t>(alert & (XRING_TCPCI_ALERT_TX_SUCCESS |
                                                         XRING_TCPCI_ALERT_TX_FAILED |
                                                         XRING_TCPCI_ALERT_TX_DISCARDED));
        if (txBits != 0u) {
            (void)busChg_.writeWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT, txBits);
            xring_pd_sink_on_tx_result(&pdCtx_, txBits, nowMs);
        }

        /* 3. Drain RX buffer (up to 4 frames per tick) */
        for (uint32_t rxLoop = 0u; rxLoop < 4u; ++rxLoop) {
            if (rxLoop > 0u) {
                if (!busChg_.readWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT, &alert)) break;
            }
            if ((alert & XRING_TCPCI_ALERT_RX_STATUS) == 0u) break;

            uint8_t hdr4[4] = {};
            if (!busChg_.readBlock(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_RX_BYTE_CNT, hdr4, 4u)) {
                (void)busChg_.writeWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT,
                                            XRING_TCPCI_ALERT_RX_STATUS | XRING_TCPCI_ALERT_RX_OVERFLOW);
                break;
            }
            uint8_t cnt = hdr4[0];
            uint8_t ftype = hdr4[1];
            uint16_t mhdr = static_cast<uint16_t>(hdr4[2]) | (static_cast<uint16_t>(hdr4[3]) << 8);
            uint32_t objs[XRING_PD_MAX_PDOS] = {};
            uint8_t numObjs = 0u;
            if (cnt > 3u) {
                uint8_t dbytes = static_cast<uint8_t>(cnt - 3u);
                if (dbytes > sizeof(objs)) dbytes = sizeof(objs);
                uint8_t rawPayload[28] = {};
                if (busChg_.readBlock(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_RX_DATA, rawPayload, dbytes)) {
                    numObjs = static_cast<uint8_t>(dbytes / 4u);
                    for (uint8_t i = 0u; i < numObjs && i < XRING_PD_MAX_PDOS; ++i) {
                        objs[i] = static_cast<uint32_t>(rawPayload[i * 4u + 0u]) |
                                  (static_cast<uint32_t>(rawPayload[i * 4u + 1u]) << 8) |
                                  (static_cast<uint32_t>(rawPayload[i * 4u + 2u]) << 16) |
                                  (static_cast<uint32_t>(rawPayload[i * 4u + 3u]) << 24);
                    }
                }
            }
            /* Release RX buffer immediately before transmitting reply */
            (void)busChg_.writeWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT,
                                        XRING_TCPCI_ALERT_RX_STATUS | XRING_TCPCI_ALERT_RX_OVERFLOW);

            uint32_t prevCaps = pdCtx_.src_cap_count;
            xring_pd_tx_frame_t tx = {};
            xring_pd_sink_on_rx(&pdCtx_, ftype, mhdr, objs, numObjs, nowMs, &tx);

            if (pdCtx_.src_cap_count != prevCaps) {
                kprintf("[XRING_FC1] PD Source_Capabilities: pdos=%u pps=%u sel=#%u(%umV/%umA)\n",
                        pdCtx_.num_pdos, pdCtx_.num_pps_apdos, pdCtx_.req_pos, pdCtx_.req_mv, pdCtx_.req_ma);
                for (uint8_t pi = 0u; pi < pdCtx_.num_pdos; ++pi) {
                    const auto &p = pdCtx_.pdos[pi];
                    kprintf("[XRING_FC1]   PDO#%u kind=%u %u..%umV %umA raw=0x%08x\n",
                            p.pos, static_cast<unsigned>(p.kind), p.min_mv, p.max_mv, p.max_ma, p.raw);
                }
            }
            if (tx.has_tx) {
                bool txOk = tcpcTransmitFrame(tx);
                if (!txOk) {
                    kprintf("[XRING_FC1] WARN: TCPC TX write failed (len=%u abrt=0x%x)\n",
                            tx.tx_len, busChg_.lastAbortSource());
                }
            }
        }

        /* 4. Clear remaining non-RX alerts */
        uint16_t rem = static_cast<uint16_t>(alert & ~(XRING_TCPCI_ALERT_RX_STATUS |
                                                       XRING_TCPCI_ALERT_RX_HARD_RST | txBits));
        if (rem != 0u) {
            (void)busChg_.writeWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT, rem);
        }

        /* 5. Periodic PD timer step (polite 1-shot Get_Source_Cap probe / timeouts) */
        xring_pd_tx_frame_t tickTx = {};
        xring_pd_sink_tick(&pdCtx_, nowMs, &tickTx);
        if (tickTx.has_tx) {
            bool txOk = tcpcTransmitFrame(tickTx);
            kprintf("[XRING_FC1] PD polite Get_Source_Cap sent=%u\n", txOk ? 1u : 0u);
        }

        if (pdCtx_.state != prevSt) {
            kprintf("[XRING_FC1] PD state %u -> %u contract=%u(%umV/%umA) rx=%u tx=%u/%u\n",
                    static_cast<unsigned>(prevSt), static_cast<unsigned>(pdCtx_.state),
                    pdCtx_.contract_active ? 1u : 0u, pdCtx_.contract_mv, pdCtx_.contract_ma,
                    pdCtx_.rx_count, pdCtx_.tx_count, pdCtx_.tx_fail_count);
            applyStage1BuckPolicy(nowMs, true);
        }
    }

    __attribute__((noinline)) void pollBatteryAndDiag(uint32_t nowMs)
    {
        xring_battery_snapshot_t snap;
        xring_fg_sample_t fgM = {}, fgS = {};
        xring_sc6601a_sample_t chg = {};
        bool pmicChg = false;
        uint32_t tcpcAbrt = 0u, cpMAbrt = 0u, cpSAbrt = 0u;

        /* Preserve history ring across polls */
        memset(&diagScratch_.batt, 0, sizeof(diagScratch_.batt));
        memset(&diagScratch_.fc0, 0, sizeof(diagScratch_.fc0));
        diagScratch_.fc0.fc_stage_cfg = fcStageCfg_;

        if (sampleCount_ == 0u) {
            runBootSelftests(qemuMode_);
        }

        if (qemuMode_) {
            xring_battery_make_qemu_synthetic(&snap);
            fcProbeCount_++;
            diagScratch_.fc0.selftest_ok = xring_fc_stage0_selftest_ok;
            diagScratch_.fc0.probe_count = fcProbeCount_;
        } else {
            (void)sampleBq27z561(&busFgMaster_, &fgM);
            (void)sampleBq27z561(&busFgSlave_, &fgS);
            /* FC-3: Track Master & Slave cell temperatures independently so a 1-poll I2C miss on
             * the hotter cell NEVER drops lastFgTbatMaxDeciC_ by 3 C to trick CP re-entry! */
            lastFgDualValid_ = (fgM.valid && fgS.valid);
            if (fgM.valid) {
                lastFgMasterVbatMv_ = fgM.voltage_mv;
                lastFgMasterTempDeciC_ = static_cast<int32_t>(fgM.raw_temp_0p1k) - 2731;
                seenFgMask_ |= 1u;
            }
            if (fgS.valid) {
                lastFgSlaveVbatMv_ = fgS.voltage_mv;
                lastFgSlaveTempDeciC_ = static_cast<int32_t>(fgS.raw_temp_0p1k) - 2731;
                seenFgMask_ |= 2u;
            }
            if (seenFgMask_ == 0x3u) {
                lastFgVbatMaxMv_ = (lastFgMasterVbatMv_ >= lastFgSlaveVbatMv_) ? lastFgMasterVbatMv_ : lastFgSlaveVbatMv_;
                lastFgTbatMinDeciC_ = (lastFgMasterTempDeciC_ <= lastFgSlaveTempDeciC_) ? lastFgMasterTempDeciC_ : lastFgSlaveTempDeciC_;
                lastFgTbatMaxDeciC_ = (lastFgMasterTempDeciC_ >= lastFgSlaveTempDeciC_) ? lastFgMasterTempDeciC_ : lastFgSlaveTempDeciC_;
            } else if (seenFgMask_ == 0x1u) {
                lastFgVbatMaxMv_ = lastFgMasterVbatMv_;
                lastFgTbatMinDeciC_ = lastFgMasterTempDeciC_;
                lastFgTbatMaxDeciC_ = lastFgMasterTempDeciC_;
            } else if (seenFgMask_ == 0x2u) {
                lastFgVbatMaxMv_ = lastFgSlaveVbatMv_;
                lastFgTbatMinDeciC_ = lastFgSlaveTempDeciC_;
                lastFgTbatMaxDeciC_ = lastFgSlaveTempDeciC_;
            }
            (void)sampleSc6601a(&busChg_, (fcStageCfg_ >= 1u), &chg, &diagScratch_.fc0.sc_cfg);
            lastScStat2_ = 0u;
            lastScReg35Ico_ = 0u;
            if (chg.valid && busChg_.isReady()) {
                (void)busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_CHG_INT_STAT2, &lastScStat2_);
                (void)busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_ICO_CTRL, &lastScReg35Ico_);
            }
            (void)sampleTcpcRo(&busChg_, &diagScratch_.fc0.tcpc, &tcpcAbrt);
            pmicChg = xring_pmic_is_chg_det();
            bool tcpcVbus = (diagScratch_.fc0.tcpc.valid &&
                             ((diagScratch_.fc0.tcpc.power_status & (1u << 2)) != 0u)) ||
                            (fcStageCfg_ >= 1u && lastVbusPresent_);
            xring_battery_combine(&fgM, &fgS, &chg, pmicChg, &snap);
            xring_battery_v2_refine_snapshot(&fgM, &fgS, &chg, pmicChg, false, &snap);
            xring_fc_refine_battery_status(&chg, pmicChg, tcpcVbus,
                                           (fcStageCfg_ >= 1u && pdCtx_.contract_active),
                                           (fcStageCfg_ >= 2u && cpCtrl_.state == XRING_CP_ST_REGULATE),
                                           false, &snap);

            /* Update AdapterDetails from active PD / PPS / MiPPS contract */
            if (fcStageCfg_ >= 1u && pdCtx_.contract_active) {
                snap.external_connected = true;
                snap.external_charge_capable = true;
                if (cpCtrl_.state == XRING_CP_ST_REGULATE && !snap.fully_charged && snap.current_ma > 0) {
                    snap.is_charging = true;
                }
                snap.adapter_mv = pdCtx_.contract_mv;
                snap.adapter_ma = pdCtx_.contract_ma;
                uint32_t effMa = pdCtx_.contract_ma;
                if (cpCtrl_.state != XRING_CP_ST_REGULATE &&
                    lastBuckTarget_.iindpm_ma > 0u && lastBuckTarget_.iindpm_ma < effMa) {
                    effMa = lastBuckTarget_.iindpm_ma;
                }
                uint32_t w = static_cast<uint32_t>((static_cast<uint64_t>(pdCtx_.contract_mv) * effMa) / 1000000ULL);
                snap.adapter_watts = (w > 0u) ? w : 5u;
            } else if (fcStageCfg_ >= 1u && snap.external_connected && lastRpMa_ >= 1500u &&
                       __atomic_load_n(&violin_knob_fc_usb_opt, __ATOMIC_ACQUIRE) != 0u) {
                uint32_t capMa = (lastRpMa_ >= 3000u) ? XRING_FC22_MAX_PASSIVE_RP3A_MA : XRING_FC22_MAX_PASSIVE_RP1P5A_MA;
                if (lastBuckTarget_.iindpm_ma >= 500u && lastBuckTarget_.iindpm_ma <= capMa) {
                    capMa = lastBuckTarget_.iindpm_ma;
                }
                snap.adapter_mv = 5000u;
                snap.adapter_ma = capMa;
                uint32_t w = static_cast<uint32_t>((5000ULL * capMa) / 1000000ULL);
                snap.adapter_watts = (w > 0u) ? w : 5u;
            }

            (void)sampleSc8585Ro(&busFgMaster_, XRING_SC8585_MASTER_ADDR7, &diagScratch_.fc0.cp_master, &cpMAbrt);
            (void)sampleSc8585Ro(&busFgSlave_, XRING_SC8585_SLAVE_ADDR7, &diagScratch_.fc0.cp_slave, &cpSAbrt);
            sampleFcGpiosRo(&diagScratch_.fc0.gpio);
            fcProbeCount_++;
            diagScratch_.fc0.selftest_ok = xring_fc_stage0_selftest_ok;
            diagScratch_.fc0.probe_count = fcProbeCount_;
        }

        lastBattSnap_ = snap;
        publishSnapshot(snap);
        sampleCount_++;

        if (fcStageCfg_ >= 1u && !qemuMode_) {
            applyStage1BuckPolicy(nowMs, sampleCount_ == 1u);
        }

        static uint32_t sLastChgState = 0xFFu;
        static uint32_t sStateTransLogs = 0u;
        uint32_t curState = (snap.external_connected ? 2u : 0u) | (snap.is_charging ? 1u : 0u);
        bool stateChanged = (!qemuMode_) && (sLastChgState != 0xFFu) && (curState != sLastChgState) && (sStateTransLogs < 20u);
        if (!qemuMode_) sLastChgState = curState;
        if (stateChanged) sStateTransLogs++;

        uint32_t vbMv = chg.valid ? xring_sc6601a_adc_to_mv(chg.vbus_adc_be, 3750u) : 0u;
        uint32_t ibMa = chg.valid ? xring_sc6601a_adc_to_mv(chg.ibus_adc_be, 2500u) : 0u;
        uint32_t vbatMv = chg.valid ? xring_sc6601a_adc_to_mv(chg.vbat_adc_be, 1250u) : 0u;

        diagScratch_.batt.sample_count = sampleCount_;
        diagScratch_.batt.qemu_mode = qemuMode_ ? 1u : 0u;
        diagScratch_.batt.fg_mask = snap.fg_mask;
        diagScratch_.batt.soc_pct = snap.soc_pct;
        diagScratch_.batt.voltage_mv = snap.voltage_mv;
        diagScratch_.batt.current_ma = snap.current_ma;
        diagScratch_.batt.temp_centi_c = snap.temp_centi_c;
        diagScratch_.batt.ext_conn = snap.external_connected ? 1u : 0u;
        diagScratch_.batt.is_charging = snap.is_charging ? 1u : 0u;
        diagScratch_.batt.fully_charged = snap.fully_charged ? 1u : 0u;
        diagScratch_.batt.pmic_chg_det = pmicChg ? 1u : 0u;
        diagScratch_.batt.fg_m_flags = fgM.flags;
        diagScratch_.batt.fg_s_flags = fgS.flags;
        diagScratch_.batt.sc_valid = chg.valid ? 1u : 0u;
        diagScratch_.batt.sc_dev_id = chg.dev_id;
        diagScratch_.batt.sc_hk = chg.hk_int_stat;
        diagScratch_.batt.sc_s0 = chg.chg_stat0;
        diagScratch_.batt.sc_s1 = chg.chg_stat1;
        diagScratch_.batt.sc_vbus_mv = vbMv;
        diagScratch_.batt.sc_ibus_ma = ibMa;
        diagScratch_.batt.sc_vbat_mv = vbatMv;
        diagScratch_.batt.state_transitions = sStateTransLogs;
        diagScratch_.batt.v2_selftest_ok = xring_batt_v2_selftest_ok;

        diagScratch_.fc1.selftest_ok = xring_fc_stage1_selftest_ok;
        diagScratch_.fc1.active_stage = fcStageCfg_;
        diagScratch_.fc1.ovp_ready_14v = ovpReady14v_ ? 1u : 0u;
        diagScratch_.fc1.pd_state = static_cast<uint32_t>(pdCtx_.state);
        diagScratch_.fc1.pd_contract_active = pdCtx_.contract_active ? 1u : 0u;
        diagScratch_.fc1.pd_mv = pdCtx_.contract_mv;
        diagScratch_.fc1.pd_ma = pdCtx_.contract_ma;
        diagScratch_.fc1.pd_num_pdos = pdCtx_.num_pdos;
        diagScratch_.fc1.pd_num_pps = pdCtx_.num_pps_apdos;
        diagScratch_.fc1.pd_rx_cnt = pdCtx_.rx_count;
        diagScratch_.fc1.pd_tx_cnt = pdCtx_.tx_count;
        diagScratch_.fc1.pd_tx_fail = pdCtx_.tx_fail_count;
        diagScratch_.fc1.pd_hrst_cnt = pdCtx_.hard_reset_count;
        diagScratch_.fc1.buck_reason = static_cast<uint32_t>(lastBuckTarget_.reason);
        diagScratch_.fc1.buck_chg_en = lastBuckTarget_.chg_enable ? 1u : 0u;
        diagScratch_.fc1.buck_iin_set = lastBuckTarget_.iindpm_ma;
        diagScratch_.fc1.buck_ichg_set = lastBuckTarget_.ichg_ma;
        diagScratch_.fc1.buck_vbat_set = lastBuckTarget_.vbat_reg_mv;
        diagScratch_.fc1.buck_vindpm_set = lastBuckTarget_.vindpm_mv;
        diagScratch_.fc1.wdt_kicks = wdtKicks_;
        diagScratch_.fc1.i2c_err_streak = i2cErrStreak_;
        diagScratch_.fc1.fc2_selftest_ok = xring_fc_stage2_selftest_ok;
        diagScratch_.fc1.cp_state = static_cast<uint32_t>(cpCtrl_.state);
        diagScratch_.fc1.cp_exit_reason = static_cast<uint32_t>(cpCtrl_.last_exit);
        diagScratch_.fc1.cp_ratio = cpCtrl_.active_ratio;
        diagScratch_.fc1.cp_dual = cpCtrl_.dual_active ? 1u : 0u;
        diagScratch_.fc1.cp_vbusp_iso = lastVbuspHi_ ? 1u : 0u;
        diagScratch_.fc1.cp_vbus_mv = lastCpAdcM_.vbus_mv;
        diagScratch_.fc1.cp_ibus_m_ma = lastCpAdcM_.ibus_ma;
        diagScratch_.fc1.cp_ibus_s_ma = lastCpAdcS_.ibus_ma;
        diagScratch_.fc1.cp_tdie_m_decic = lastCpAdcM_.tdie_decic;
        diagScratch_.fc1.cp_tdie_s_decic = lastCpAdcS_.tdie_decic;
        diagScratch_.fc1.cp_wdt_kicks = cpCtrl_.wdt_kicks;
        diagScratch_.fc1.cp_fault_m = lastCpFaultM_;
        diagScratch_.fc1.cp_fault_s = lastCpFaultS_;
        diagScratch_.fc1.fc3_selftest_ok = xring_fc_stage3_selftest_ok;
        diagScratch_.fc1.mipps_state = static_cast<uint32_t>(mippsAuth_.state);
        diagScratch_.fc1.mipps_verified = mippsAuth_.adapter_verified ? 1u : 0u;
        diagScratch_.fc1.mipps_adapter_id = mippsAuth_.adapter_id;
        diagScratch_.fc1.mipps_caps_refreshed = mippsAuth_.caps_refreshed ? 1u : 0u;
        diagScratch_.fc1.fg_auth_mask = fgAuthMask_;
        diagScratch_.fc1.ffc_authorized = ((fcStageCfg_ >= 3u) && mippsAuth_.adapter_verified && (fgAuthMask_ == 0x3u)) ? 1u : 0u;
        diagScratch_.fc1.v22_selftest_ok = __atomic_load_n(&xring_fc_v22_selftest_ok, __ATOMIC_ACQUIRE);
        diagScratch_.fc1.usb_opt_enabled = (__atomic_load_n(&violin_knob_fc_usb_opt, __ATOMIC_ACQUIRE) != 0u) ? 1u : 0u;
        diagScratch_.fc1.last_rp_ma = lastRpMa_;
        diagScratch_.fc1.sc_stat2 = lastScStat2_;
        diagScratch_.fc1.sc_reg33_vindpm = diagScratch_.fc0.sc_cfg.reg33_vindpm;
        diagScratch_.fc1.sc_reg34_iindpm = diagScratch_.fc0.sc_cfg.reg34_iindpm;
        diagScratch_.fc1.sc_reg35_ico = lastScReg35Ico_;

        if (!qemuMode_ && ((nowMs - lastHistPushMs_) >= kHistIntervalMs || stateChanged || sampleCount_ == 1u)) {
            xring_fc_hist_entry_t he = {};
            he.uptime_s = nowMs / 1000u;
            he.stage = static_cast<uint8_t>(fcStageCfg_);
            he.pd_state = static_cast<uint8_t>(pdCtx_.state);
            he.soc_pct = static_cast<uint8_t>(snap.soc_pct);
            he.chg_stat = (cpCtrl_.state == XRING_CP_ST_REGULATE)
                              ? static_cast<uint8_t>(0x80u | (cpCtrl_.active_ratio & 0x7u) | (cpCtrl_.dual_active ? 0x10u : 0u))
                              : static_cast<uint8_t>((chg.chg_stat1 >> 5) & 0x7u);
            he.pd_mv = static_cast<uint16_t>(pdCtx_.contract_mv);
            he.pd_ma = static_cast<uint16_t>(pdCtx_.contract_ma);
            he.sc_vbus_mv = static_cast<uint16_t>((cpCtrl_.state >= XRING_CP_ST_TUNE_VBUS && lastCpAdcM_.vbus_mv > 0u)
                                                      ? lastCpAdcM_.vbus_mv : vbMv);
            he.sc_ibus_ma = static_cast<uint16_t>((cpCtrl_.state >= XRING_CP_ST_OPEN_MASTER)
                                                      ? (lastCpAdcM_.ibus_ma + (cpCtrl_.dual_active ? lastCpAdcS_.ibus_ma : 0u))
                                                      : ibMa);
            he.batt_mv = static_cast<uint16_t>(snap.voltage_mv);
            he.batt_ma = static_cast<int16_t>(snap.current_ma);
            he.temp_deci_c = static_cast<int16_t>(snap.temp_centi_c / 10);
            he.ichg_set_ma = static_cast<uint16_t>(lastBuckTarget_.ichg_ma);
            he.iin_set_ma = static_cast<uint16_t>(lastBuckTarget_.iindpm_ma);
            xring_fc_hist_push(&diagScratch_.hist, &he);
            lastHistPushMs_ = nowMs;
        }

        publishChargerDiagCache(diagScratch_);

        if (qemuMode_ && sampleCount_ == 1u) {
            static char cdBuf[1536];
            size_t cdLen = xring_charger_diag_snapshot_text(cdBuf, sizeof(cdBuf));
            bool cdOk = (cdLen > 60u && cdLen < sizeof(cdBuf));
            kprintf("[XRING_BATT] charger_diag_selftest=%s(len=%u)\n",
                    cdOk ? "PASS" : "FAIL", static_cast<unsigned>(cdLen));
        }

        if (sampleCount_ <= 3u || stateChanged) {
            kprintf("[XRING_BATT] sample #%u qemu=%u fg=0x%x sc=%u soc=%u%% mv=%u ma=%d temp=%d ext=%u chg=%u full=%u\n",
                    sampleCount_, qemuMode_ ? 1u : 0u, snap.fg_mask,
                    snap.charger_ic_present ? 1u : 0u, snap.soc_pct, snap.voltage_mv,
                    snap.current_ma, snap.temp_centi_c,
                    snap.external_connected ? 1u : 0u,
                    snap.is_charging ? 1u : 0u,
                    snap.fully_charged ? 1u : 0u);
            if (!qemuMode_) {
                kprintf("[XRING_BATT] sc_raw id=0x%02x hk=0x%02x s0=0x%02x s1=0x%02x s2=0x%02x vb=%u ib=%u fgf=(0x%x,0x%x) pmic=%u\n",
                        chg.dev_id, chg.hk_int_stat, chg.chg_stat0, chg.chg_stat1, lastScStat2_,
                        vbMv, ibMa, fgM.flags, fgS.flags, pmicChg ? 1u : 0u);
                const auto &fc = diagScratch_.fc0;
                kprintf("[XRING_FC0] #%u st=%u tcpc=(ok=%u vid=0x%04x pid=0x%04x did=0x%04x cc=0x%02x pwr=0x%02x role=0x%02x ctrl=0x%02x flt=0x%02x alert=0x%04x abrt=0x%x)\n",
                        sampleCount_, fc.selftest_ok, fc.tcpc.valid ? 1u : 0u,
                        fc.tcpc.vid, fc.tcpc.pid, fc.tcpc.did,
                        fc.tcpc.cc_status, fc.tcpc.power_status, fc.tcpc.role_ctrl,
                        fc.tcpc.tcpc_ctrl, fc.tcpc.fault_status, fc.tcpc.alert, tcpcAbrt);
                kprintf("[XRING_FC0] cp_m=(ok=%u id=0x%02x m=%u st=0x%02x ct=0x%02x ovpg=0x%02x ins=0x%02x uovp=0x%02x wdt=0x%02x adc=0x%02x abrt=0x%x) cp_s=(ok=%u id=0x%02x m=%u st=0x%02x ct=0x%02x ovpg=0x%02x ins=0x%02x uovp=0x%02x wdt=0x%02x adc=0x%02x abrt=0x%x)\n",
                        fc.cp_master.valid ? 1u : 0u, fc.cp_master.dev_id, fc.cp_master.reg0e_mode & 0x7u,
                        fc.cp_master.reg0a_stat0, fc.cp_master.reg0b_ctrl0, fc.cp_master.reg0f_ovpgate,
                        fc.cp_master.reg10_insert, fc.cp_master.reg03_usb_ovp, fc.cp_master.reg0d_wdt,
                        fc.cp_master.reg15_adc_ctrl, cpMAbrt,
                        fc.cp_slave.valid ? 1u : 0u, fc.cp_slave.dev_id, fc.cp_slave.reg0e_mode & 0x7u,
                        fc.cp_slave.reg0a_stat0, fc.cp_slave.reg0b_ctrl0, fc.cp_slave.reg0f_ovpgate,
                        fc.cp_slave.reg10_insert, fc.cp_slave.reg03_usb_ovp, fc.cp_slave.reg0d_wdt,
                        fc.cp_slave.reg15_adc_ctrl, cpSAbrt);
                kprintf("[XRING_FC0] sc_cfg=(ok=%u ovp=0x%02x[vac=%u,vb=%u] hk=0x%02x[wdt=%u] adc=0x%02x/0x%02x vbat=%u ichg=%u iin=%u vindpm=%u[r33=0x%02x,vbt=%u] ico=0x%02x cctrl=0x%02x) gpio=(b=%u/0x%x ok=0x%x g107=%u g119=%u g212=%u g6ddr=0x%x mux=0x%x,0x%x,0x%x)\n",
                        fc.sc_cfg.valid ? 1u : 0u, fc.sc_cfg.reg04_ovp,
                        fc.sc_cfg.valid ? xring_fc_sc6601a_vac_ovp_mv(fc.sc_cfg.reg04_ovp) : 0u,
                        fc.sc_cfg.valid ? xring_fc_sc6601a_vbus_ovp_mv(fc.sc_cfg.reg04_ovp) : 0u,
                        fc.sc_cfg.reg07_hk_ctrl,
                        fc.sc_cfg.valid ? xring_fc_sc6601a_wdt_ms(fc.sc_cfg.reg07_hk_ctrl) : 0u,
                        fc.sc_cfg.reg0f_adc_ctrl0, fc.sc_cfg.reg10_adc_ctrl1,
                        fc.sc_cfg.valid ? xring_fc_sc6601a_vbat_reg_mv(fc.sc_cfg.reg31_vbat) : 0u,
                        fc.sc_cfg.valid ? xring_fc_sc6601a_ichg_ma(fc.sc_cfg.reg32_ichg) : 0u,
                        fc.sc_cfg.valid ? xring_fc_sc6601a_iindpm_ma(fc.sc_cfg.reg34_iindpm) : 0u,
                        fc.sc_cfg.valid ? xring_sc6601a_decode_vindpm_mv(fc.sc_cfg.reg33_vindpm) : 0u,
                        fc.sc_cfg.reg33_vindpm,
                        xring_sc6601a_decode_vindpm_vbat_trk(fc.sc_cfg.reg33_vindpm),
                        lastScReg35Ico_, fc.sc_cfg.reg3c_chg_ctrl,
                        fc.gpio.banks_ready_count, fc.gpio.banks_ready_mask, fc.gpio.valid_bits_mask,
                        fc.gpio.g107_cp_m_nlpm, fc.gpio.g119_cp_s_nlpm, fc.gpio.g212_vbusp,
                        fc.gpio.g6_ddr, fc.gpio.mux_g107, fc.gpio.mux_g119, fc.gpio.mux_g212);
            }
        }
        lastBattPollMs_ = nowMs;
    }

    uint32_t nextTimerDelayMs() const
    {
        if (qemuMode_ || fcStageCfg_ == 0u) {
            return kBattPollMs;
        }
        bool mippsActive = (fcStageCfg_ >= 3u && pdCtx_.contract_active && pdCtx_.num_pdos >= 2u &&
                            mippsAuth_.state > XRING_MIPPS_ST_IDLE && mippsAuth_.state < XRING_MIPPS_ST_VERIFIED);
        return (xring_pd_sink_needs_fast_poll(&pdCtx_) || mippsActive) ? kPdFastPollMs : kPdSteadyPollMs;
    }

    void onTickLocked()
    {
        uint32_t nowMs = monotonicNowMs();
        if (fcStageCfg_ >= 1u && !qemuMode_) {
            stepStage1Pd(nowMs);
        }
        if (fcStageCfg_ >= 3u && !qemuMode_) {
            stepStage3FgAuth(nowMs);
            stepStage3MiPpsAuth(nowMs);
        }
        if (fcStageCfg_ >= 2u && !qemuMode_) {
            stepStage2ChargePump(nowMs);
        }
        if (fcStageCfg_ >= 1u && !qemuMode_ && __atomic_exchange_n(&gFc22ReapplyPending, 0u, __ATOMIC_ACQ_REL) != 0u) {
            applyStage1BuckPolicy(nowMs, true);
        }
        if (sampleCount_ == 0u || (nowMs - lastBattPollMs_) >= kBattPollMs) {
            pollBatteryAndDiag(nowMs);
        }
    }

    static void onTimer(OSObject *owner, IOTimerEventSource *src)
    {
        auto *self = OSDynamicCast(XringBattery, owner);
        if (!self || __atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) return;

        if (self->fcLock_ != nullptr) IOLockLock(self->fcLock_);
        if (!__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) {
            self->onTickLocked();
        }
        uint32_t delayMs = self->nextTimerDelayMs();
        if (self->fcLock_ != nullptr) IOLockUnlock(self->fcLock_);

        if (!__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) {
            src->setTimeoutMS(delayMs);
        }
    }

public:
    void prepareReboot()
    {
        if (fcLock_ != nullptr) IOLockLock(fcLock_);
        bool wasStopping = __atomic_exchange_n(&stopping_, true, __ATOMIC_ACQ_REL);
        if (!wasStopping) {
            if (pollTimer_) {
                pollTimer_->cancelTimeout();
            }
            if (fcStageCfg_ >= 1u && !qemuMode_ && busChg_.isReady()) {
                dumpRecentHistory("prepare_reboot", 16u);
                /* 0. Stage 2/3: Synchronous dual-SC8585 stop -> 5V -> VBUS<12V -> vbusp=0 */
                cpSafeShutdownHw("prepare_reboot");
                /* 1. If PD > 5V, cleanly request 5V PDO #1 and wait briefly for drop */
                xring_pd_tx_frame_t tx5v = {};
                if (xring_pd_sink_build_safe_5v_request_at(&pdCtx_, monotonicNowMs(), &tx5v)) {
                    (void)tcpcTransmitFrame(tx5v);
                    for (uint32_t waitMs = 0u; waitMs < 200u; waitMs += 20u) {
                        IOSleep(20);
                        uint16_t al = 0u;
                        if (busChg_.readWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT, &al) && al != 0u) {
                            (void)busChg_.writeWord16LE(XRING_SC660X_TCPC_ADDR7, XRING_TCPCI_REG_ALERT, al);
                        }
                    }
                }
                /* 2. Restore safe UEFI-equivalent SC6601A Buck defaults (500mA/500mA, WDT OFF, ADC unfrozen) */
                uint8_t hk07 = 0u, r33 = 0u, r3c = 0u, adc0 = 0u;
                if (busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_ADC_CTRL, &adc0)) {
                    (void)busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_ADC_CTRL,
                                            static_cast<uint8_t>(adc0 & ~XRING_SC_ADC_FREEZE_BIT));
                }
                if (busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VINDPM, &r33)) {
                    (void)busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_VINDPM,
                                            xring_sc6601a_encode_vindpm(4500u, r33));
                }
                (void)busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_IINDPM, xring_sc6601a_encode_iindpm(500u));
                (void)busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_ICHG_CC, xring_sc6601a_encode_ichg(500u));
                if (busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_CHG_CTRL, &r3c)) {
                    (void)busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_CHG_CTRL,
                                            xring_sc6601a_encode_chg_ctrl(r3c, true, false));
                }
                if (busChg_.readReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_CTRL, &hk07)) {
                    (void)busChg_.writeReg8(XRING_SC6601A_ADDR7, XRING_SC_REG_HK_CTRL,
                                            xring_sc6601a_encode_hk_ctrl_wdt(hk07, XRING_SC_WDT_OFF, true));
                }
                if (cpNlpmActive_) {
                    if (xring_gpio_bank_is_ready(XRING_FC_GPIO_CP_M_NLPM_BANK)) {
                        (void)xring_gpio_set_bank_bit_output(XRING_FC_GPIO_CP_M_NLPM_BANK, XRING_FC_GPIO_CP_M_NLPM_BIT, false);
                    }
                    if (xring_gpio_bank_is_ready(XRING_FC_GPIO_CP_S_NLPM_BANK)) {
                        (void)xring_gpio_set_bank_bit_output(XRING_FC_GPIO_CP_S_NLPM_BANK, XRING_FC_GPIO_CP_S_NLPM_BIT, false);
                    }
                    cpNlpmActive_ = false;
                }
                kprintf("[XRING_FC1] prepareReboot teardown complete (5V/500mA safe restored, WDT=0)\n");
            }
        }
        if (fcLock_ != nullptr) IOLockUnlock(fcLock_);
    }

    bool init(void) override
    {
        if (!IOPMPowerSource::init()) return false;
        fcLock_ = IOLockAlloc();
        symFullyCharged_    = OSSymbol::withCStringNoCopy(kIOPMFullyChargedKey);
        symRawExtConn_      = OSSymbol::withCStringNoCopy("AppleRawExternalConnected");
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
        if (!IOPMPowerSource::start(provider)) return false;

        uint32_t isQemu = 0u;
        (void)PE_parse_boot_argn("violin_qemu", &isQemu, sizeof(isQemu));
        qemuMode_ = (isQemu == 1u);

        uint32_t fcStage = 0u;
        (void)PE_parse_boot_argn("xring-fc-stage", &fcStage, sizeof(fcStage));
        /* Stages: 0=RO probe, 1=18W PD Buck, 2=33-65W PPS Dual-CP, 3=90-120W MiPPS+FG Auth */
        fcStageCfg_ = (fcStage <= 3u) ? fcStage : 3u;
        xring_fc_active_stage = fcStageCfg_;
        xring_pd_sink_init(&pdCtx_, (fcStageCfg_ >= 2u) ? XRING_PD_PPS_MAX_VBUS_MV : XRING_PD_STAGE1_MAX_VBUS_MV);
        xring_cp_ctrl_init(&cpCtrl_);
        xring_mipps_auth_init(&mippsAuth_, mach_absolute_time() ^ 0x56494F4C494E3132ULL);

        if (!qemuMode_) {
            (void)xring_gpio_probe_all();
            ensureI2c9PinmuxNonSecure();
            bool ok6  = busChg_.initFromAdt("/arm-io/i2c6", kPeriCrgI2c6Bit, "i2c6");
            bool ok9  = busFgSlave_.initFromAdt("/arm-io/i2c9", kPeriCrgI2c9Bit, "i2c9");
            bool ok20 = busFgMaster_.initFromAdt("/arm-io/i2c20", kPeriCrgI2c20Bit, "i2c20");
            kprintf("[XRING_BATT] buses init i2c6(sc)=%u i2c9(fg_s)=%u i2c20(fg_m)=%u fc_stage=%u\n",
                    ok6 ? 1u : 0u, ok9 ? 1u : 0u, ok20 ? 1u : 0u, fcStageCfg_);
            if (fcStageCfg_ >= 1u) {
                initStage1Hardware(monotonicNowMs());
            }
        }

        const OSSymbol *mfg = OSSymbol::withCString("Xiaomi");
        const OSSymbol *mod = OSSymbol::withCString("O81A_10610mAh");
        if (mfg) { setManufacturer(const_cast<OSSymbol *>(mfg)); mfg->release(); }
        if (mod) { setModel(const_cast<OSSymbol *>(mod)); mod->release(); }

        if (fcLock_ != nullptr) IOLockLock(fcLock_);
        onTickLocked();
        uint32_t initDelay = nextTimerDelayMs();
        if (fcLock_ != nullptr) IOLockUnlock(fcLock_);

        workLoop_ = IOWorkLoop::workLoop();
        if (workLoop_) {
            pollTimer_ = IOTimerEventSource::timerEventSource(this, &XringBattery::onTimer);
            if (pollTimer_ && workLoop_->addEventSource(pollTimer_) == kIOReturnSuccess) {
                pollTimer_->setTimeoutMS(initDelay);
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
            if (workLoop_) workLoop_->removeEventSource(pollTimer_);
            OSSafeReleaseNULL(pollTimer_);
        }
        IOPMPowerSource::stop(provider);
    }

    void free(void) override
    {
        if (fcLock_ != nullptr) {
            IOLockFree(fcLock_);
            fcLock_ = nullptr;
        }
        OSSafeReleaseNULL(workLoop_);
        OSSafeReleaseNULL(symFullyCharged_);
        OSSafeReleaseNULL(symRawExtConn_);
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

static bool readCombinedDiagSnapshot(CombinedDiagCache *out)
{
    if (out == nullptr) return false;
    for (uint32_t tries = 0u; tries < 64u; ++tries) {
        uint32_t s1 = __atomic_load_n(&gChargerDiagSeq, __ATOMIC_ACQUIRE);
        if ((s1 & 1u) != 0u) continue;
        *out = gChargerDiag;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&gChargerDiagSeq, __ATOMIC_ACQUIRE);
        if (s1 == s2) return true;
    }
    return false;
}

extern "C" size_t xring_charger_diag_snapshot_text(char *out, size_t cap)
{
    if (out == nullptr || cap < 2u) return 0u;
    CombinedDiagCache copy = {};
    (void)readCombinedDiagSnapshot(&copy);
    size_t pos = xring_charger_diag_format_text(&copy.batt, out, cap);
    pos = xring_fc_stage0_append_text(&copy.fc0, out, cap, pos);
    pos = appendFc1DiagText(copy.fc1, out, cap, pos);
    pos = xring_fc_hist_append_text(&copy.hist, 12u, out, cap, pos);
    return pos;
}

extern "C" size_t xring_fc_format_hb_line(char *out, size_t cap)
{
    if (out == nullptr || cap < 2u) return 0u;
    xring_charger_diag_cache_t b = {};
    xring_fc_stage0_probe_t fc0 = {};
    Fc1DiagState fc1 = {};
    for (uint32_t tries = 0u; tries < 64u; ++tries) {
        uint32_t s1 = __atomic_load_n(&gChargerDiagSeq, __ATOMIC_ACQUIRE);
        if ((s1 & 1u) != 0u) continue;
        b = gChargerDiag.batt;
        fc0 = gChargerDiag.fc0;
        fc1 = gChargerDiag.fc1;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&gChargerDiagSeq, __ATOMIC_ACQUIRE);
        if (s1 == s2) break;
    }
    size_t pos = 0u;
    if (fc1.active_stage == 0u) {
        xring_cdiag_puts(out, cap, &pos, "[XRING_FC0_HB] stg=0 st=");
        xring_cdiag_putu(out, cap, &pos, fc0.selftest_ok);
        xring_cdiag_puts(out, cap, &pos, " pr=");
        xring_cdiag_putu(out, cap, &pos, fc0.probe_count);
        xring_cdiag_puts(out, cap, &pos, " tcpc=");
        xring_cdiag_putu(out, cap, &pos, fc0.tcpc.valid ? 1u : 0u);
        xring_cdiag_puts(out, cap, &pos, "(0x");
        xring_cdiag_putx(out, cap, &pos, fc0.tcpc.vid);
        xring_cdiag_puts(out, cap, &pos, "/0x");
        xring_cdiag_putx(out, cap, &pos, fc0.tcpc.pid);
        xring_cdiag_puts(out, cap, &pos, ",cc=0x");
        xring_cdiag_putx(out, cap, &pos, fc0.tcpc.cc_status);
        xring_cdiag_puts(out, cap, &pos, ") cp=(m:0x");
        xring_cdiag_putx(out, cap, &pos, fc0.cp_master.dev_id);
        xring_cdiag_puts(out, cap, &pos, ",s:0x");
        xring_cdiag_putx(out, cap, &pos, fc0.cp_slave.dev_id);
        xring_cdiag_puts(out, cap, &pos, ") g=(b:");
        xring_cdiag_putu(out, cap, &pos, fc0.gpio.banks_ready_count);
        xring_cdiag_puts(out, cap, &pos, ",107:");
        xring_cdiag_putu(out, cap, &pos, fc0.gpio.g107_cp_m_nlpm);
        xring_cdiag_puts(out, cap, &pos, ",119:");
        xring_cdiag_putu(out, cap, &pos, fc0.gpio.g119_cp_s_nlpm);
        xring_cdiag_puts(out, cap, &pos, ",212:");
        xring_cdiag_putu(out, cap, &pos, fc0.gpio.g212_vbusp);
        xring_cdiag_puts(out, cap, &pos, ")");
    } else {
        xring_cdiag_puts(out, cap, &pos, "[XRING_FC1_HB] stg=");
        xring_cdiag_putu(out, cap, &pos, fc1.active_stage);
        xring_cdiag_puts(out, cap, &pos, " st=");
        xring_cdiag_putu(out, cap, &pos, fc1.selftest_ok);
        xring_cdiag_puts(out, cap, &pos, " pd=");
        xring_cdiag_putu(out, cap, &pos, fc1.pd_state);
        xring_cdiag_puts(out, cap, &pos, "(");
        xring_cdiag_putu(out, cap, &pos, fc1.pd_mv);
        xring_cdiag_puts(out, cap, &pos, "mV/");
        xring_cdiag_putu(out, cap, &pos, fc1.pd_ma);
        xring_cdiag_puts(out, cap, &pos, "mA,rx=");
        xring_cdiag_putu(out, cap, &pos, fc1.pd_rx_cnt);
        xring_cdiag_puts(out, cap, &pos, ") vb=");
        xring_cdiag_putu(out, cap, &pos, b.sc_vbus_mv);
        xring_cdiag_puts(out, cap, &pos, " ib=");
        xring_cdiag_putu(out, cap, &pos, b.sc_ibus_ma);
        xring_cdiag_puts(out, cap, &pos, " bat=");
        xring_cdiag_putu(out, cap, &pos, b.voltage_mv);
        xring_cdiag_puts(out, cap, &pos, "mV/");
        xring_cdiag_puti(out, cap, &pos, b.current_ma);
        xring_cdiag_puts(out, cap, &pos, "mA soc=");
        xring_cdiag_putu(out, cap, &pos, b.soc_pct);
        xring_cdiag_puts(out, cap, &pos, "% set=");
        xring_cdiag_putu(out, cap, &pos, fc1.buck_iin_set);
        xring_cdiag_puts(out, cap, &pos, "/");
        xring_cdiag_putu(out, cap, &pos, fc1.buck_ichg_set);
        xring_cdiag_puts(out, cap, &pos, "/");
        xring_cdiag_putu(out, cap, &pos, fc1.buck_vindpm_set);
        xring_cdiag_puts(out, cap, &pos, " s2=0x");
        xring_cdiag_putx(out, cap, &pos, fc1.sc_stat2);
        xring_cdiag_puts(out, cap, &pos, " wdt_k=");
        xring_cdiag_putu(out, cap, &pos, fc1.wdt_kicks);
        if (fc1.active_stage >= 2u) {
            xring_cdiag_puts(out, cap, &pos, " cp=");
            xring_cdiag_putu(out, cap, &pos, fc1.cp_state);
            xring_cdiag_puts(out, cap, &pos, "(r=");
            xring_cdiag_putu(out, cap, &pos, fc1.cp_ratio);
            xring_cdiag_puts(out, cap, &pos, ",d=");
            xring_cdiag_putu(out, cap, &pos, fc1.cp_dual);
            xring_cdiag_puts(out, cap, &pos, ",iso=");
            xring_cdiag_putu(out, cap, &pos, fc1.cp_vbusp_iso);
            xring_cdiag_puts(out, cap, &pos, ",vb=");
            xring_cdiag_putu(out, cap, &pos, fc1.cp_vbus_mv);
            xring_cdiag_puts(out, cap, &pos, ",ib=");
            xring_cdiag_putu(out, cap, &pos, fc1.cp_ibus_m_ma + fc1.cp_ibus_s_ma);
            xring_cdiag_puts(out, cap, &pos, ")");
        }
        if (fc1.active_stage >= 3u) {
            xring_cdiag_puts(out, cap, &pos, " auth=(mi=");
            xring_cdiag_putu(out, cap, &pos, fc1.mipps_verified);
            xring_cdiag_puts(out, cap, &pos, ",st=");
            xring_cdiag_putu(out, cap, &pos, fc1.mipps_state);
            xring_cdiag_puts(out, cap, &pos, ",fg=0x");
            xring_cdiag_putx(out, cap, &pos, fc1.fg_auth_mask);
            xring_cdiag_puts(out, cap, &pos, ",ffc=");
            xring_cdiag_putu(out, cap, &pos, fc1.ffc_authorized);
            xring_cdiag_puts(out, cap, &pos, ")");
        }
    }
    out[pos] = '\0';
    return pos;
}


extern "C" int xring_fc_v22_run_selftest_c(uint32_t *passed_out)
{
    uint32_t p = 0u;
    int rc = xring_buck_v22_run_selftest(&p);
    if (passed_out != nullptr) {
        *passed_out = p;
    }
    __atomic_store_n(&xring_fc_v22_selftest_ok, (rc == 0 && p == 6u) ? 1u : 0u, __ATOMIC_RELEASE);
    return rc;
}

extern "C" int xring_fc_v22_apply_knob(void)
{
    uint32_t v = __atomic_load_n(&violin_knob_fc_usb_opt, __ATOMIC_ACQUIRE);
    if (v > 1u) {
        v = 1u;
        __atomic_store_n(&violin_knob_fc_usb_opt, v, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&gFc22ReapplyPending, 1u, __ATOMIC_RELEASE);
    return 0;
}

extern "C" size_t xring_fc_v22_format_diag(char *out, size_t cap)
{
    if (out == nullptr || cap < 2u) return 0u;
    xring_charger_diag_cache_t b = {};
    Fc1DiagState fc1 = {};
    for (uint32_t tries = 0u; tries < 64u; ++tries) {
        uint32_t s1 = __atomic_load_n(&gChargerDiagSeq, __ATOMIC_ACQUIRE);
        if ((s1 & 1u) != 0u) continue;
        b = gChargerDiag.batt;
        fc1 = gChargerDiag.fc1;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&gChargerDiagSeq, __ATOMIC_ACQUIRE);
        if (s1 == s2) break;
    }
    uint32_t inMw = static_cast<uint32_t>((static_cast<uint64_t>(b.sc_vbus_mv) * b.sc_ibus_ma) / 1000ULL);
    uint32_t optVal = (__atomic_load_n(&violin_knob_fc_usb_opt, __ATOMIC_ACQUIRE) != 0u) ? 1u : 0u;
    uint32_t stVal = __atomic_load_n(&xring_fc_v22_selftest_ok, __ATOMIC_ACQUIRE);
    size_t pos = 0u;
    xring_cdiag_puts(out, cap, &pos, "fc_usb: opt=");
    xring_cdiag_putu(out, cap, &pos, optVal);
    xring_cdiag_puts(out, cap, &pos, " st=");
    xring_cdiag_putu(out, cap, &pos, stVal);
    xring_cdiag_puts(out, cap, &pos, " rp=");
    xring_cdiag_putu(out, cap, &pos, fc1.last_rp_ma);
    xring_cdiag_puts(out, cap, &pos, " pd=");
    xring_cdiag_putu(out, cap, &pos, fc1.pd_state);
    xring_cdiag_puts(out, cap, &pos, "(");
    xring_cdiag_putu(out, cap, &pos, fc1.pd_mv);
    xring_cdiag_puts(out, cap, &pos, "/");
    xring_cdiag_putu(out, cap, &pos, fc1.pd_ma);
    xring_cdiag_puts(out, cap, &pos, ") vb=");
    xring_cdiag_putu(out, cap, &pos, b.sc_vbus_mv);
    xring_cdiag_puts(out, cap, &pos, " ib=");
    xring_cdiag_putu(out, cap, &pos, b.sc_ibus_ma);
    xring_cdiag_puts(out, cap, &pos, " in_mw=");
    xring_cdiag_putu(out, cap, &pos, inMw);
    xring_cdiag_puts(out, cap, &pos, " bat=");
    xring_cdiag_putu(out, cap, &pos, b.voltage_mv);
    xring_cdiag_puts(out, cap, &pos, "/");
    xring_cdiag_puti(out, cap, &pos, b.current_ma);
    xring_cdiag_puts(out, cap, &pos, "mA soc=");
    xring_cdiag_putu(out, cap, &pos, b.soc_pct);
    xring_cdiag_puts(out, cap, &pos, "% set=");
    xring_cdiag_putu(out, cap, &pos, fc1.buck_iin_set);
    xring_cdiag_puts(out, cap, &pos, "/");
    xring_cdiag_putu(out, cap, &pos, fc1.buck_ichg_set);
    xring_cdiag_puts(out, cap, &pos, "/");
    xring_cdiag_putu(out, cap, &pos, fc1.buck_vindpm_set);
    xring_cdiag_puts(out, cap, &pos, " r33=0x");
    xring_cdiag_putx(out, cap, &pos, fc1.sc_reg33_vindpm);
    xring_cdiag_puts(out, cap, &pos, "(");
    xring_cdiag_putu(out, cap, &pos, xring_sc6601a_decode_vindpm_mv(fc1.sc_reg33_vindpm));
    xring_cdiag_puts(out, cap, &pos, ",vbt=");
    xring_cdiag_putu(out, cap, &pos, xring_sc6601a_decode_vindpm_vbat_trk(fc1.sc_reg33_vindpm));
    xring_cdiag_puts(out, cap, &pos, ") r35=0x");
    xring_cdiag_putx(out, cap, &pos, fc1.sc_reg35_ico);
    xring_cdiag_puts(out, cap, &pos, " s2=0x");
    xring_cdiag_putx(out, cap, &pos, fc1.sc_stat2);
    xring_cdiag_puts(out, cap, &pos, "(vd=");
    xring_cdiag_putu(out, cap, &pos, (fc1.sc_stat2 & XRING_SC_STAT2_VINDPM_BIT) ? 1u : 0u);
    xring_cdiag_puts(out, cap, &pos, ",id=");
    xring_cdiag_putu(out, cap, &pos, (fc1.sc_stat2 & XRING_SC_STAT2_IINDPM_BIT) ? 1u : 0u);
    xring_cdiag_puts(out, cap, &pos, ",ico=");
    xring_cdiag_putu(out, cap, &pos, (fc1.sc_stat2 & XRING_SC_STAT2_ICO_BIT) ? 1u : 0u);
    xring_cdiag_puts(out, cap, &pos, ")");
    out[pos] = '\0';
    return pos;
}
