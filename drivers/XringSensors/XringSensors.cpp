// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringSensors.cpp — Clean-Room NS-EL1 Sensors (SHUB / IMU / Orientation / ALS) &
 *                    Active Stylus (NVT-36536 Focus Pen + SC96231 Dock) XNU Driver
 *
 * Target: Xiaomi Pad 7S Pro (violin / O81A / XRING O1 / iPadOS 27.0.1 24A446 arm64e RELEASE)
 *
 * Architectural Guarantees:
 *   - ZERO new OSMetaClass subclasses (0 PAC vtables in __DATA_CONST; pac_classes: []).
 *   - ZERO __ubsan symbols (-fno-sanitize=all -fno-sanitize=undefined).
 *   - Strict NS-EL1 hardware fences via xring_sensor_mmio_is_ns_safe() &
 *     xring_sensor_i2c4_addr_is_allowed():
 *       * NEVER touches LPIS_CRG >= 0x800, LPIS_ACTRL >= 0x800, SPI10 (TZPC),
 *         rsv_mem_sec_sensorhub (0x43E80000), PMIC >= 0x2000 (MLDO5 0x246B),
 *         disabled CS40L26@0x43, KTZ8866A 0x08, or SMC 0xC3000C00.
 *   - Runtime gated: sensors.enable=0 & sensors.autobrightness=0 safe-off by default,
 *     opt-in via boot-arg xring-sensors=1 or COM4 runtime knobs.
 *   - QEMU safe-skip (violin_qemu=1 -> 0 real MMIO touches; deterministic 16-case selftest passes).
 *   - Plugs directly into @packer Wave 2 via violin-driver-plugin-v1 (sensors.plugin.json).
 */

#include "XringSensorCore.h"
#include "XringImuHidCore.h"
#include "XringStylusCore.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSObject.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {

void kprintf(const char *fmt, ...);

/* Optional ViolinHidInput report bridge callback (0 extra OSMetaClass subclasses) */
typedef void (*xring_sensors_hid_sink_fn)(void *ctx, uint8_t report_id,
                                          const uint8_t *report, size_t len,
                                          uint64_t ts_ns);

/* Runtime COM4 knobs (violin-driver-plugin-v1) */
volatile uint32_t violin_knob_sensors_enable         = 0u;
volatile uint32_t violin_knob_sensors_autobrightness = 0u;
volatile uint32_t violin_knob_sensors_orient         = 0u;

/* Optional weak link to ViolinHidInput motion bridge (0 extra OSMetaClass) */
void violin_hid_publish_motion(int32_t ax_mg, int32_t ay_mg, int32_t az_mg,
                               int32_t gx_ddps, int32_t gy_ddps, int32_t gz_ddps,
                               int32_t tilt_x_ddeg, int32_t tilt_y_ddeg, int32_t tilt_z_ddeg)
    __attribute__((weak));

/* Deterministic selftest & live telemetry globals */
volatile uint32_t xring_sensors_selftest_ok    = 0u;
volatile uint32_t xring_sensors_ready          = 0u;
volatile uint32_t xring_sensors_shub_status    = 0u;
volatile uint32_t xring_sensors_pl320_id       = 0u;
volatile uint32_t xring_sensors_orient         = 0u;
volatile uint32_t xring_sensors_lux            = 0u;
volatile int32_t  xring_sensors_nits1616       = XRING_ALS_NITS_MIN_Q1616;
volatile uint32_t xring_sensors_pen_dock       = 0u;
volatile uint32_t xring_sensors_imu_reports    = 0u;
volatile uint32_t xring_sensors_als_reports    = 0u;
volatile uint32_t xring_sensors_stylus_reports = 0u;

int    xring_sensors_selftest(uint32_t *passed_out);
int    xring_sensors_boot_init(void);
int    xring_sensors_apply_runtime_knob(void);
size_t xring_sensors_format_diag(char *out, size_t cap);
void   xring_sensors_prepare_reboot(void);

void   xring_sensors_register_hid_sink(xring_sensors_hid_sink_fn fn, void *ctx);
int    xring_sensors_feed_nvt_thp_frame(const uint8_t *frame, size_t len, uint64_t ts_ns);
int    xring_sensors_inject_imu(int32_t ax_raw_mg, int32_t ay_raw_mg, int32_t az_raw_mg,
                                int32_t gx_ddps, int32_t gy_ddps, int32_t gz_ddps);
int    xring_sensors_inject_als(uint32_t lux, uint16_t raw_ch0, uint16_t raw_ch1);
int    xring_sensors_inject_stylus(uint16_t x, uint16_t y, uint16_t pressure,
                                   int8_t tilt_x_deg, int8_t tilt_y_deg, uint8_t flags);
