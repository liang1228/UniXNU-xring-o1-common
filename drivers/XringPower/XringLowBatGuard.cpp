// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringLowBatGuard.cpp — Clean-Room XNU Pre-UVLO Low-Battery Protection Plugin
 *
 * Target: Xiaomi Pad 7S Pro (violin / O81A / XRING O1 / iPadOS 27.0.1 24A446 arm64e RELEASE)
 *
 * Architectural Guarantees:
 *   - ZERO new OSMetaClass subclasses (0 PAC vtables in __DATA_CONST; pac_classes: []).
 *   - ZERO __ubsan symbols (-fno-sanitize=all -fno-sanitize=undefined).
 *   - ZERO __mod_init_func constructors, ZERO `dc ivac` instructions.
 *   - ZERO I2C6 accesses (reads atomic telemetry snapshots exported by XringBattery,
 *     so zero bus race with XringBatteryFastCharge!).
 *   - Strictly QEMU-bypassed (`violin_qemu=1` -> 0 worker shutdown, 0 backlight/SMC actions).
 *   - Warning stage: discharging && (vbat <= 3350 mV || soc <= 3%) sustained >= 10s
 *     -> log warning + cap `violin_backlight_max_reg` & push dimmed `brightness-nits`
 *        via AppleARMBacklight::setProperties() (NEVER touches KTZ8866A 0x08!).
 *   - Critical pre-UVLO stage: discharging && (vbat <= 3200 mV ||
 *     (soc <= 1% && vbat <= 3300 mV)) sustained >= 15s (with strict `vbat >= 2000 mV`
 *     sensor sanity floor!) -> graceful storage/battery/PMIC teardown + direct
 *     PSCI_SYSTEM_OFF (0x84000008) BEFORE 2523 mV hardware UVLO cutoff!
 *   - Plugs cleanly into Wave 2.1 via `violin-driver-plugin-v1` (`lowbat.plugin.json`).
 */

#include "XringLowBatGuardCore.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSObject.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {

void kprintf(const char *fmt, ...);
kern_return_t kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *);
void thread_deallocate(thread_t);

/* Exported battery telemetry globals from XringBattery (zero I2C6 race!) */
extern volatile uint32_t xring_batt_ready;
extern volatile uint32_t xring_batt_fg_mask;
extern volatile uint32_t xring_batt_soc;
extern volatile uint32_t xring_batt_mv;
extern volatile int32_t  xring_batt_ma;
extern volatile uint32_t xring_batt_charging;
extern volatile uint32_t xring_batt_ext_conn;

/* Exported backlight cap knob (NEVER writes KTZ8866A 0x08) */
extern volatile uint32_t violin_backlight_max_reg;

/* Exported graceful teardown hooks (verified in Wave 2 RELEASE kernel) */
extern void xring_battery_prepare_reboot(void);
extern void xring_pmic_prepare_reboot(void);
extern void violin_storage_prepare_reboot(void);

/* Runtime COM4 knob (violin-driver-plugin-v1): enabled=1 by default on live silicon */
volatile uint32_t violin_knob_lowbat_guard = 1u;

/* Deterministic selftest & live telemetry globals */
volatile uint32_t xring_lowbat_selftest_ok = 0u;
volatile uint32_t xring_lowbat_ready       = 0u;
volatile uint32_t xring_lowbat_stage       = 0u;
volatile uint32_t xring_lowbat_dimmed      = 0u;

int    xring_lowbat_selftest(uint32_t *passed_out);
int    xring_lowbat_boot_init(void);
int    xring_lowbat_apply_runtime_knob(void);
size_t xring_lowbat_format_diag(char *out, size_t cap);
void   xring_lowbat_prepare_reboot(void);

} // extern "C"