int    xring_sensors_set_orient(uint32_t preset_0_3);
int    xring_sensors_set_imu_mg(int32_t ax_mg, int32_t ay_mg, int32_t az_mg);
int    xring_sensors_handle_cmd(const char *line, char *out, size_t cap);

uint32_t xring_sensors_get_orientation(void);
int32_t  xring_sensors_get_als_nits1616(void);
uint32_t xring_sensors_get_shub_state(void);

} // extern "C"

namespace {

struct SensorsRuntime {
    volatile uint32_t lock = 0u;
    volatile uint32_t bootInited = 0u;
    bool initialized       = false;
    bool isQemu            = false;
    bool hwProbed          = false;
    bool stopping          = false;

    uint32_t lpisCrgRst2   = 0u;
    uint32_t shubDfxDot    = 0u;
    uint32_t shubStatus    = 0u;
    uint32_t shubAocOn     = 0u;
    uint32_t pl320Id       = 0u;
    uint32_t lastAppliedOrient = 0xFFFFFFFFu;
    uint16_t shmSh2ApMagic = 0u;
    uint8_t  penHallMask   = 0u;
    uint8_t  sc96231Status = 0u;

    int32_t  lastAxMg      = 0;
    int32_t  lastAyMg      = 0;
    int32_t  lastAzMg      = 0;
    int16_t  lastTiltX     = 0;
    int16_t  lastTiltY     = 0;
    int16_t  lastTiltZ     = 0;

    xring_orientation_fsm_t orientFsm = {};
    xring_als_state_t       alsState  = {};
    xring_pen_dock_state_t  dockState = XRING_PEN_DOCK_UNDOCKED;

    xring_sensors_hid_sink_fn hidSink = nullptr;
    void                     *hidCtx  = nullptr;
};

static SensorsRuntime gSens;

static inline void lockSens()
{
    while (__atomic_exchange_n(&gSens.lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        __asm__ volatile("yield" ::: "memory");
    }
}

static inline void unlockSens()
{
    __atomic_store_n(&gSens.lock, 0u, __ATOMIC_RELEASE);
}

static uint64_t monotonicNowNs()
{
    uint64_t ns = 0u;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

/* Strictly fenced NS-EL1 32-bit device MMIO read (Device-nGnRnE ONLY; rejects DRAM & TZ). */
static bool safeReadNsMmio32(uint64_t physAddr, uint32_t *outVal)
{
    if (outVal == nullptr || (physAddr & 0x3ULL) != 0ULL ||
        !xring_sensor_dev_mmio_is_ns_safe(physAddr, 4u)) {
        return false;
    }
    constexpr uint64_t kMapGranule = 0x4000ULL; /* 16 KiB ARM64 page granule */
    uint64_t pageBase = physAddr & ~(kMapGranule - 1ULL);
    uint32_t pageOff  = static_cast<uint32_t>(physAddr & (kMapGranule - 1ULL));

    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(pageBase), static_cast<IOByteCount>(kMapGranule), kIODirectionIn);
    if (md == nullptr) {
        return false;
    }
    IOMemoryMap *map = md->map(kIOMapAnywhere | kIOMapReadOnly | kIOMapInhibitCache);
    if (map == nullptr) {
        md->release();
        return false;
    }
    IOVirtualAddress va = map->getVirtualAddress();
    IOByteCount mapLen  = map->getLength();
    if (va == 0u || mapLen < static_cast<IOByteCount>(pageOff) + 4u) {
        map->release();
        md->release();
        return false;
    }
    const volatile uint32_t *reg =
        reinterpret_cast<const volatile uint32_t *>(va + pageOff);
    __asm__ volatile("dmb sy" ::: "memory");
    uint32_t v = *reg;
    __asm__ volatile("dmb sy" ::: "memory");
    map->release();
    md->release();
    *outVal = v;
    return true;
}

/* Strictly fenced NS-EL1 32-bit Normal WB DRAM read for SHUB_NS_DDR (NEVER aliases as Device!). */
static bool safeReadNsDram32(uint64_t physAddr, uint32_t *outVal)
{
    if (outVal == nullptr || (physAddr & 0x3ULL) != 0ULL ||
        !xring_sensor_dram_is_ns_safe(physAddr, 4u)) {
        return false;
    }
    constexpr uint64_t kMapGranule = 0x4000ULL; /* 16 KiB ARM64 page granule */
    uint64_t pageBase = physAddr & ~(kMapGranule - 1ULL);
    uint32_t pageOff  = static_cast<uint32_t>(physAddr & (kMapGranule - 1ULL));

    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(pageBase), static_cast<IOByteCount>(kMapGranule), kIODirectionIn);
    if (md == nullptr) {
        return false;
    }
    IOMemoryMap *map = md->map(kIOMapAnywhere | kIOMapReadOnly | kIOMapCopybackInnerCache);
    if (map == nullptr) {
        md->release();
        return false;
    }
    IOVirtualAddress va = map->getVirtualAddress();
    IOByteCount mapLen  = map->getLength();
    if (va == 0u || mapLen < static_cast<IOByteCount>(pageOff) + 4u) {
        map->release();
        md->release();
        return false;
    }
    const volatile uint32_t *word =
        reinterpret_cast<const volatile uint32_t *>(va + pageOff);
    __asm__ volatile("dmb ishld" ::: "memory");
    uint32_t v = *word;
    __asm__ volatile("dmb ishld" ::: "memory");
    map->release();
    md->release();
    *outVal = v;
    return true;
}

static void dispatchHidReport(uint8_t reportId, const uint8_t *buf, size_t len, uint64_t tsNs)
{
    xring_sensors_hid_sink_fn sink = nullptr;
    void *ctx = nullptr;
    lockSens();
    sink = gSens.hidSink;
    ctx  = gSens.hidCtx;
    unlockSens();
    if (sink != nullptr && buf != nullptr && len > 0u) {
        sink(ctx, reportId, buf, len, tsNs);
    }
}

/* Optional non-blocking AppleARMBacklight brightness-nits push (NEVER touches KTZ8866A 0x08). */
static void applyAutoBrightnessToBacklight(int32_t nits1616)
{
    if (gSens.isQemu || gSens.stopping) {
        return;
    }
    if (__atomic_load_n(&violin_knob_sensors_enable, __ATOMIC_ACQUIRE) == 0u ||
        __atomic_load_n(&violin_knob_sensors_autobrightness, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    if (nits1616 < XRING_ALS_NITS_MIN_Q1616) nits1616 = XRING_ALS_NITS_MIN_Q1616;
    if (nits1616 > XRING_ALS_NITS_MAX_Q1616) nits1616 = XRING_ALS_NITS_MAX_Q1616;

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
            OSNumber *num = OSNumber::withNumber(static_cast<uint32_t>(nits1616), 32u);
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

/* Non-destructive NS-EL1 live hardware probe of SHUB control plane & PL320 IPC. */
static void probeLiveNsControlPlane()
{
    if (gSens.isQemu || gSens.stopping) {
        return;
    }

    uint32_t crgRst2 = 0u, dfxDot = 0u, shStat = 0u, aocOn = 0u;
    uint32_t pid0 = 0u, pid1 = 0u, pid2 = 0u, pid3 = 0u;
    uint32_t shmWord0 = 0u;

    /* 1. LPIS_CRG NS-only lower half (< 0x800): RST2_RO (+0x28) */
    (void)safeReadNsMmio32(XRING_LPIS_CRG_BASE + XRING_LPIS_CRG_RST2_RO, &crgRst2);

    /* 2. LPIS_ACTRL NS-only (< 0x800): SH_DFX_DOT / SH_STATUS / SH_AOC_ON */
    (void)safeReadNsMmio32(XRING_LPIS_ACTRL_BASE + XRING_LPIS_ACTRL_SH_DFX_DOT, &dfxDot);
    (void)safeReadNsMmio32(XRING_LPIS_ACTRL_BASE + XRING_LPIS_ACTRL_SH_STATUS, &shStat);
    (void)safeReadNsMmio32(XRING_LPIS_ACTRL_BASE + XRING_LPIS_ACTRL_SH_AOC_ON, &aocOn);

    /* 3. LPIS_IPC_NS (PL320 PrimeCell ID at +0xFE0..+0xFEC -> expected 0x00041320) */
    bool pidOk = safeReadNsMmio32(XRING_LPIS_IPC_NS_BASE + 0xFE0ULL, &pid0) &&
                 safeReadNsMmio32(XRING_LPIS_IPC_NS_BASE + 0xFE4ULL, &pid1) &&
                 safeReadNsMmio32(XRING_LPIS_IPC_NS_BASE + 0xFE8ULL, &pid2) &&
                 safeReadNsMmio32(XRING_LPIS_IPC_NS_BASE + 0xFECULL, &pid3);
    uint32_t pl320 = pidOk ? ((pid0 & 0xFFu) | ((pid1 & 0xFFu) << 8u) |
                              ((pid2 & 0xFFu) << 16u) | ((pid3 & 0xFFu) << 24u))
                           : 0u;

    /* 4. SHUB_NS_DDR SH2AP struct ipc_shm header check via Normal WB DRAM map (no Device alias!) */
    (void)safeReadNsDram32(XRING_SHUB_NS_DDR_IPC_SH2AP, &shmWord0);
    uint16_t shmMagic = static_cast<uint16_t>((shmWord0 >> 1u) & 0x7FFFu);

    lockSens();
    gSens.lpisCrgRst2   = crgRst2;
    gSens.shubDfxDot    = dfxDot;
    gSens.shubStatus    = shStat;
    gSens.shubAocOn     = aocOn;
    gSens.pl320Id       = pl320;
    gSens.shmSh2ApMagic = shmMagic;
    gSens.hwProbed      = true;
    unlockSens();

    __atomic_store_n(&xring_sensors_shub_status, shStat, __ATOMIC_RELEASE);
    __atomic_store_n(&xring_sensors_pl320_id, pl320, __ATOMIC_RELEASE);

    kprintf("[XRING_SENSORS] ns_probe crg_rst2=0x%x sh_dot=0x%x sh_stat=0x%x aoc=0x%x pl320=0x%08x shm_magic=0x%04x\n",
            crgRst2, dfxDot, shStat, aocOn, pl320, static_cast<unsigned>(shmMagic));
}

static inline void ensureBootInited()
{
    if (__atomic_load_n(&gSens.bootInited, __ATOMIC_ACQUIRE) == 0u) {
        (void)xring_sensors_boot_init();
    }
}

} // namespace

/* =========================================================================
 * Exported extern "C" API (violin-driver-plugin-v1 + Wave 2 Integration)
 * ========================================================================= */

extern "C" int xring_sensors_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;
    int rc = xring_sensors_core_selftest(&passed);
    if (passed_out != nullptr) {
        *passed_out = passed;
    }
    __atomic_store_n(&xring_sensors_selftest_ok,
                     (rc == 0 && passed == XRING_SENSORS_SELFTEST_COUNT) ? 1u : 0u,
                     __ATOMIC_RELEASE);
    return rc;
}

extern "C" int xring_sensors_boot_init(void)
{
    uint32_t qemuArg = 0u;
    (void)PE_parse_boot_argn("violin_qemu", &qemuArg, sizeof(qemuArg));

    uint32_t bootEnable = 0u;
    bool hasBootEnable = PE_parse_boot_argn("xring-sensors", &bootEnable, sizeof(bootEnable)) && (bootEnable != 0u);

    uint32_t bootAb = 0u;
    bool hasBootAb = PE_parse_boot_argn("xring-sensors-ab", &bootAb, sizeof(bootAb)) && (bootAb != 0u);

    lockSens();
    if (gSens.initialized) {
        unlockSens();
        return 0;
    }
    xring_orientation_fsm_init(&gSens.orientFsm, 3u);
    xring_als_init(&gSens.alsState);
    gSens.dockState   = XRING_PEN_DOCK_UNDOCKED;
    gSens.isQemu      = (qemuArg != 0u);
    gSens.stopping    = false;
    gSens.initialized = true;
    unlockSens();
    __atomic_store_n(&gSens.bootInited, 1u, __ATOMIC_RELEASE);

    if (hasBootEnable) {
        __atomic_store_n(&violin_knob_sensors_enable, 1u, __ATOMIC_RELEASE);
    }
    if (hasBootAb) {
        __atomic_store_n(&violin_knob_sensors_autobrightness, 1u, __ATOMIC_RELEASE);
    }

    uint32_t passed = 0u;
    int stRc = xring_sensors_selftest(&passed);
    kprintf("[XRING_SENSORS] init qemu=%u en=%u ab=%u selftest=%s(%u/%u)\n",
            gSens.isQemu ? 1u : 0u,
            __atomic_load_n(&violin_knob_sensors_enable, __ATOMIC_RELAXED),
            __atomic_load_n(&violin_knob_sensors_autobrightness, __ATOMIC_RELAXED),
            (stRc == 0) ? "PASS" : "FAIL", passed, XRING_SENSORS_SELFTEST_COUNT);

    if (!gSens.isQemu && __atomic_load_n(&violin_knob_sensors_enable, __ATOMIC_ACQUIRE) != 0u) {
        probeLiveNsControlPlane();
    }

    __atomic_store_n(&xring_sensors_ready, 1u, __ATOMIC_RELEASE);
    return stRc;
}

extern "C" int xring_sensors_apply_runtime_knob(void)
{
    ensureBootInited();
    uint32_t en  = __atomic_load_n(&violin_knob_sensors_enable, __ATOMIC_ACQUIRE);
    uint32_t ab  = __atomic_load_n(&violin_knob_sensors_autobrightness, __ATOMIC_ACQUIRE);
    uint32_t ori = __atomic_load_n(&violin_knob_sensors_orient, __ATOMIC_ACQUIRE);
    if (en != 0u && !gSens.isQemu && !gSens.hwProbed && !gSens.stopping) {
        probeLiveNsControlPlane();
    }
    if (ori < XRING_ORIENT_PRESET_COUNT && ori != gSens.lastAppliedOrient && !gSens.stopping) {
        gSens.lastAppliedOrient = ori;
        (void)xring_sensors_set_orient(ori);
    }
    kprintf("[XRING_SENSORS] knob_apply en=%u ab=%u orient=%u qemu=%u probed=%u\n",
            en, ab, ori, gSens.isQemu ? 1u : 0u, gSens.hwProbed ? 1u : 0u);
    return 0;
}

extern "C" void xring_sensors_prepare_reboot(void)
{
    ensureBootInited();
    lockSens();
    gSens.stopping = true;
    unlockSens();
    __atomic_store_n(&violin_knob_sensors_autobrightness, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_knob_sensors_enable, 0u, __ATOMIC_RELEASE);
}

extern "C" void xring_sensors_register_hid_sink(xring_sensors_hid_sink_fn fn, void *ctx)
{
    lockSens();
    gSens.hidSink = fn;
    gSens.hidCtx  = ctx;
    unlockSens();
}

extern "C" int xring_sensors_inject_imu(int32_t ax_raw_mg, int32_t ay_raw_mg, int32_t az_raw_mg,
                                        int32_t gx_ddps, int32_t gy_ddps, int32_t gz_ddps)
{
    ensureBootInited();
    static const uint8_t kAmgOrient[3] = XRING_O81A_AMG1_ORIENTATION;
    const int32_t rawA[3] = { ax_raw_mg, ay_raw_mg, az_raw_mg };
    const int32_t rawG[3] = { gx_ddps, gy_ddps, gz_ddps };
    int32_t devA[3] = { 0, 0, 0 };
    int32_t devG[3] = { 0, 0, 0 };

    if (xring_sensor_remap_axes(rawA, kAmgOrient, devA) != 0 ||
        xring_sensor_remap_axes(rawG, kAmgOrient, devG) != 0) {
        return -1;
    }

    int16_t tiltX = 0, tiltY = 0, tiltZ = 0;
    xring_sensor_accel_to_tilt_ddeg(devA[0], devA[1], devA[2], &tiltX, &tiltY, &tiltZ);

    lockSens();
    xring_sensor_orientation_t orient =
        xring_orientation_fsm_update(&gSens.orientFsm, devA[0], devA[1], devA[2]);
    gSens.lastAxMg  = devA[0];
    gSens.lastAyMg  = devA[1];
    gSens.lastAzMg  = devA[2];
    gSens.lastTiltX = tiltX;
    gSens.lastTiltY = tiltY;
    gSens.lastTiltZ = tiltZ;
    unlockSens();

    __atomic_store_n(&xring_sensors_orient, static_cast<uint32_t>(orient), __ATOMIC_RELEASE);
    __atomic_add_fetch(&xring_sensors_imu_reports, 1u, __ATOMIC_RELAXED);

    uint64_t ts = monotonicNowNs();
    uint8_t rptAcc[XRING_HID_ACCEL_REPORT_BYTES];
    uint8_t rptGyr[XRING_HID_GYRO_REPORT_BYTES];
    uint8_t rptOri[XRING_HID_ORIENT_REPORT_BYTES];
    if (xring_sensor_encode_accel_report(rptAcc, sizeof(rptAcc), devA[0], devA[1], devA[2]) == sizeof(rptAcc)) {
        dispatchHidReport(XRING_HID_RPT_ID_ACCEL, rptAcc, sizeof(rptAcc), ts);
    }
    if (xring_sensor_encode_gyro_report(rptGyr, sizeof(rptGyr), devG[0], devG[1], devG[2]) == sizeof(rptGyr)) {
        dispatchHidReport(XRING_HID_RPT_ID_GYRO, rptGyr, sizeof(rptGyr), ts);
    }
    if (xring_sensor_encode_orient_report(rptOri, sizeof(rptOri), tiltX, tiltY, tiltZ) == sizeof(rptOri)) {
        dispatchHidReport(XRING_HID_RPT_ID_ORIENT, rptOri, sizeof(rptOri), ts);
    }
    if (violin_hid_publish_motion != nullptr) {
        violin_hid_publish_motion(devA[0], devA[1], devA[2],
                                  devG[0], devG[1], devG[2],
                                  tiltX, tiltY, tiltZ);
    }
    return 0;
}

static void publishMotionSampleLockedAndHid(const xring_imu_motion_sample_t &s)
{
    lockSens();
    gSens.lastAxMg  = s.ax_mg;
    gSens.lastAyMg  = s.ay_mg;
    gSens.lastAzMg  = s.az_mg;
    gSens.lastTiltX = static_cast<int16_t>(s.tilt_x_ddeg);
    gSens.lastTiltY = static_cast<int16_t>(s.tilt_y_ddeg);
    gSens.lastTiltZ = static_cast<int16_t>(s.tilt_z_ddeg);
    gSens.orientFsm.current = static_cast<xring_sensor_orientation_t>(s.preset + 1u);
    gSens.lastAppliedOrient = s.preset;
    unlockSens();

    __atomic_store_n(&violin_knob_sensors_orient, static_cast<uint32_t>(s.preset), __ATOMIC_RELEASE);
    __atomic_store_n(&xring_sensors_orient, static_cast<uint32_t>(s.preset + 1u), __ATOMIC_RELEASE);
    __atomic_add_fetch(&xring_sensors_imu_reports, 1u, __ATOMIC_RELAXED);

    uint64_t ts = monotonicNowNs();
    uint8_t rptAcc[XRING_HID_ACCEL_REPORT_BYTES];
    uint8_t rptGyr[XRING_HID_GYRO_REPORT_BYTES];
    uint8_t rptOri[XRING_HID_ORIENT_REPORT_BYTES];
    if (xring_sensor_encode_accel_report(rptAcc, sizeof(rptAcc), s.ax_mg, s.ay_mg, s.az_mg) == sizeof(rptAcc)) {
        dispatchHidReport(XRING_HID_RPT_ID_ACCEL, rptAcc, sizeof(rptAcc), ts);
    }
    if (xring_sensor_encode_gyro_report(rptGyr, sizeof(rptGyr), s.gx_ddps, s.gy_ddps, s.gz_ddps) == sizeof(rptGyr)) {
        dispatchHidReport(XRING_HID_RPT_ID_GYRO, rptGyr, sizeof(rptGyr), ts);
    }
    if (xring_sensor_encode_orient_report(rptOri, sizeof(rptOri),
                                          static_cast<int16_t>(s.tilt_x_ddeg),
                                          static_cast<int16_t>(s.tilt_y_ddeg),
                                          static_cast<int16_t>(s.tilt_z_ddeg)) == sizeof(rptOri)) {
        dispatchHidReport(XRING_HID_RPT_ID_ORIENT, rptOri, sizeof(rptOri), ts);
    }
    if (violin_hid_publish_motion != nullptr) {
        violin_hid_publish_motion(s.ax_mg, s.ay_mg, s.az_mg,
                                  s.gx_ddps, s.gy_ddps, s.gz_ddps,
                                  s.tilt_x_ddeg, s.tilt_y_ddeg, s.tilt_z_ddeg);
    }
}

extern "C" int xring_sensors_set_orient(uint32_t preset_0_3)
{
    ensureBootInited();
    xring_imu_motion_sample_t s = {};
    if (xring_imu_sample_from_preset(preset_0_3, &s) != 0) {
        return -1;
    }
    publishMotionSampleLockedAndHid(s);
    kprintf("[XRING_SENSORS] orient preset=%u ax=%d ay=%d az=%d\n",
            preset_0_3, s.ax_mg, s.ay_mg, s.az_mg);
    return 0;
}

extern "C" int xring_sensors_set_imu_mg(int32_t ax_mg, int32_t ay_mg, int32_t az_mg)
{
    ensureBootInited();
    xring_imu_motion_sample_t s = {};
    if (xring_imu_sample_from_accel_mg(ax_mg, ay_mg, az_mg, &s) != 0) {
        return -1;
    }
    publishMotionSampleLockedAndHid(s);
    kprintf("[XRING_SENSORS] imu ax=%d ay=%d az=%d preset=%u\n",
            s.ax_mg, s.ay_mg, s.az_mg, static_cast<unsigned>(s.preset));
    return 0;
}

extern "C" int xring_sensors_handle_cmd(const char *line, char *out, size_t cap)
{
    ensureBootInited();
    xring_sensors_cmd_t cmd = {};
    int rc = xring_sensors_parse_cmd(line, &cmd);
    if (rc != 0) {
        if (out != nullptr && cap > 0u) {
            (void)snprintf(out, cap, "ERR sensors_cmd rc=%d (use: sensors.orient <0..3> | sensors.imu <x> <y> <z>)", rc);
        }
        return rc;
    }
    if (cmd.kind == XRING_SENSORS_CMD_ORIENT) {
        rc = xring_sensors_set_orient(cmd.orient);
        if (out != nullptr && cap > 0u) {
            (void)snprintf(out, cap, "OK sensors.orient=%u", cmd.orient);
        }
        return rc;
    }
    if (cmd.kind == XRING_SENSORS_CMD_IMU) {
        rc = xring_sensors_set_imu_mg(cmd.ax_mg, cmd.ay_mg, cmd.az_mg);
        if (out != nullptr && cap > 0u) {
            (void)snprintf(out, cap, "OK sensors.imu=%d,%d,%d", cmd.ax_mg, cmd.ay_mg, cmd.az_mg);
        }
        return rc;
    }
    return -10;
}

extern "C" int xring_sensors_inject_als(uint32_t lux, uint16_t raw_ch0, uint16_t raw_ch1)
{
    ensureBootInited();
    bool changed = false;
    uint32_t committedLux = 0u;
    int32_t nits1616 = XRING_ALS_NITS_MIN_Q1616;

    lockSens();
    changed      = xring_als_update(&gSens.alsState, lux, raw_ch0, raw_ch1);
    committedLux = gSens.alsState.committed_lux;
    nits1616     = gSens.alsState.target_nits1616;
    unlockSens();

    __atomic_store_n(&xring_sensors_lux, committedLux, __ATOMIC_RELEASE);
    __atomic_store_n(&xring_sensors_nits1616, nits1616, __ATOMIC_RELEASE);
    __atomic_add_fetch(&xring_sensors_als_reports, 1u, __ATOMIC_RELAXED);

    uint8_t rptAls[XRING_HID_ALS_REPORT_BYTES];
    if (xring_sensor_encode_als_report(rptAls, sizeof(rptAls), committedLux) == sizeof(rptAls)) {
        dispatchHidReport(XRING_HID_RPT_ID_ALS, rptAls, sizeof(rptAls), monotonicNowNs());
    }
    if (changed) {
        applyAutoBrightnessToBacklight(nits1616);
    }
    return 0;
}

extern "C" int xring_sensors_inject_stylus(uint16_t x, uint16_t y, uint16_t pressure,
                                           int8_t tilt_x_deg, int8_t tilt_y_deg, uint8_t flags)
{
    ensureBootInited();
    xring_stylus_sample_t s = {};
    s.x             = x;
    s.y             = y;
    s.pressure      = pressure;
    s.tilt_x_deg    = tilt_x_deg;
    s.tilt_y_deg    = tilt_y_deg;
    s.flags         = flags;
    s.transducer_id = 1u;
    s.battery_pct   = 100u;

    uint8_t rptPen[XRING_HID_STYLUS_REPORT_BYTES];
    if (xring_stylus_encode_hid_report(rptPen, sizeof(rptPen), &s) != sizeof(rptPen)) {
        return -1;
    }
    __atomic_add_fetch(&xring_sensors_stylus_reports, 1u, __ATOMIC_RELAXED);
    dispatchHidReport(XRING_HID_RPT_ID_STYLUS, rptPen, sizeof(rptPen), monotonicNowNs());
    return 0;
}

extern "C" int xring_sensors_feed_nvt_thp_frame(const uint8_t *frame, size_t len, uint64_t ts_ns)
{
    ensureBootInited();
    xring_nvt_thp_stylus_meta_t meta = {};
    int rc = xring_nvt_thp_parse_stylus_frame(frame, len, &meta);
    if (rc != 0) {
        return rc; /* 1 = non-stylus finger THP frame, <0 = invalid/corrupt */
    }

    int32_t tipX = 0, tipY = 0, ringX = 0, ringY = 0;
    int8_t tiltX = 0, tiltY = 0;
    uint32_t c1 = meta.pen_num_col1;
    uint32_t r1 = meta.pen_num_row1;
    uint32_t c2 = meta.pen_num_col2;
    uint32_t r2 = meta.pen_num_row2;

    if (c1 > 0u && r1 > 0u && c1 <= 32u && r1 <= 32u) {
        size_t tip1Off   = meta.pen_data_offset;
        size_t tip1Elems = static_cast<size_t>(c1) * static_cast<size_t>(r1);
        size_t tip1Bytes = tip1Elems * 2u;
        size_t tip2Bytes = static_cast<size_t>(c2) * static_cast<size_t>(r2) * 2u;

        int16_t tipBuf[64];
        int16_t ringBuf[64];
        if (tip1Elems <= 64u &&
            tip1Off <= len &&
            tip1Bytes <= len - tip1Off &&
            tip2Bytes <= len - tip1Off - tip1Bytes) {
            size_t ring1Off = tip1Off + tip1Bytes + tip2Bytes;
            if (ring1Off >= tip1Off + tip1Bytes && tip1Bytes <= len - ring1Off) {
                for (size_t i = 0u; i < tip1Elems; ++i) {
                    tipBuf[i]  = static_cast<int16_t>(xring_nvt_rd_u16(frame + tip1Off + i * 2u));
                    ringBuf[i] = static_cast<int16_t>(xring_nvt_rd_u16(frame + ring1Off + i * 2u));
                }
                int32_t pitchX = static_cast<int32_t>(XRING_STYLUS_COORD_MAX / (c1 > 1u ? (c1 - 1u) : 1u));
                int32_t pitchY = static_cast<int32_t>(XRING_STYLUS_COORD_MAX / (r1 > 1u ? (r1 - 1u) : 1u));
                int32_t ringH  = (pitchX + pitchY) / 2;
                if (xring_stylus_solve_patch_centroid(tipBuf, r1, c1, 20, 0, 0, pitchX, pitchY, &tipX, &tipY) == 0 &&
                    xring_stylus_solve_patch_centroid(ringBuf, r1, c1, 20, 0, 0, pitchX, pitchY, &ringX, &ringY) == 0) {
                    xring_stylus_solve_tilt_deg(tipX, tipY, ringX, ringY, ringH, &tiltX, &tiltY);
                }
            }
        }
    }

    uint16_t press = static_cast<uint16_t>(meta.pen_pressure & 0x1FFFu);
    uint8_t flags = 0u;
    if (press > 0u) flags |= (XRING_STYLUS_FLAG_TIP | XRING_STYLUS_FLAG_IN_RANGE);
    if (meta.pen_hover_status != 0u) flags |= XRING_STYLUS_FLAG_IN_RANGE;
    if (meta.pen_btn1 != 0u) flags |= XRING_STYLUS_FLAG_BARREL1;
    if (meta.pen_btn2 != 0u) flags |= XRING_STYLUS_FLAG_ERASER;

    xring_stylus_sample_t s = {};
    s.x             = static_cast<uint16_t>(tipX > 0 ? tipX : 0);
    s.y             = static_cast<uint16_t>(tipY > 0 ? tipY : 0);
    s.pressure      = press;
    s.tilt_x_deg    = tiltX;
    s.tilt_y_deg    = tiltY;
    s.flags         = flags;
    s.transducer_id = 1u;
    s.battery_pct   = (meta.pen_battery > 100u) ? 100u : meta.pen_battery;

    uint8_t rptPen[XRING_HID_STYLUS_REPORT_BYTES];
    if (xring_stylus_encode_hid_report(rptPen, sizeof(rptPen), &s) != sizeof(rptPen)) {
        return -10;
    }
    __atomic_add_fetch(&xring_sensors_stylus_reports, 1u, __ATOMIC_RELAXED);
    dispatchHidReport(XRING_HID_RPT_ID_STYLUS, rptPen, sizeof(rptPen),
                      (ts_ns != 0u) ? ts_ns : monotonicNowNs());
    return 0;
}

extern "C" size_t xring_sensors_format_diag(char *out, size_t cap)
{
    ensureBootInited();
    xring_sensors_diag_snapshot_t snap = {};
    lockSens();
    snap.enabled        = __atomic_load_n(&violin_knob_sensors_enable, __ATOMIC_RELAXED);
    snap.autobrightness = __atomic_load_n(&violin_knob_sensors_autobrightness, __ATOMIC_RELAXED);
    snap.qemu           = gSens.isQemu ? 1u : 0u;
    snap.selftest_ok    = __atomic_load_n(&xring_sensors_selftest_ok, __ATOMIC_RELAXED);
    snap.shub_status    = gSens.shubStatus;
    snap.pl320_id       = gSens.pl320Id;
    snap.orient         = static_cast<uint32_t>(gSens.orientFsm.current);
    snap.ax_mg          = gSens.lastAxMg;
    snap.ay_mg          = gSens.lastAyMg;
    snap.az_mg          = gSens.lastAzMg;
    snap.lux            = gSens.alsState.committed_lux;
    snap.nits1616       = gSens.alsState.target_nits1616;
    snap.pen_dock       = static_cast<uint32_t>(gSens.dockState);
    snap.imu_reports    = __atomic_load_n(&xring_sensors_imu_reports, __ATOMIC_RELAXED);
    snap.als_reports    = __atomic_load_n(&xring_sensors_als_reports, __ATOMIC_RELAXED);
    snap.stylus_reports = __atomic_load_n(&xring_sensors_stylus_reports, __ATOMIC_RELAXED);
    unlockSens();
    return xring_sensors_format_diag_line(out, cap, &snap);
}

extern "C" uint32_t xring_sensors_get_orientation(void)
{
    return __atomic_load_n(&xring_sensors_orient, __ATOMIC_ACQUIRE);
}

extern "C" int32_t xring_sensors_get_als_nits1616(void)
{
    return __atomic_load_n(&xring_sensors_nits1616, __ATOMIC_ACQUIRE);
}

extern "C" uint32_t xring_sensors_get_shub_state(void)
{
    return __atomic_load_n(&xring_sensors_shub_status, __ATOMIC_ACQUIRE);
}