namespace {

constexpr uint32_t kPollIntervalMs = 1000u;

struct LowBatRuntime {
    volatile uint32_t lock          = 0u;
    volatile uint32_t bootInited    = 0u;
    bool              initialized   = false;
    bool              isQemu        = false;
    bool              workerStarted = false;
    volatile uint32_t stopping      = 0u;
    bool              savedBlValid  = false;
    uint32_t          savedBlMaxReg = 1930u;
    uint32_t          lastVbatMv    = 0u;
    uint32_t          lastSocPct    = 0u;
    int32_t           lastIbatMa    = 0;
    xring_lowbat_fsm_t fsm          = {};
};

static LowBatRuntime gLb;

static inline void lockLb()
{
    while (__atomic_exchange_n(&gLb.lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        __asm__ volatile("yield" ::: "memory");
    }
}

static inline void unlockLb()
{
    __atomic_store_n(&gLb.lock, 0u, __ATOMIC_RELEASE);
}

static inline bool isStopping()
{
    return (__atomic_load_n(&gLb.stopping, __ATOMIC_ACQUIRE) != 0u);
}

/* Push dimmed brightness-nits through AppleARMBacklight::setProperties() (NEVER touches KTZ 0x08). */
static void pushDimBrightnessToBacklight(int32_t nitsQ1616)
{
    if (gLb.isQemu || isStopping()) {
        return;
    }
    OSDictionary *matching = IOService::serviceMatching("AppleARMBacklight");
    if (matching == nullptr) {
        return;
    }
    OSIterator *iter = IOService::getMatchingServices(matching);
    matching->release();
    if (iter == nullptr) {
        return;
    }
    OSObject *obj = iter->getNextObject();
    IOService *bl = OSDynamicCast(IOService, obj);
    if (bl != nullptr) {
        OSDictionary *props = OSDictionary::withCapacity(1u);
        if (props != nullptr) {
            OSNumber *num = OSNumber::withNumber(static_cast<uint32_t>(nitsQ1616), 32u);
            if (num != nullptr) {
                props->setObject("brightness-nits", num);
                num->release();
                (void)bl->setProperties(props);
            }
            props->release();
        }
    }
    iter->release();
}

static void applyWarningDim(uint32_t targetMaxReg, int32_t targetNitsQ1616)
{
    if (gLb.isQemu || isStopping()) {
        return;
    }
    uint32_t curMax = __atomic_load_n(&violin_backlight_max_reg, __ATOMIC_ACQUIRE);
    lockLb();
    if (!gLb.savedBlValid) {
        gLb.savedBlMaxReg = (curMax >= 200u && curMax <= 2047u) ? curMax : 1930u;
        gLb.savedBlValid  = true;
    }
    uint32_t clamped = (targetMaxReg < gLb.savedBlMaxReg) ? targetMaxReg : gLb.savedBlMaxReg;
    if (clamped < 200u) {
        clamped = 200u;
    }
    unlockLb();

    __atomic_store_n(&violin_backlight_max_reg, clamped, __ATOMIC_RELEASE);
    __atomic_store_n(&xring_lowbat_dimmed, 1u, __ATOMIC_RELEASE);
    pushDimBrightnessToBacklight(targetNitsQ1616);
}

static void restoreBacklightCap()
{
    uint32_t restoreVal = 0u;
    bool doRestore = false;

    lockLb();
    if (gLb.savedBlValid) {
        restoreVal       = gLb.savedBlMaxReg;
        gLb.savedBlValid = false;
        doRestore        = true;
    }
    unlockLb();

    __atomic_store_n(&xring_lowbat_dimmed, 0u, __ATOMIC_RELEASE);
    if (doRestore && !gLb.isQemu) {
        __atomic_store_n(&violin_backlight_max_reg, restoreVal, __ATOMIC_RELEASE);
        kprintf("[XRING_LOWBAT] recovered -> backlight cap restored (%u)\n", restoreVal);
    }
}

/* Direct PSCI_SYSTEM_OFF (0x84000008) after graceful storage/battery/PMIC teardown (NEVER on QEMU). */
static void performGracefulPsciSystemOff(uint32_t vbatMv, uint32_t socPct, int32_t ibatMa, uint32_t critMs)
{
    if (gLb.isQemu || isStopping() || vbatMv < XLBG_VBAT_SANITY_MIN_MV) {
        return;
    }
    kprintf("[XRING_LOWBAT] CRITICAL pre-UVLO (vbat=%u mV soc=%u%% ibat=%d mA crit_ms=%u) -> graceful PSCI_SYSTEM_OFF\n",
            vbatMv, socPct, ibatMa, critMs);

    xring_battery_prepare_reboot();
    xring_pmic_prepare_reboot();
    violin_storage_prepare_reboot();
    IOSleep(150u);

    register uint64_t x0 __asm__("x0") = XLBG_PSCI_SYSTEM_OFF_FID;
    register uint64_t x1 __asm__("x1") = 0ULL;
    register uint64_t x2 __asm__("x2") = 0ULL;
    register uint64_t x3 __asm__("x3") = 0ULL;
    __asm__ volatile(
        "dsb sy\n"
        "isb\n"
        "smc #0\n"
        : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
        :
        : "memory");

    for (;;) {
        __asm__ volatile("wfe" ::: "memory");
    }
}

static void lowbatWorkerEntry(void * /*param*/, wait_result_t /*waitResult*/)
{
    /* Wait briefly for early boot & XringBattery initial telemetry sample */
    IOSleep(3000u);

    while (!isStopping() && !gLb.isQemu) {
        xring_lowbat_sample_t s = {};
        s.dt_ms         = kPollIntervalMs;
        s.qemu_mode     = gLb.isQemu;
        s.guard_enabled = (__atomic_load_n(&violin_knob_lowbat_guard, __ATOMIC_ACQUIRE) != 0u);
        s.batt_ready    = (__atomic_load_n(&xring_batt_ready, __ATOMIC_ACQUIRE) != 0u);
        s.fg_mask       = __atomic_load_n(&xring_batt_fg_mask, __ATOMIC_ACQUIRE);
        s.vbat_mv       = __atomic_load_n(&xring_batt_mv, __ATOMIC_ACQUIRE);
        s.soc_pct       = __atomic_load_n(&xring_batt_soc, __ATOMIC_ACQUIRE);
        s.ibat_ma       = __atomic_load_n(&xring_batt_ma, __ATOMIC_ACQUIRE);
        s.charging      = (__atomic_load_n(&xring_batt_charging, __ATOMIC_ACQUIRE) != 0u);
        s.ext_conn      = (__atomic_load_n(&xring_batt_ext_conn, __ATOMIC_ACQUIRE) != 0u);

        xring_lowbat_action_t act = {};
        uint32_t critMsSnap = 0u;

        lockLb();
        gLb.lastVbatMv = s.vbat_mv;
        gLb.lastSocPct = s.soc_pct;
        gLb.lastIbatMa = s.ibat_ma;
        xring_lowbat_fsm_step(&gLb.fsm, &s, &act);
        critMsSnap = gLb.fsm.crit_ms;
        unlockLb();

        __atomic_store_n(&xring_lowbat_stage, static_cast<uint32_t>(act.stage), __ATOMIC_RELEASE);

        if (act.log_warning) {
            kprintf("[XRING_LOWBAT] WARNING low battery (vbat=%u mV soc=%u%% ibat=%d mA ext=%u) -> dimming backlight\n",
                    s.vbat_mv, s.soc_pct, s.ibat_ma, s.ext_conn ? 1u : 0u);
        }
        if (act.apply_dim) {
            applyWarningDim(act.dim_max_reg, act.dim_nits_q1616);
        }
        if (act.restore_backlight) {
            restoreBacklightCap();
        }
        if (act.trigger_shutdown) {
            performGracefulPsciSystemOff(s.vbat_mv, s.soc_pct, s.ibat_ma, critMsSnap);
            break;
        }

        IOSleep(kPollIntervalMs);
    }
}

static inline void ensureBootInited()
{
    if (__atomic_load_n(&gLb.bootInited, __ATOMIC_ACQUIRE) == 0u) {
        (void)xring_lowbat_boot_init();
    }
}

} // namespace

/* =========================================================================
 * Exported extern "C" API (violin-driver-plugin-v1 + Wave 2.1 Integration)
 * ========================================================================= */

extern "C" int xring_lowbat_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;
    int rc = xring_lowbat_core_selftest(&passed);
    if (passed_out != nullptr) {
        *passed_out = passed;
    }
    __atomic_store_n(&xring_lowbat_selftest_ok,
                     (rc == 0 && passed == XLBG_SELFTEST_COUNT) ? 1u : 0u,
                     __ATOMIC_RELEASE);
    return rc;
}

extern "C" int xring_lowbat_boot_init(void)
{
    /* Strict QEMU check FIRST before any worker or hardware interaction */
    uint32_t qemuArg = 0u;
    (void)PE_parse_boot_argn("violin_qemu", &qemuArg, sizeof(qemuArg));

    uint32_t bootGuard = 1u;
    if (PE_parse_boot_argn("xring-lowbat-guard", &bootGuard, sizeof(bootGuard))) {
        __atomic_store_n(&violin_knob_lowbat_guard, (bootGuard != 0u) ? 1u : 0u, __ATOMIC_RELEASE);
    }

    lockLb();
    if (gLb.initialized) {
        unlockLb();
        return 0;
    }
    xring_lowbat_fsm_init(&gLb.fsm);
    gLb.isQemu        = (qemuArg != 0u);
    __atomic_store_n(&gLb.stopping, 0u, __ATOMIC_RELEASE);
    gLb.workerStarted = false;
    gLb.savedBlValid  = false;
    gLb.initialized   = true;
    unlockLb();
    __atomic_store_n(&gLb.bootInited, 1u, __ATOMIC_RELEASE);

    uint32_t passed = 0u;
    int stRc = xring_lowbat_selftest(&passed);
    uint32_t guardVal = __atomic_load_n(&violin_knob_lowbat_guard, __ATOMIC_ACQUIRE);

    kprintf("[XRING_LOWBAT] init qemu=%u guard=%u selftest=%s(%u/%u)\n",
            gLb.isQemu ? 1u : 0u,
            guardVal,
            (stRc == 0) ? "PASS" : "FAIL",
            passed,
            XLBG_SELFTEST_COUNT);

    if (gLb.isQemu) {
        __atomic_store_n(&xring_lowbat_stage, static_cast<uint32_t>(XLBG_STAGE_QEMU_SKIP), __ATOMIC_RELEASE);
        kprintf("[XRING_LOWBAT] qemu_skip=1 guard=%u (standby)\n", guardVal);
        __atomic_store_n(&xring_lowbat_ready, 1u, __ATOMIC_RELEASE);
        return stRc;
    }

    thread_t th = nullptr;
    if (kernel_thread_start(lowbatWorkerEntry, nullptr, &th) == KERN_SUCCESS) {
        lockLb();
        gLb.workerStarted = true;
        unlockLb();
        thread_deallocate(th);
    } else {
        kprintf("[XRING_LOWBAT] FAIL: kernel_thread_start failed\n");
    }

    __atomic_store_n(&xring_lowbat_ready, 1u, __ATOMIC_RELEASE);
    return stRc;
}

extern "C" int xring_lowbat_apply_runtime_knob(void)
{
    ensureBootInited();
    uint32_t guardVal = __atomic_load_n(&violin_knob_lowbat_guard, __ATOMIC_ACQUIRE);
    if (guardVal == 0u) {
        lockLb();
        gLb.fsm.warn_ms = 0u;
        gLb.fsm.crit_ms = 0u;
        gLb.fsm.dimmed  = false;
        unlockLb();
        restoreBacklightCap();
    }
    kprintf("[XRING_LOWBAT] knob_apply guard=%u qemu=%u\n",
            guardVal, gLb.isQemu ? 1u : 0u);
    return 0;
}

extern "C" void xring_lowbat_prepare_reboot(void)
{
    ensureBootInited();
    __atomic_store_n(&gLb.stopping, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_knob_lowbat_guard, 0u, __ATOMIC_RELEASE);
}

extern "C" size_t xring_lowbat_format_diag(char *out, size_t cap)
{
    ensureBootInited();
    xring_lowbat_diag_snapshot_t snap = {};
    lockLb();
    snap.guard_enabled   = __atomic_load_n(&violin_knob_lowbat_guard, __ATOMIC_RELAXED);
    snap.qemu            = gLb.isQemu ? 1u : 0u;
    snap.selftest_ok     = __atomic_load_n(&xring_lowbat_selftest_ok, __ATOMIC_RELAXED);
    snap.stage           = static_cast<uint32_t>(gLb.fsm.last_stage);
    snap.vbat_mv         = gLb.lastVbatMv;
    snap.soc_pct         = gLb.lastSocPct;
    snap.ibat_ma         = gLb.lastIbatMa;
    snap.warn_ms         = gLb.fsm.warn_ms;
    snap.crit_ms         = gLb.fsm.crit_ms;
    snap.dimmed          = __atomic_load_n(&xring_lowbat_dimmed, __ATOMIC_RELAXED);
    snap.invalid_samples = gLb.fsm.invalid_samples;
    unlockLb();
    return xring_lowbat_format_diag_line(out, cap, &snap);
}
