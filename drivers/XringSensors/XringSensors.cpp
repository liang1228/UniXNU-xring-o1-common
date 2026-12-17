// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringSensors.cpp — Clean-Room NS-EL1 Sensors (Stage 2 SHUB / Physical IMU /
 *                    Auto-Rotation / ALS) & Active Stylus XNU Driver (`sensors@2.4`)
 *
 * Target: Xiaomi Pad 7S Pro (violin / O81A / XRING O1 / iPadOS 27.0.1 24A446 arm64e RELEASE)
 *
 * Architectural Guarantees:
 *   - ZERO new OSMetaClass subclasses (0 PAC vtables in __DATA_CONST; pac_classes: []).
 *   - ZERO __ubsan symbols (-fno-sanitize=all -fno-sanitize=undefined).
 *   - ZERO FP/SIMD instructions (-mgeneral-regs-only -mstrict-align).
 *   - ZERO dc ivac / ZERO smc instructions; SHUB_NS_DDR mapped Normal WB
 *     (kIOMapCopybackInnerCache, NEVER Device-GRE / Device-nGnRnE) with explicit
 *     64-byte dc cvac / dc civac + dsb sy PoC cache maintenance.
 *   - Strict NS-EL1 hardware fences via xring_sensor_dev_mmio_is_ns_safe() /
 *     xring_sensor_dram_is_ns_safe() / xring_sensor_pmic_is_ns_safe():
 *       * NEVER touches LPIS_CRG >= 0x800, LPIS_ACTRL >= 0x800, SPI10 (TZPC),
 *         rsv_mem_sec_sensorhub (0x43E80000), PMIC >= 0x2000 (MLDO5 0x246B),
 *         disabled CS40L26@0x43, KTZ8866A 0x08, or SMC 0xC3000C00.
 *   - Daily-driver boot-default (wave3.0): sensors.shub=1 (rot=3, ovr=0) on real
 *     silicon (!isQemu), safe-off 0 on QEMU (violin_qemu=1) or `shub-disable=1`
 *     / `xring-sensors-shub=0`, sleep-safe display-off pause (bl.pwr==0 -> 0 Hz
 *     HID, 0 MMIO, 250 ms idle sleep, <=250 ms wake resume), <=20 Hz stationary
 *     HID throttling with 0 ms immediate orientation transition delivery.
 *   - Plugs directly into @packer Wave 3.0 via violin-driver-plugin-v1 (sensors.plugin.json).
 */

#include "XringSensorCore.h"
#include "XringShubCore.h"
#include "XringImuHidCore.h"
#include "XringStylusCore.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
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
volatile uint32_t violin_knob_sensors_shub           = 0u;

/* Paired ViolinHidInput motion bridge (defined in libViolinHidInput.late.a) & XringPmic NS SPMI */
void violin_hid_publish_motion(int32_t ax_mg, int32_t ay_mg, int32_t az_mg,
                               int32_t gx_ddps, int32_t gy_ddps, int32_t gz_ddps,
                               int32_t tilt_x_ddeg, int32_t tilt_y_ddeg, int32_t tilt_z_ddeg)
    __attribute__((weak));
void violin_hid_publish_motion_cm(int32_t ax_mg, int32_t ay_mg, int32_t az_mg,
                                  int32_t gx_ddps, int32_t gy_ddps, int32_t gz_ddps,
                                  int32_t tilt_x_ddeg, int32_t tilt_y_ddeg, int32_t tilt_z_ddeg,
                                  uint32_t cm_orient)
    __attribute__((weak));
void violin_hid_set_motion_active(bool active)
    __attribute__((weak));
extern volatile uint32_t violin_motion_hid_stage __attribute__((weak));
extern volatile uint32_t violin_backlight_power_state;
int xring_pmic_ro_read_ns(uint16_t addr, uint8_t *out, size_t len);
__attribute__((weak)) int xring_pmic_sensors_enable_rails(void)
{
    return -1;
}

/* Deterministic selftest & live telemetry globals */
volatile uint32_t xring_sensors_selftest_ok    = 0u;
volatile uint32_t xring_sensors_ready          = 0u;
volatile uint32_t xring_sensors_shub_status    = 0u;
volatile uint32_t xring_sensors_shub_stage     = 0u;
volatile uint32_t xring_sensors_pl320_id       = 0u;
volatile uint32_t xring_sensors_orient         = 0u;
volatile uint32_t xring_sensors_lux            = 0u;
volatile int32_t  xring_sensors_nits1616       = XRING_ALS_NITS_MIN_Q1616;
volatile uint32_t xring_sensors_pen_dock       = 0u;
volatile uint32_t xring_sensors_imu_reports    = 0u;
volatile uint32_t xring_sensors_als_reports    = 0u;
volatile uint32_t xring_sensors_stylus_reports = 0u;
volatile uint32_t xring_sensors_shub_tx_pkts   = 0u;
volatile uint32_t xring_sensors_shub_rx_pkts   = 0u;

int    xring_sensors_selftest(uint32_t *passed_out);
int    xring_sensors_boot_init(void);
int    xring_sensors_apply_runtime_knob(void);
size_t xring_sensors_format_diag(char *out, size_t cap);
void   xring_sensors_prepare_reboot(void);

void   xring_sensors_register_hid_sink(xring_sensors_hid_sink_fn fn, void *ctx);
int    xring_sensors_feed_nvt_thp_frame(const uint8_t *frame, size_t len, uint64_t ts_ns);
int    xring_sensors_inject_imu(int32_t ax_raw_mg, int32_t ay_raw_mg, int32_t az_raw_mg,
                                int32_t gx_ddps, int32_t gy_ddps, int32_t gz_ddps);
int    xring_sensors_feed_shub_accel_gyro_mg(int32_t and_ax_mg, int32_t and_ay_mg, int32_t and_az_mg,
                                             int32_t and_gx_ddps, int32_t and_gy_ddps, int32_t and_gz_ddps);
int    xring_sensors_inject_als(uint32_t lux, uint16_t raw_ch0, uint16_t raw_ch1);
int    xring_sensors_inject_stylus(uint16_t x, uint16_t y, uint16_t pressure,
                                   int8_t tilt_x_deg, int8_t tilt_y_deg, uint8_t flags);
int    xring_sensors_set_orient(uint32_t preset_0_3);
int    xring_sensors_set_imu_mg(int32_t ax_mg, int32_t ay_mg, int32_t az_mg);
int    xring_sensors_handle_cmd(const char *line, char *out, size_t cap);

uint32_t xring_sensors_get_orientation(void);
int32_t  xring_sensors_get_als_nits1616(void);
uint32_t xring_sensors_get_shub_state(void);
uint32_t xring_sensors_get_shub_stage(void);

} // extern "C"

namespace {

constexpr uint64_t kPageGranule16K = 0x4000ULL;
constexpr size_t   kCacheLineBytes = 64u;

struct MappedWindow {
    IOMemoryDescriptor *md   = nullptr;
    IOMemoryMap        *map  = nullptr;
    uint8_t            *va   = nullptr;
    size_t              len  = 0u;
    uint64_t            phys = 0u;
};

struct SensorsRuntime {
    volatile uint32_t lock       = 0u;
    volatile uint32_t txMboxLock = 0u;
    volatile uint32_t bootInited = 0u;
    volatile uint32_t workerRunning = 0u;
    bool initialized       = false;
    bool isQemu            = false;
    bool hwProbed          = false;
    bool stopping          = false;
    bool hasMotionSample   = false;
    bool allowLpReset      = false;
    bool lpResetTried      = false;
    bool shubBootEndSeen   = false;
    bool shubAdtConnected  = false;
    bool shubSubscribed    = false;
    bool shubScreenPaused  = false;
    bool shubOssFallback   = false;
    bool accelIdDiscovered = false;
    bool orientIdDiscovered = false;
    bool gyroIdDiscovered  = false;
    bool shubLogDumped     = false;
    bool shubRspErrSeen    = false;
    bool shubDiscoveryStepDone = false;
    uint8_t shubDiscoveryStep  = 0u;
    uint8_t shubAccelWakeup    = 0u;
    uint8_t shubOrientWakeup   = 1u; /* A17 logcat L1619/L2267: device_orient id=101 uses wakeup=1 */
    uint8_t shubGyroWakeup     = 0u;
    uint8_t planarRot      = XRING_O81A_DEFAULT_PLANAR_ROT; /* O81A default 3 (overridable via imu-orient=<0..7>) */

    uint32_t shubDiscoveryStepTicks = 0u;
    uint32_t shubAccelId   = XRING_XRS_ID_ACCEL_DEFAULT;
    uint32_t shubOrientId  = XRING_XRS_ID_DEVICE_ORIENT_DEFAULT;
    uint32_t shubGyroId    = 0u;
    uint32_t shubAccelSamples = 0u;
    int32_t  lastRawAndGx  = 0;
    int32_t  lastRawAndGy  = 0;
    int32_t  lastRawAndGz  = 0;
    int8_t   lastShubDevOrient = -1;

    uint32_t lpisCrgRst2   = 0u;
    uint32_t shubDfxDot    = 0u;
    uint32_t shubStatus    = 0u;
    uint32_t shubAocOn     = 0u;
    uint32_t pl320Id       = 0u;
    uint32_t pmicRailMask  = 0u; /* bits0..2=(val&0x81)==0x81 for lldo3/mldo4/hldo6; bits8..31=raw bytes */
    xring_sensors_knob_arb_t knobArb = {};
    uint16_t shmSh2ApMagic = 0u;
    uint8_t  penHallMask   = 0u;
    uint8_t  sc96231Status = 0u;
    uint8_t  seqVc40       = 0u;
    uint8_t  seqVc42       = 0u;
    uint8_t  seqVc04       = 0u;
    uint8_t  lastEmittedCm = 0xFFu;
    uint64_t lastHidPubNs  = 0ULL;

    int32_t  lastAxMg      = 0;
    int32_t  lastAyMg      = 0;
    int32_t  lastAzMg      = 0;
    int32_t  lastGxDdps    = 0;
    int32_t  lastGyDdps    = 0;
    int32_t  lastGzDdps    = 0;
    int16_t  lastTiltX     = 0;
    int16_t  lastTiltY     = 0;
    int16_t  lastTiltZ     = 0;

    xring_shub_state_t      shubStage = XRING_SHUB_STATE_OFF;
    xring_orientation_fsm_t orientFsm = {};
    xring_als_state_t       alsState  = {};
    xring_pen_dock_state_t  dockState = XRING_PEN_DOCK_UNDOCKED;

    xring_ipc_rx_reasm_t    rxReasm40 = {};
    xring_ipc_rx_reasm_t    rxReasm42 = {};

    MappedWindow winActrl    = {};
    MappedWindow winLpisIpc  = {};
    MappedWindow winPeriIpc0 = {};
    MappedWindow winLogRing  = {}; /* 0x45000000 (1 MiB): 0xFFFF0 ring + 0xFFFF0 wr_ptr/rd_ptr */
    MappedWindow winDts      = {};
    MappedWindow winAp2Sh    = {};
    MappedWindow winSh2Ap    = {};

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

static inline void lockTxMbox()
{
    while (__atomic_exchange_n(&gSens.txMboxLock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        __asm__ volatile("yield" ::: "memory");
    }
}

static inline void unlockTxMbox()
{
    __atomic_store_n(&gSens.txMboxLock, 0u, __ATOMIC_RELEASE);
}

static uint64_t monotonicNowNs()
{
    uint64_t ns = 0u;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

/* =========================================================================
 * ARM64 PoC Cache Maintenance (dc cvac / dc civac + dsb sy; ZERO dc ivac!)
 * ========================================================================= */

static inline void arm64CleanPoC(const void *addr, size_t len)
{
    if (addr == nullptr || len == 0u) return;
    uintptr_t start = reinterpret_cast<uintptr_t>(addr) & ~(kCacheLineBytes - 1u);
    uintptr_t end   = reinterpret_cast<uintptr_t>(addr) + len;
    for (uintptr_t p = start; p < end; p += kCacheLineBytes) {
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline void arm64CleanInvalPoC(const void *addr, size_t len)
{
    if (addr == nullptr || len == 0u) return;
    uintptr_t start = reinterpret_cast<uintptr_t>(addr) & ~(kCacheLineBytes - 1u);
    uintptr_t end   = reinterpret_cast<uintptr_t>(addr) + len;
    for (uintptr_t p = start; p < end; p += kCacheLineBytes) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

/* =========================================================================
 * Fenced Persistent Window Mapping (Device-nGnRnE MMIO vs Normal WB DRAM)
 * ========================================================================= */

static bool mapNsDevWindow(MappedWindow *w, uint64_t physAddr, uint32_t size)
{
    if (w == nullptr || size == 0u || !xring_sensor_dev_mmio_is_ns_safe(physAddr, size)) {
        return false;
    }
    if (w->va != nullptr) {
        return true;
    }
    uint64_t pageBase = physAddr & ~(kPageGranule16K - 1ULL);
    uint32_t pageOff  = static_cast<uint32_t>(physAddr & (kPageGranule16K - 1ULL));
    uint64_t mapSize  = ((static_cast<uint64_t>(pageOff) + size) + (kPageGranule16K - 1ULL)) &
                        ~(kPageGranule16K - 1ULL);

    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(pageBase), static_cast<IOByteCount>(mapSize), kIODirectionInOut);
    if (md == nullptr) {
        return false;
    }
    IOMemoryMap *map = md->map(kIOMapAnywhere | kIOMapInhibitCache);
    if (map == nullptr) {
        md->release();
        return false;
    }
    IOVirtualAddress va = map->getVirtualAddress();
    if (va == 0u || map->getLength() < static_cast<IOByteCount>(pageOff) + size) {
        map->release();
        md->release();
        return false;
    }
    w->md   = md;
    w->map  = map;
    w->va   = reinterpret_cast<uint8_t *>(va + pageOff);
    w->len  = size;
    w->phys = physAddr;
    return true;
}

static bool mapNsDramWindow(MappedWindow *w, uint64_t physAddr, uint32_t size)
{
    if (w == nullptr || size == 0u || !xring_sensor_dram_is_ns_safe(physAddr, size)) {
        return false;
    }
    if (w->va != nullptr) {
        return true;
    }
    uint64_t pageBase = physAddr & ~(kPageGranule16K - 1ULL);
    uint32_t pageOff  = static_cast<uint32_t>(physAddr & (kPageGranule16K - 1ULL));
    uint64_t mapSize  = ((static_cast<uint64_t>(pageOff) + size) + (kPageGranule16K - 1ULL)) &
                        ~(kPageGranule16K - 1ULL);

    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(pageBase), static_cast<IOByteCount>(mapSize), kIODirectionInOut);
    if (md == nullptr) {
        return false;
    }
    /* Normal WB Cacheable (NEVER Device-GRE / kIOMapWriteCombineCache on non-managed DRAM!) */
    IOMemoryMap *map = md->map(kIOMapAnywhere | kIOMapCopybackInnerCache);
    if (map == nullptr) {
        md->release();
        return false;
    }
    IOVirtualAddress va = map->getVirtualAddress();
    if (va == 0u || map->getLength() < static_cast<IOByteCount>(pageOff) + size) {
        map->release();
        md->release();
        return false;
    }
    w->md   = md;
    w->map  = map;
    w->va   = reinterpret_cast<uint8_t *>(va + pageOff);
    w->len  = size;
    w->phys = physAddr;
    return true;
}

static void unmapWindow(MappedWindow *w)
{
    if (w == nullptr) return;
    if (w->map != nullptr) {
        w->map->release();
        w->map = nullptr;
    }
    if (w->md != nullptr) {
        w->md->release();
        w->md = nullptr;
    }
    w->va   = nullptr;
    w->len  = 0u;
    w->phys = 0u;
}

/* Strictly fenced one-shot NS-EL1 32-bit device MMIO read */
static bool safeReadNsMmio32(uint64_t physAddr, uint32_t *outVal)
{
    if (outVal == nullptr || (physAddr & 0x3ULL) != 0ULL ||
        !xring_sensor_dev_mmio_is_ns_safe(physAddr, 4u)) {
        return false;
    }
    uint64_t pageBase = physAddr & ~(kPageGranule16K - 1ULL);
    uint32_t pageOff  = static_cast<uint32_t>(physAddr & (kPageGranule16K - 1ULL));

    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(pageBase), static_cast<IOByteCount>(kPageGranule16K), kIODirectionIn);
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

/* Strictly fenced one-shot NS-EL1 32-bit Normal WB DRAM read with PoC dc civac */
static bool safeReadNsDram32(uint64_t physAddr, uint32_t *outVal)
{
    if (outVal == nullptr || (physAddr & 0x3ULL) != 0ULL ||
        !xring_sensor_dram_is_ns_safe(physAddr, 4u)) {
        return false;
    }
    uint64_t pageBase = physAddr & ~(kPageGranule16K - 1ULL);
    uint32_t pageOff  = static_cast<uint32_t>(physAddr & (kPageGranule16K - 1ULL));

    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(pageBase), static_cast<IOByteCount>(kPageGranule16K), kIODirectionIn);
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
    arm64CleanInvalPoC(reinterpret_cast<const void *>(va + pageOff), 4u);
    uint32_t v = *word;
    __asm__ volatile("dmb ishld" ::: "memory");
    map->release();
    md->release();
    *outVal = v;
    return true;
}

/* PL320 / LPIS_ACTRL window callbacks for XringShubCore.h */
static uint32_t winRd32Cb(void *ctx, uint32_t off)
{
    const MappedWindow *w = reinterpret_cast<const MappedWindow *>(ctx);
    if (w == nullptr || w->va == nullptr || (off & 3u) != 0u || off + 4u > w->len) {
        return 0u;
    }
    const volatile uint32_t *reg = reinterpret_cast<const volatile uint32_t *>(w->va + off);
    __asm__ volatile("dmb sy" ::: "memory");
    uint32_t v = *reg;
    __asm__ volatile("dmb sy" ::: "memory");
    return v;
}

static void winWr32Cb(void *ctx, uint32_t off, uint32_t val)
{
    MappedWindow *w = reinterpret_cast<MappedWindow *>(ctx);
    if (w == nullptr || w->va == nullptr || (off & 3u) != 0u || off + 4u > w->len) {
        return;
    }
    volatile uint32_t *reg = reinterpret_cast<volatile uint32_t *>(w->va + off);
    __asm__ volatile("dsb sy" ::: "memory");
    *reg = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void adaptiveDelayUsCb(void *, uint32_t us)
{
    if (us >= 1000u) {
        IOSleep(us / 1000u);
        uint32_t rem = us % 1000u;
        if (rem > 0u) IODelay(rem);
    } else if (us > 0u) {
        IODelay(us);
    }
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

/* Strictly fenced read-only PMIC NS SPMI (< 0x2000) probe of sensor rails lldo3/mldo4/hldo6.
 * Checks BOTH bit 7 (VR_EN hardware readback) AND bit 0 (SW_EN) per top_reg.h & PROTOCOL.md §2.2. */
static uint32_t probeSensorPmicRailsRo()
{
    static const uint16_t kRailRegs[3] = {
        XRING_PMIC_LLDO3_PWR_REG,
        XRING_PMIC_MLDO4_PWR_REG,
        XRING_PMIC_HLDO6_PWR_REG,
    };
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < 3u; ++i) {
        if (!xring_sensor_pmic_is_ns_safe(kRailRegs[i])) {
            continue;
        }
        uint8_t val = 0u;
        if (xring_pmic_ro_read_ns(kRailRegs[i], &val, 1u) == 0) {
            if ((val & (XRING_PMIC_PWR_VR_EN_BIT | XRING_PMIC_PWR_SW_EN_BIT)) ==
                (XRING_PMIC_PWR_VR_EN_BIT | XRING_PMIC_PWR_SW_EN_BIT)) {
                mask |= (1u << i);
            }
            mask |= (static_cast<uint32_t>(val) << (8u + (i * 8u)));
        }
    }
    return mask;
}

/* Ensures O81A XR_REGL_UNSEC sensor rails (LLDO3 1.2V, MLDO4 1.8V, HLDO6 3.3V) are powered ON
 * before SensorHub boot trigger. Uses RO check first -> optional weak XringPmic hook ->
 * hard-allowlisted SPMI Ch1 RMW (exact audio@1.6 pattern) + RO readback verification. */
static uint32_t ensureSensorPmicRailsEnabled()
{
    uint32_t mask = probeSensorPmicRailsRo();
    if ((mask & 0x07u) == 0x07u) {
        lockSens();
        gSens.pmicRailMask = mask;
        unlockSens();
        return mask;
    }
    if (xring_pmic_sensors_enable_rails() == 0) {
        mask = probeSensorPmicRailsRo();
        if ((mask & 0x07u) == 0x07u) {
            lockSens();
            gSens.pmicRailMask = mask;
            unlockSens();
            return mask;
        }
    }

    MappedWindow wSpmi = {};
    if (mapNsDevWindow(&wSpmi, XRING_SPMI_BASE, XRING_SPMI_SIZE)) {
        xring_pl320_io_t spmiIo = {};
        spmiIo.rd32     = winRd32Cb;
        spmiIo.wr32     = winWr32Cb;
        spmiIo.delay_us = adaptiveDelayUsCb;
        spmiIo.ctx      = &wSpmi;

        struct RailCfg {
            uint16_t pwrReg;
            uint16_t vsetReg;
            uint8_t  vsetMask;
            uint8_t  vsetCode;
        };
        static const RailCfg kRails[3] = {
            { XRING_PMIC_LLDO3_PWR_REG, XRING_PMIC_LLDO3_VSET_REG, XRING_PMIC_LLDO3_VSET_MASK, XRING_PMIC_LLDO3_VSET_1V2 },
            { XRING_PMIC_MLDO4_PWR_REG, XRING_PMIC_MLDO4_VSET_REG, XRING_PMIC_MLDO4_VSET_MASK, XRING_PMIC_MLDO4_VSET_1V8 },
            { XRING_PMIC_HLDO6_PWR_REG, XRING_PMIC_HLDO6_VSET_REG, XRING_PMIC_HLDO6_VSET_MASK, XRING_PMIC_HLDO6_VSET_3V3 },
        };
        uint32_t spmiMask = 0u;
        for (uint32_t i = 0u; i < 3u; ++i) {
            uint8_t after = 0u;
            int rc = xring_shub_spmi_ch1_enable_sensor_rail(
                &spmiIo, kRails[i].pwrReg, kRails[i].vsetReg,
                kRails[i].vsetMask, kRails[i].vsetCode, &after);
            if (rc == 0) {
                spmiMask |= (1u << i);
            }
            spmiMask |= (static_cast<uint32_t>(after) << (8u + (i * 8u)));
        }
        unmapWindow(&wSpmi);
        uint32_t roMask = probeSensorPmicRailsRo();
        mask = (roMask != 0u) ? roMask : spmiMask;
    }

    lockSens();
    gSens.pmicRailMask = mask;
    unlockSens();
    kprintf("[XRING_SENSORS] shub pmic_rails=0x%08x (lldo3=0x%02x mldo4=0x%02x hldo6=0x%02x)\n",
            mask, (mask >> 8u) & 0xFFu, (mask >> 16u) & 0xFFu, (mask >> 24u) & 0xFFu);
    return mask;
}

/* Non-destructive NS-EL1 live hardware probe of SHUB control plane, PMIC rails, & PL320 IPC. */
static void probeLiveNsControlPlane()
{
    if (gSens.isQemu || gSens.stopping) {
        return;
    }

    uint32_t crgRst2 = 0u, dfxDot1 = 0u, dfxDot2 = 0u, shStat = 0u, aocOn = 0u;
    uint32_t pid0 = 0u, pid1 = 0u, pid2 = 0u, pid3 = 0u;
    uint32_t shmWord0 = 0u, bspDtsSize = 0u;

    /* 1. LPIS_CRG NS-only lower half (< 0x800): RST2_RO (+0x28) */
    (void)safeReadNsMmio32(XRING_LPIS_CRG_BASE + XRING_LPIS_CRG_RST2_RO, &crgRst2);

    /* 2. LPIS_ACTRL NS-only (< 0x800): SH_DFX_SYS_STATUS (+0x80 double-read 3 us, bit 29) + SH_STATUS + AOC_ON */
    (void)safeReadNsMmio32(XRING_LPIS_ACTRL_BASE + XRING_LPIS_ACTRL_SH_DFX_SYS_STATUS, &dfxDot1);
    IODelay(3u);
    (void)safeReadNsMmio32(XRING_LPIS_ACTRL_BASE + XRING_LPIS_ACTRL_SH_DFX_SYS_STATUS, &dfxDot2);
    (void)safeReadNsMmio32(XRING_LPIS_ACTRL_BASE + XRING_LPIS_ACTRL_SH_STATUS, &shStat);
    (void)safeReadNsMmio32(XRING_LPIS_ACTRL_BASE + XRING_LPIS_ACTRL_SH_AOC_ON, &aocOn);
    bool bit29Ready = (((dfxDot1 & XRING_SH_SYS_STATUS_READY_MASK) &
                        (dfxDot2 & XRING_SH_SYS_STATUS_READY_MASK)) != 0u);

    /* 3. LPIS_IPC_NS (PL320 PrimeCell ID at +0xFE0..+0xFEC -> expected 0x00041320) */
    bool pidOk = safeReadNsMmio32(XRING_LPIS_IPC_NS_BASE + 0xFE0ULL, &pid0) &&
                 safeReadNsMmio32(XRING_LPIS_IPC_NS_BASE + 0xFE4ULL, &pid1) &&
                 safeReadNsMmio32(XRING_LPIS_IPC_NS_BASE + 0xFE8ULL, &pid2) &&
                 safeReadNsMmio32(XRING_LPIS_IPC_NS_BASE + 0xFECULL, &pid3);
    uint32_t pl320 = pidOk ? ((pid0 & 0xFFu) | ((pid1 & 0xFFu) << 8u) |
                              ((pid2 & 0xFFu) << 16u) | ((pid3 & 0xFFu) << 24u))
                           : 0u;

    /* 4. SHUB_NS_DDR SH2AP struct ipc_shm header + 0x45300000 bsp_dts_size (Normal WB + dc civac) */
    (void)safeReadNsDram32(XRING_SHUB_NS_DDR_IPC_SH2AP, &shmWord0);
    (void)safeReadNsDram32(XRING_SHUB_NS_DDR_DTS, &bspDtsSize);
    uint16_t shmMagic = static_cast<uint16_t>((shmWord0 >> 1u) & 0x7FFFu);

    /* 5. Read-only NS PMIC SPMI (< 0x2000) check of lldo3/mldo4/hldo6 */
    uint32_t pmicMask = probeSensorPmicRailsRo();

    lockSens();
    gSens.lpisCrgRst2   = crgRst2;
    gSens.shubDfxDot    = dfxDot2;
    gSens.shubStatus    = dfxDot2; /* LPIS_ACTRL + 0x0080 (bit 29 is true SHUB ready bit!) */
    gSens.shubAocOn     = aocOn;
    gSens.pl320Id       = pl320;
    gSens.pmicRailMask  = pmicMask;
    gSens.shmSh2ApMagic = shmMagic;
    gSens.hwProbed      = true;
    unlockSens();

    __atomic_store_n(&xring_sensors_shub_status, dfxDot2, __ATOMIC_RELEASE);
    __atomic_store_n(&xring_sensors_pl320_id, pl320, __ATOMIC_RELEASE);

    kprintf("[XRING_SENSORS] ns_probe crg_rst2=0x%x sys_stat=0x%x(rdy=%u) sh_stat=0x%x aoc=0x%x pl320=0x%08x dts_sz=%u shm=0x%04x pmic=0x%08x\n",
            crgRst2, dfxDot2, bit29Ready ? 1u : 0u, shStat, aocOn, pl320,
            bspDtsSize, static_cast<unsigned>(shmMagic), pmicMask);
}

/* =========================================================================
 * Stage 2 SHUB Transport, DTS Staging, Handshake & Streaming Worker
 * ========================================================================= */

static void setShubStage(xring_shub_state_t st)
{
    lockSens();
    gSens.shubStage = st;
    unlockSens();
    __atomic_store_n(&xring_sensors_shub_stage, static_cast<uint32_t>(st), __ATOMIC_RELEASE);
}

static bool ensureShubWindowsMapped(bool needPeriIpc0)
{
    bool ok = mapNsDevWindow(&gSens.winActrl, XRING_LPIS_ACTRL_BASE, XRING_LPIS_ACTRL_NS_LIMIT) &&
              mapNsDevWindow(&gSens.winLpisIpc, XRING_LPIS_IPC_NS_BASE, XRING_LPIS_IPC_NS_SIZE) &&
              mapNsDramWindow(&gSens.winLogRing, XRING_SHUB_NS_DDR_LOG, XRING_SHUB_NS_DDR_LOG_SIZE) &&
              mapNsDramWindow(&gSens.winDts, XRING_SHUB_NS_DDR_DTS, XRING_SH_DTS_WINDOW_BYTES) &&
              mapNsDramWindow(&gSens.winAp2Sh, XRING_SHUB_NS_DDR_IPC_AP2SH, XRING_SHUB_SHM_AP2SH_SIZE) &&
              mapNsDramWindow(&gSens.winSh2Ap, XRING_SHUB_NS_DDR_IPC_SH2AP, XRING_SHUB_SHM_SH2AP_SIZE);
    if (ok && needPeriIpc0) {
        ok = mapNsDevWindow(&gSens.winPeriIpc0, XRING_PERI_IPC0_NS_BASE, XRING_PERI_IPC0_NS_SIZE);
    }
    return ok;
}

static int shubSendLpisMsg(const xring_pl320_vc_cfg_t &vc, uint8_t *seqIo,
                           uint16_t tag, uint8_t cmd,
                           const uint8_t *payload, size_t payloadLen)
{
    if (gSens.winLpisIpc.va == nullptr) {
        return -1;
    }
    xring_pl320_io_t io = {};
    io.rd32     = winRd32Cb;
    io.wr32     = winWr32Cb;
    io.delay_us = adaptiveDelayUsCb;
    io.ctx      = &gSens.winLpisIpc;
    lockTxMbox();
    int rc = xring_ipc_tx_send_msg(&io, &vc, seqIo, tag, cmd, payload, payloadLen,
                                   50000u, 300000u);
    unlockTxMbox();
    if (rc == 0) {
        __atomic_add_fetch(&xring_sensors_shub_tx_pkts, 1u, __ATOMIC_RELAXED);
    }
    return rc;
}

static int shubSendRawAdtBuf(const uint8_t *adtBuf, size_t adtLen)
{
    if (adtBuf == nullptr || adtLen == 0u || adtLen > XRING_IPC_LONG_MAX_PAYLOAD) {
        return -1;
    }
    xring_pl320_vc_cfg_t vc40 = xring_shub_vc_cfg_data();
    return shubSendLpisMsg(vc40, &gSens.seqVc40, XRING_SH_TAG_SENSOR_FRAMEWORK, 0u, adtBuf, adtLen);
}

static int shubSendGetSensorInfo(uint32_t androidSensorType)
{
    uint8_t buf[32];
    size_t adtLen = 0u;
    int rc = xring_xrs_encode_get_info_adt(buf, sizeof(buf), androidSensorType, &adtLen);
    if (rc != 0) return rc;
    return shubSendRawAdtBuf(buf, adtLen);
}

static int shubSendSensorRequest(uint32_t sensorId, uint8_t action, uint8_t wakeupType, int64_t samplingNs)
{
    uint8_t buf[48];
    size_t adtLen = 0u;
    int rc = xring_xrs_encode_request_adt(buf, sizeof(buf), sensorId, action, wakeupType, samplingNs, 0LL, &adtLen);
    if (rc != 0) return rc;
    return shubSendRawAdtBuf(buf, adtLen);
}

static bool stageO81aDtsAndZeroLogPtr()
{
    if (gSens.winDts.va == nullptr || gSens.winLogRing.va == nullptr ||
        gSens.winLogRing.len < (XRING_SHUB_LOG_RING_BYTES + XRING_SHUB_LOG_HDR_BYTES)) {
        return false;
    }
    /* 1. Inspect existing bsp_dts_size at 0x45300000 (PoC clean-invalidate before read) */
    arm64CleanInvalPoC(gSens.winDts.va, 64u);
    uint32_t existingSize = xring_shub_rd_u32_le(gSens.winDts.va);
    uint64_t nowNs = monotonicNowNs();

    bool needStage = (existingSize == 0u);
    if (existingSize == XRING_SH_BSP_DTS_SIZE_A17 || existingSize == XRING_SH_BSP_DTS_SIZE_V66) {
        /* Validate sh_app_dts header (+0x00 app_dts_start, +0x04 app_dts_size) & cat0 (+0x70) */
        const uint8_t *app = gSens.winDts.va + existingSize;
        arm64CleanInvalPoC(app, 128u);
        uint32_t a0  = xring_shub_rd_u32_le(app + 0u);
        uint32_t a4  = xring_shub_rd_u32_le(app + 4u);
        uint32_t a8  = xring_shub_rd_u32_le(app + 8u);
        uint32_t a12 = xring_shub_rd_u32_le(app + 12u);
        uint8_t  c0  = app[XRING_SH_APP_DTS_HDR_A17 + 0u];
        uint8_t  c1  = app[XRING_SH_APP_DTS_HDR_A17 + 1u];
        kprintf("[XRING_SENSORS] shub dts_check bsp_sz=0x%x app_hdr=(0x%08x,0x%08x,0x%08x,0x%08x) cat0=(%u,%u)\n",
                existingSize, a0, a4, a8, a12,
                static_cast<unsigned>(c0), static_cast<unsigned>(c1));
        if (!xring_shub_app_dts_header_is_valid(app, 128u)) {
            kprintf("[XRING_SENSORS] shub repairing corrupted warm sh_app_dts -> re-staging A17 O81A DTS\n");
            needStage = true;
        }
    }

    if (needStage) {
        /* Cold boot or warm-DDR repair: stage full A17 O81A sh_bsp_dts (0x1058) + sh_app_dts (excl@+0x08) */
        constexpr size_t kDtsBufCap = 8192u;
        uint8_t *tmp = reinterpret_cast<uint8_t *>(IOMalloc(kDtsBufCap));
        if (tmp == nullptr) {
            return false;
        }
        size_t written = xring_shub_build_o81a_dts(tmp, kDtsBufCap, 0u, nowNs, nowNs, nowNs, 0u);
        if (written == 0u || written > gSens.winDts.len) {
            IOFree(tmp, kDtsBufCap);
            return false;
        }
        xring_shub_copy_bytes(gSens.winDts.va, tmp, written);
        arm64CleanPoC(gSens.winDts.va, written);
        const uint8_t *app = tmp + XRING_SH_BSP_DTS_SIZE_A17;
        kprintf("[XRING_SENSORS] shub staged A17 O81A DTS at 0x45300000 (%u B, bsp=0x%x, app_hdr=(0x%08x,0x%08x,0x%08x,0x%08x), cat0=(%u,%u))\n",
                static_cast<unsigned>(written),
                static_cast<unsigned>(XRING_SH_BSP_DTS_SIZE_A17),
                xring_shub_rd_u32_le(app + 0u),
                xring_shub_rd_u32_le(app + 4u),
                xring_shub_rd_u32_le(app + 8u),
                xring_shub_rd_u32_le(app + 12u),
                static_cast<unsigned>(app[XRING_SH_APP_DTS_HDR_A17 + 0u]),
                static_cast<unsigned>(app[XRING_SH_APP_DTS_HDR_A17 + 1u]));
        IOFree(tmp, kDtsBufCap);
    } else if (existingSize == XRING_SH_BSP_DTS_SIZE_A17 || existingSize == XRING_SH_BSP_DTS_SIZE_V66) {
        /* Warm handoff: preserve verified running SHUB DTS, refresh time_sync_info (+0x58..+0x6F) only */
        xring_shub_wr_u64_le(gSens.winDts.va + XRING_SH_BSP_OFF_TIMESYNC + 0u, nowNs);
        xring_shub_wr_u64_le(gSens.winDts.va + XRING_SH_BSP_OFF_TIMESYNC + 8u, nowNs);
        xring_shub_wr_u64_le(gSens.winDts.va + XRING_SH_BSP_OFF_TIMESYNC + 16u, nowNs);
        arm64CleanPoC(gSens.winDts.va + XRING_SH_BSP_OFF_TIMESYNC, 24u);
        kprintf("[XRING_SENSORS] shub preserved existing DTS (bsp_sz=0x%x), refreshed timesync\n",
                existingSize);
    } else {
        kprintf("[XRING_SENSORS] shub existing DTS bsp_sz=0x%x (non-standard; left untouched)\n",
                existingSize);
    }

    /* 2. Zero SHUB log DDR wr_ptr/rd_ptr at 0x450FFFF0 (shub_log.c:267 sh_log_ddr_rd_ptr_init) */
    uint8_t *logHdr = gSens.winLogRing.va + XRING_SHUB_LOG_RING_BYTES;
    xring_shub_wr_u64_le(logHdr, 0ULL);
    arm64CleanPoC(logHdr, XRING_SHUB_LOG_HDR_BYTES);
    return true;
}

/* Zero-risk one-shot NuttX plaintext log-tail diagnostic (0x45000000, size 0xFFFF0, wr_ptr@0x450FFFF0).
 * Marked noinline so its 520 B stack scratch stays strictly outside shubWorkerThread's frame. */
static __attribute__((noinline)) void dumpShubLogRingTailOnce(const char *reason)
{
    if (gSens.shubLogDumped || gSens.isQemu) {
        return;
    }
    gSens.shubLogDumped = true;

    xring_pl320_vc_cfg_t vc42 = xring_shub_vc_cfg_default();
    int flushRc = shubSendLpisMsg(vc42, &gSens.seqVc42,
                                  XRING_SH_TAG_DFX, XRING_SH_CMD_DFX_LOGFLUSH,
                                  nullptr, 0u);
    IOSleep(20u);

    if (gSens.winLogRing.va == nullptr ||
        gSens.winLogRing.len < (XRING_SHUB_LOG_RING_BYTES + XRING_SHUB_LOG_HDR_BYTES)) {
        kprintf("[XRING_SENSORS] shub_log(%s) flush_rc=%d win_unmapped\n", reason, flushRc);
        return;
    }

    const uint8_t *ring = gSens.winLogRing.va;
    const uint8_t *hdr  = ring + XRING_SHUB_LOG_RING_BYTES;
    arm64CleanInvalPoC(hdr, XRING_SHUB_LOG_HDR_BYTES);
    uint32_t wrPtr = xring_shub_rd_u32_le(hdr + XRING_SHUB_LOG_HDR_WR_OFF);
    uint32_t rdPtr = xring_shub_rd_u32_le(hdr + XRING_SHUB_LOG_HDR_RD_OFF);

    if (wrPtr > XRING_SHUB_LOG_RING_BYTES) {
        kprintf("[XRING_SENSORS] shub_log(%s) flush_rc=%d wr=0x%x rd=0x%x (invalid)\n",
                reason, flushRc, wrPtr, rdPtr);
        return;
    }

    /* Check last byte of ring to detect wrap-around, then PoC-invalidate ONLY the <=512B tail spans */
    arm64CleanInvalPoC(ring + (XRING_SHUB_LOG_RING_BYTES - 1u), 1u);
    bool wrapped = (ring[XRING_SHUB_LOG_RING_BYTES - 1u] != 0u);
    xring_shub_log_spans_t spans = {};
    if (!xring_shub_log_tail_spans(XRING_SHUB_LOG_RING_BYTES, wrPtr, 512u, wrapped, &spans)) {
        kprintf("[XRING_SENSORS] shub_log(%s) flush_rc=%d wr=%u rd=%u (span_err)\n",
                reason, flushRc, wrPtr, rdPtr);
        return;
    }
    if (spans.len1 > 0u) {
        arm64CleanInvalPoC(ring + spans.off1, spans.len1);
    }
    if (spans.len2 > 0u) {
        arm64CleanInvalPoC(ring + spans.off2, spans.len2);
    }

    char tailBuf[520];
    size_t n = xring_shub_extract_log_tail(ring, XRING_SHUB_LOG_RING_BYTES,
                                           wrPtr, 512u, tailBuf, sizeof(tailBuf));
    if (n == 0u) {
        kprintf("[XRING_SENSORS] shub_log(%s) flush_rc=%d wr=%u rd=%u (empty)\n",
                reason, flushRc, wrPtr, rdPtr);
        return;
    }
    kprintf("[XRING_SENSORS] shub_log(%s) flush_rc=%d wr=%u rd=%u len=%u [0]: %.256s\n",
            reason, flushRc, wrPtr, rdPtr, static_cast<unsigned>(n), tailBuf);
    if (n > 256u) {
        kprintf("[XRING_SENSORS] shub_log(%s) [1]: %.256s\n", reason, tailBuf + 256u);
    }
}

static void publishMotionToHidBridge(int32_t axMg, int32_t ayMg, int32_t azMg,
                                     int32_t gxDdps, int32_t gyDdps, int32_t gzDdps,
                                     int32_t tiltX, int32_t tiltY, int32_t tiltZ,
                                     uint32_t cmOrient);

static void syncMotionHidActiveState();

/* Layer 5 Inner Sensor Protocol RX handler (PROTOCOL.md §3-§5: RSP, SENSOR_INFO_RSP, IMU, DeviceOrient) */
static void handleShubAdtPacket(const xring_adt_pkt_view_t *pkt, void *)
{
    if (pkt == nullptr) {
        return;
    }
    if (pkt->type == XRING_ADT_TYPE_CONNECT) {
        gSens.shubAdtConnected = true;
        kprintf("[XRING_SENSORS] shub ADT CONNECT received (flag=0x%02x len=%u)\n",
                static_cast<unsigned>(pkt->bit_flag), static_cast<unsigned>(pkt->data_len));
        return;
    }
    if (pkt->type == XRING_ADT_TYPE_DISCONNECT) {
        gSens.shubAdtConnected = false;
        gSens.shubSubscribed   = false;
        kprintf("[XRING_SENSORS] shub ADT DISCONNECT received\n");
        return;
    }
    if (pkt->type == XRING_ADT_TYPE_RSP) {
        xring_xrs_rsp_t rsp = {};
        if (xring_xrs_decode_rsp(pkt->data, pkt->data_len, &rsp) == 0) {
            kprintf("[XRING_SENSORS] shub RSP id=%u act=%u status=%d\n",
                    rsp.sensor_id, static_cast<unsigned>(rsp.req_action), rsp.status);
            if (rsp.status != 0 && pkt->data != nullptr && pkt->data_len >= XRING_XRS_RSP_BYTES) {
                gSens.shubRspErrSeen = true;
                kprintf("[XRING_SENSORS] shub RSP raw12=%02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x (flag=0x%02x len=%u)\n",
                        pkt->data[0], pkt->data[1], pkt->data[2], pkt->data[3],
                        pkt->data[4], pkt->data[5], pkt->data[6], pkt->data[7],
                        pkt->data[8], pkt->data[9], pkt->data[10], pkt->data[11],
                        static_cast<unsigned>(pkt->bit_flag), static_cast<unsigned>(pkt->data_len));
            }
        } else {
            gSens.shubRspErrSeen = true;
            kprintf("[XRING_SENSORS] shub RSP malformed flag=0x%02x len=%u\n",
                    static_cast<unsigned>(pkt->bit_flag), static_cast<unsigned>(pkt->data_len));
        }
        return;
    }
    if (pkt->type != XRING_ADT_TYPE_NORMAL || pkt->data == nullptr || pkt->data_len < XRING_XRS_EVT_HDR_BYTES) {
        return;
    }

    xring_xrs_event_view_t evt = {};
    if (xring_xrs_decode_event_hdr(pkt->data, pkt->data_len, &evt) != 0) {
        return;
    }

    /* 1. Dynamic Sensor Discovery Response (event_type=0x04, sensor_id=0x51, N * 200 B records;
     *    log even when data_len == 0 so empty responses are never silently dropped!) */
    if (evt.event_type == XRING_XRS_EVT_SENSOR_INFO_RSP) {
        gSens.shubDiscoveryStepDone = true;
        uint32_t recCnt = static_cast<uint32_t>(evt.data_len / XRING_XRS_SENSOR_INFO_WIRE_BYTES);
        kprintf("[XRING_SENSORS] shub info_rsp sid=0x%x len=%u cnt=%u\n",
                evt.sensor_id, static_cast<unsigned>(evt.data_len), recCnt);
        if (evt.data == nullptr || recCnt == 0u) {
            return;
        }
        uint32_t foundId = 0u;
        uint32_t foundFlags = 0u;
        if (xring_xrs_find_sensor_info_in_list(evt.data, evt.data_len,
                                               static_cast<int32_t>(XRING_ANDROID_SENSOR_TYPE_ACCEL),
                                               &foundId, &foundFlags)) {
            gSens.shubAccelId       = foundId;
            gSens.shubAccelWakeup   = ((foundFlags & 0x01u) != 0u) ? 1u : 0u;
            gSens.accelIdDiscovered = true;
            kprintf("[XRING_SENSORS] shub discovered ACCEL xr_id=%u flags=0x%x wkup=%u\n",
                    foundId, foundFlags, static_cast<unsigned>(gSens.shubAccelWakeup));
        } else if (!gSens.accelIdDiscovered &&
                   xring_xrs_find_sensor_info_in_list(evt.data, evt.data_len,
                                                      static_cast<int32_t>(XRING_ANDROID_SENSOR_TYPE_ACCEL_UNCAL),
                                                      &foundId, &foundFlags)) {
            gSens.shubAccelId       = foundId;
            gSens.shubAccelWakeup   = ((foundFlags & 0x01u) != 0u) ? 1u : 0u;
            gSens.accelIdDiscovered = true;
            kprintf("[XRING_SENSORS] shub discovered ACCEL_UNCAL xr_id=%u flags=0x%x wkup=%u\n",
                    foundId, foundFlags, static_cast<unsigned>(gSens.shubAccelWakeup));
        }
        if (xring_xrs_find_sensor_info_in_list(evt.data, evt.data_len,
                                               static_cast<int32_t>(XRING_ANDROID_SENSOR_TYPE_DEVICE_ORIENT),
                                               &foundId, &foundFlags)) {
            gSens.shubOrientId       = foundId;
            gSens.shubOrientWakeup   = 1u; /* A17 logcat L1619/L2267: device_orient always requested with wakeup=1 */
            gSens.orientIdDiscovered = true;
            kprintf("[XRING_SENSORS] shub discovered DEVICE_ORIENT xr_id=%u flags=0x%x wkup=%u\n",
                    foundId, foundFlags, static_cast<unsigned>(gSens.shubOrientWakeup));
        }
        if (xring_xrs_find_sensor_info_in_list(evt.data, evt.data_len,
                                               static_cast<int32_t>(XRING_ANDROID_SENSOR_TYPE_GYRO),
                                               &foundId, &foundFlags)) {
            gSens.shubGyroId       = foundId;
            gSens.shubGyroWakeup   = ((foundFlags & 0x01u) != 0u) ? 1u : 0u;
            gSens.gyroIdDiscovered = true;
            kprintf("[XRING_SENSORS] shub discovered GYRO xr_id=%u flags=0x%x wkup=%u\n",
                    foundId, foundFlags, static_cast<unsigned>(gSens.shubGyroWakeup));
        }
        return;
    }

    /* 2. Live Sensor Data Events (0x01 NON_WAKEUP or 0x0B WAKEUP) */
    if ((evt.event_type != XRING_XRS_EVT_DATA_NON_WAKEUP && evt.event_type != XRING_XRS_EVT_DATA_WAKEUP) ||
        evt.data == nullptr || evt.data_len == 0u) {
        return;
    }

    if (gSens.shubGyroId != 0u && evt.sensor_id == gSens.shubGyroId) {
        size_t count = evt.data_len / XRING_XRS_IMU_SAMPLE_BYTES;
        if (count > 0u) {
            const uint8_t *lastRec = evt.data + ((count - 1u) * XRING_XRS_IMU_SAMPLE_BYTES);
            xring_xrs_imu_decoded_t dec = {};
            if (xring_xrs_decode_imu_sample(lastRec, XRING_XRS_IMU_SAMPLE_BYTES, true, &dec) == 0) {
                gSens.lastRawAndGx = dec.x;
                gSens.lastRawAndGy = dec.y;
                gSens.lastRawAndGz = dec.z;
            }
        }
        return;
    }

    if (evt.sensor_id == gSens.shubAccelId ||
        evt.sensor_id == XRING_XRS_ID_ACCEL_DEFAULT ||
        evt.sensor_id == XRING_XRS_ID_ACCEL_UNCAL_DEFAULT) {
        size_t count = evt.data_len / XRING_XRS_IMU_SAMPLE_BYTES;
        if (count > 0u) {
            const uint8_t *lastRec = evt.data + ((count - 1u) * XRING_XRS_IMU_SAMPLE_BYTES);
            xring_xrs_imu_decoded_t dec = {};
            if (xring_xrs_decode_imu_sample(lastRec, XRING_XRS_IMU_SAMPLE_BYTES, false, &dec) == 0) {
                gSens.shubAccelSamples++;
                (void)xring_sensors_feed_shub_accel_gyro_mg(dec.x, dec.y, dec.z,
                                                            gSens.lastRawAndGx,
                                                            gSens.lastRawAndGy,
                                                            gSens.lastRawAndGz);
            }
        }
        return;
    }

    if (evt.sensor_id == gSens.shubOrientId || evt.sensor_id == XRING_XRS_ID_DEVICE_ORIENT_DEFAULT) {
        size_t count = evt.data_len / XRING_XRS_DEV_ORIENT_SAMPLE_BYTES;
        if (count > 0u) {
            const uint8_t *lastRec = evt.data + ((count - 1u) * XRING_XRS_DEV_ORIENT_SAMPLE_BYTES);
            xring_xrs_dev_orient_decoded_t dori = {};
            if (xring_xrs_decode_device_orient_sample(lastRec, XRING_XRS_DEV_ORIENT_SAMPLE_BYTES, &dori) == 0) {
                int8_t prev = gSens.lastShubDevOrient;
                gSens.lastShubDevOrient = dori.orientation;
                if (dori.orientation != prev) {
                    kprintf("[XRING_SENSORS] shub device_orient id=%u rot=%d (acc_samples=%u)\n",
                            evt.sensor_id, static_cast<int>(dori.orientation), gSens.shubAccelSamples);
                }
                /* Secondary fallback: if accel hasn't delivered samples yet, drive 0xFF0C directly */
                if (gSens.shubAccelSamples == 0u && dori.orientation >= 0 && dori.orientation <= 3) {
                    const bool dispOn = (__atomic_load_n(&violin_backlight_power_state, __ATOMIC_ACQUIRE) != 0u);
                    lockSens();
                    bool ovr    = gSens.knobArb.manual_override;
                    bool paused = gSens.shubScreenPaused;
                    uint8_t rot = gSens.planarRot;
                    unlockSens();
                    if (!ovr && !paused && dispOn) {
                        xring_sensor_orientation_t cm = xring_xrs_device_orient_to_cm(dori.orientation, rot);
                        if (cm != XRING_ORIENT_UNKNOWN) {
                            uint32_t preset = XRING_ORIENT_PRESET_PORTRAIT;
                            if (cm == XRING_ORIENT_LANDSCAPE_LEFT) preset = XRING_ORIENT_PRESET_LANDSCAPE_LEFT;
                            else if (cm == XRING_ORIENT_PORTRAIT_UPSIDE_DOWN) preset = XRING_ORIENT_PRESET_PORTRAIT_UPSIDEDOWN;
                            else if (cm == XRING_ORIENT_LANDSCAPE_RIGHT) preset = XRING_ORIENT_PRESET_LANDSCAPE_RIGHT;
                            xring_imu_motion_sample_t s = {};
                            if (xring_imu_sample_from_preset(preset, &s) == 0) {
                                lockSens();
                                gSens.orientFsm.current = cm;
                                gSens.lastEmittedCm     = static_cast<uint8_t>(cm);
                                gSens.lastAxMg          = s.ax_mg;
                                gSens.lastAyMg          = s.ay_mg;
                                gSens.lastAzMg          = s.az_mg;
                                unlockSens();
                                __atomic_store_n(&xring_sensors_orient, static_cast<uint32_t>(cm), __ATOMIC_RELEASE);
                                __atomic_add_fetch(&xring_sensors_imu_reports, 1u, __ATOMIC_RELAXED);
                                publishMotionToHidBridge(s.ax_mg, s.ay_mg, s.az_mg,
                                                         0, 0, 0,
                                                         s.tilt_x_ddeg, s.tilt_y_ddeg, s.tilt_z_ddeg,
                                                         static_cast<uint32_t>(cm));
                            }
                        }
                    }
                }
            }
        }
    }
}

static void logRxPayloadHex(const char *prefix, uint8_t vcId, const xring_ipc_rx_msg_t &msg)
{
    uint8_t b[16] = {};
    uint32_t copyLen = (msg.payload != nullptr && msg.payload_len > 0u)
                           ? ((msg.payload_len < 16u) ? msg.payload_len : 16u)
                           : 0u;
    for (uint32_t i = 0u; i < copyLen; ++i) {
        b[i] = msg.payload[i];
    }
    kprintf("[XRING_SENSORS] %s vc=0x%02x tag=0x%04x cmd=0x%02x ctrl=0x%02x pt=%u len=%u hex=%02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x\n",
            prefix,
            static_cast<unsigned>(vcId),
            static_cast<unsigned>(msg.header.tag),
            static_cast<unsigned>(msg.header.cmd),
            static_cast<unsigned>(msg.header.control),
            static_cast<unsigned>(msg.pkt_type),
            msg.payload_len,
            b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
            b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

static void dispatchShubIpcRxMsg(uint8_t vcId, const xring_ipc_rx_msg_t &msg)
{
    __atomic_add_fetch(&xring_sensors_shub_rx_pkts, 1u, __ATOMIC_RELAXED);

    if (vcId == XRING_SHUB_IPC_VC_DEFAULT) {
        if (msg.header.tag == XRING_SH_TAG_PM_AP_SR && msg.header.cmd == XRING_SH_CMD_BOOT_STATE) {
            xring_shub_boot_msg_t bm = {};
            if (xring_shub_decode_boot_state_pkt(&msg, &bm) == 0) {
                kprintf("[XRING_SENSORS] shub boot_state=0x%04x recovery=0x%02x\n",
                        static_cast<unsigned>(bm.boot_state),
                        static_cast<unsigned>(bm.recovery_state));
                if (bm.boot_state == XRING_SH_BOOT_APP_INIT_END) {
                    gSens.shubBootEndSeen = true;
                }
            }
            return;
        }
        if (msg.header.tag == XRING_SH_TAG_SENSOR_PROBE) {
            /* A17 shub_sensor.ko dl_ipc_recv_cb (VC 0x42 TAG 0x13): 14 B hardware sensor probe bitmap */
            logRxPayloadHex("shub probe_bitmap", vcId, msg);
            return;
        }
        logRxPayloadHex("shub vc42_rx", vcId, msg);
        return;
    }

    if (vcId == XRING_SHUB_IPC_VC_DATA && msg.header.tag == XRING_SH_TAG_SENSOR_FRAMEWORK) {
        if (msg.pkt_type == XRING_IPC_PKT_TYPE_SHORT || msg.pkt_type == XRING_IPC_PKT_TYPE_LONG) {
            if (msg.payload != nullptr && msg.payload_len > 0u) {
                (void)xring_adt_parse_ipc_stream(msg.payload, msg.payload_len,
                                                 msg.header.cmd, handleShubAdtPacket, nullptr);
            }
        } else if (msg.pkt_type == XRING_IPC_PKT_TYPE_SHM && gSens.winSh2Ap.va != nullptr) {
            if (msg.shm_offset <= gSens.winSh2Ap.len &&
                msg.shm_len <= gSens.winSh2Ap.len - msg.shm_offset &&
                msg.shm_len >= XRING_SHUB_SHM_HDR_BYTES) {
                uint8_t *slot = gSens.winSh2Ap.va + msg.shm_offset;
                arm64CleanInvalPoC(slot, msg.shm_len);
                xring_shub_shm_hdr_t shdr = {};
                const uint8_t *spl = nullptr;
                size_t splen = 0u;
                if (xring_shub_shm_decode(slot, msg.shm_len, &shdr, &spl, &splen) == 0 &&
                    shdr.bf == 1u) {
                    (void)xring_adt_parse_ipc_stream(spl, splen, msg.header.cmd,
                                                     handleShubAdtPacket, nullptr);
                }
                /* Release SH2AP slot back to SHUB: clear bf=0 (0xAB54) + PoC clean-invalidate */
                uint16_t w0Free = static_cast<uint16_t>((XRING_SHUB_SHM_MAGIC & 0x7FFFu) << 1u);
                xring_shub_wr_u16_le(slot, w0Free);
                arm64CleanInvalPoC(slot, XRING_SHUB_SHM_HDR_BYTES);
            }
        }
        return;
    }

    logRxPayloadHex("shub vc_other_rx", vcId, msg);
}

static void drainShubRxMailboxes()
{
    if (gSens.winLpisIpc.va == nullptr) {
        return;
    }
    xring_pl320_io_t io = {};
    io.rd32     = winRd32Cb;
    io.wr32     = winWr32Cb;
    io.delay_us = adaptiveDelayUsCb;
    io.ctx      = &gSens.winLpisIpc;
    xring_pl320_vc_cfg_t vc42 = xring_shub_vc_cfg_default();
    xring_pl320_vc_cfg_t vc40 = xring_shub_vc_cfg_data();
    uint8_t frame[XRING_IPC_MAX_PKT_BYTES];
    xring_ipc_rx_msg_t msg;

    unsigned burst = 0u;
    unsigned longWaitIters = 0u;
    while (burst < 32u) {
        bool any = false;
        if (xring_pl320_rx_poll(&io, &vc42, frame) == 1) {
            any = true;
            int frc = xring_ipc_rx_feed_frame(&gSens.rxReasm42, frame, &msg);
            if (frc == 1) {
                dispatchShubIpcRxMsg(XRING_SHUB_IPC_VC_DEFAULT, msg);
            } else if (frc < 0) {
                kprintf("[XRING_SENSORS] shub rx_reasm err vc=0x42 rc=%d hdr=%02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x\n",
                        frc,
                        frame[0], frame[1], frame[2], frame[3], frame[4], frame[5], frame[6], frame[7],
                        frame[8], frame[9], frame[10], frame[11], frame[12], frame[13], frame[14], frame[15]);
            }
        }
        if (xring_pl320_rx_poll(&io, &vc40, frame) == 1) {
            any = true;
            int frc = xring_ipc_rx_feed_frame(&gSens.rxReasm40, frame, &msg);
            if (frc == 1) {
                dispatchShubIpcRxMsg(XRING_SHUB_IPC_VC_DATA, msg);
            } else if (frc < 0) {
                kprintf("[XRING_SENSORS] shub rx_reasm err vc=0x40 rc=%d hdr=%02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x\n",
                        frc,
                        frame[0], frame[1], frame[2], frame[3], frame[4], frame[5], frame[6], frame[7],
                        frame[8], frame[9], frame[10], frame[11], frame[12], frame[13], frame[14], frame[15]);
            }
        }
        if (any) {
            burst++;
            continue;
        }
        /* Fix #2: while mid-IPC_LONG_PKT (e.g. 5-frag 212 B getSensorInfo reply), micro-poll 50 us
         * up to 20 ms (400 iters) instead of sleeping 20 ms per fragment! */
        if ((gSens.rxReasm40.in_long != 0u || gSens.rxReasm42.in_long != 0u) &&
            longWaitIters < 400u) {
            IODelay(50u);
            longWaitIters++;
            continue;
        }
        break;
    }
}

static void shubWorkerThread(void *, wait_result_t)
{
    kprintf("[XRING_SENSORS] shub worker started\n");

    /* Wait up to 5 s for all 3/3 ViolinHidInput Motion roles (accel/gyro/orient) to match IOHIDEventDriver */
    if (&violin_motion_hid_stage != nullptr) {
        uint32_t waitedMs = 0u;
        while (!gSens.stopping &&
               __atomic_load_n(&violin_knob_sensors_shub, __ATOMIC_ACQUIRE) != 0u &&
               __atomic_load_n(&violin_motion_hid_stage, __ATOMIC_ACQUIRE) < 5u &&
               waitedMs < 5000u) {
            IOSleep(20u);
            waitedMs += 20u;
        }
        kprintf("[XRING_SENSORS] shub motion_hid_stage=%u (waited=%ums)\n",
                __atomic_load_n(&violin_motion_hid_stage, __ATOMIC_ACQUIRE), waitedMs);
    }

    uint32_t waitTicks = 0u;

    while (!gSens.stopping && __atomic_load_n(&violin_knob_sensors_shub, __ATOMIC_ACQUIRE) != 0u) {
        uint32_t mode = __atomic_load_n(&violin_knob_sensors_shub, __ATOMIC_ACQUIRE);
        bool allowReset = (mode >= 2u) || gSens.allowLpReset;

        switch (gSens.shubStage) {
            case XRING_SHUB_STATE_OFF:
            case XRING_SHUB_STATE_NS_PROBED: {
                if (!gSens.hwProbed) {
                    probeLiveNsControlPlane();
                }
                if (gSens.pl320Id != XRING_PL320_PERIPHID || !ensureShubWindowsMapped(allowReset)) {
                    kprintf("[XRING_SENSORS] shub NS probe/map failed (pl320=0x%08x) -> Stage1 fallback\n",
                            gSens.pl320Id);
                    setShubStage(XRING_SHUB_STATE_STAGE1_FALLBACK);
                    break;
                }
                xring_ipc_rx_reasm_init(&gSens.rxReasm40);
                xring_ipc_rx_reasm_init(&gSens.rxReasm42);
                gSens.shubBootEndSeen    = false;
                gSens.shubAdtConnected   = false;
                gSens.shubSubscribed     = false;
                lockSens();
                gSens.shubScreenPaused   = false;
                gSens.lastHidPubNs       = 0ULL;
                unlockSens();
                gSens.shubOssFallback    = false;
                gSens.accelIdDiscovered  = false;
                gSens.orientIdDiscovered = false;
                gSens.gyroIdDiscovered   = false;
                gSens.shubLogDumped      = false;
                gSens.shubRspErrSeen     = false;
                gSens.shubDiscoveryStepDone  = false;
                gSens.shubDiscoveryStep      = 0u;
                gSens.shubDiscoveryStepTicks = 0u;
                gSens.shubAccelId        = XRING_XRS_ID_ACCEL_DEFAULT;
                gSens.shubOrientId       = XRING_XRS_ID_DEVICE_ORIENT_DEFAULT;
                gSens.shubGyroId         = 0u;
                gSens.shubAccelWakeup    = 0u;
                gSens.shubOrientWakeup   = 1u;
                gSens.shubGyroWakeup     = 0u;
                gSens.shubAccelSamples   = 0u;
                gSens.lastShubDevOrient  = -1;
                waitTicks                = 0u;

                /* Ensure XR_REGL_UNSEC sensor rails (LLDO3/MLDO4/HLDO6) are ON before SHUB boot */
                (void)ensureSensorPmicRailsEnabled();

                /* Check if SHUB is already up (0xE1508080 bit 29 double-read) before triggering boot */
                xring_pl320_io_t actrlPre = {};
                actrlPre.rd32     = winRd32Cb;
                actrlPre.wr32     = winWr32Cb;
                actrlPre.delay_us = adaptiveDelayUsCb;
                actrlPre.ctx      = &gSens.winActrl;
                uint32_t preStat  = 0u;
                if (xring_shub_check_sys_status_ready(&actrlPre, &preStat)) {
                    lockSens();
                    gSens.shubStatus = preStat;
                    unlockSens();
                    __atomic_store_n(&xring_sensors_shub_status, preStat, __ATOMIC_RELEASE);
                    kprintf("[XRING_SENSORS] shub already READY (sys_stat=0x%x) -> discovery\n", preStat);
                    setShubStage(XRING_SHUB_STATE_ADT_CONNECTING);
                    break;
                }

                if (!stageO81aDtsAndZeroLogPtr()) {
                    setShubStage(XRING_SHUB_STATE_STAGE1_FALLBACK);
                    break;
                }
                setShubStage(XRING_SHUB_STATE_DTS_STAGED);

                /* Step 0 (PROTOCOL.md §2.2 & §5): VC 0x42 TimeSync + A17 Boot Probe (TAG 0x17 CMD 0x05) */
                xring_pl320_vc_cfg_t vc42 = xring_shub_vc_cfg_default();
                int rcTs = shubSendLpisMsg(vc42, &gSens.seqVc42,
                                           XRING_SH_TAG_TIME_SYNC, XRING_SH_CMD_TIME_UPDATE, nullptr, 0u);
                int rcProbe = -1;
                for (unsigned retry = 0u; retry < 10u; ++retry) {
                    rcProbe = shubSendLpisMsg(vc42, &gSens.seqVc42,
                                              XRING_SH_TAG_A17_BOOT_PROBE, XRING_SH_CMD_A17_BOOT_PROBE,
                                              nullptr, 0u);
                    if (rcProbe == 0) {
                        break;
                    }
                    IODelay(1500u);
                }
                kprintf("[XRING_SENSORS] shub boot_trigger ts_rc=%d a17_probe_rc=%d\n", rcTs, rcProbe);
                setShubStage(XRING_SHUB_STATE_WAIT_BOOT_END);
                break;
            }

            case XRING_SHUB_STATE_WAIT_BOOT_END: {
                drainShubRxMailboxes();
                xring_pl320_io_t actrlIo = {};
                actrlIo.rd32     = winRd32Cb;
                actrlIo.wr32     = winWr32Cb;
                actrlIo.delay_us = adaptiveDelayUsCb;
                actrlIo.ctx      = &gSens.winActrl;
                uint32_t rawStat = 0u;
                bool bit29Ready = xring_shub_check_sys_status_ready(&actrlIo, &rawStat);
                lockSens();
                gSens.shubStatus = rawStat;
                unlockSens();
                __atomic_store_n(&xring_sensors_shub_status, rawStat, __ATOMIC_RELEASE);

                if (bit29Ready) {
                    /* Reset sh_aoc_on BMRW register at 0xE15087C4 (PROTOCOL.md §2.2 & §5 Step 0) */
                    winWr32Cb(&gSens.winActrl, XRING_LPIS_ACTRL_SH_AOC_ON, XRING_SH_AOC_ON_BMRW_STEP1);
                    winWr32Cb(&gSens.winActrl, XRING_LPIS_ACTRL_SH_AOC_ON, XRING_SH_AOC_ON_BMRW_STEP2);
                    kprintf("[XRING_SENSORS] shub READY (sys_stat=0x%x boot_end=%u ticks=%u)\n",
                            rawStat, gSens.shubBootEndSeen ? 1u : 0u, waitTicks);
                    setShubStage(XRING_SHUB_STATE_ADT_CONNECTING);
                    waitTicks = 0u;
                    break;
                }

                /* At ~100 ms, also send OSS fallback SR_ON + SCREEN_ON + WKUP_SH_TEST for older slot b img */
                if (waitTicks == 5u && !gSens.shubOssFallback) {
                    gSens.shubOssFallback = true;
                    xring_pl320_vc_cfg_t vc42 = xring_shub_vc_cfg_default();
                    int rcSr  = shubSendLpisMsg(vc42, &gSens.seqVc42,
                                                XRING_SH_TAG_PM_AP_SR, XRING_SH_CMD_PM_AP_SR_ON, nullptr, 0u);
                    int rcScr = shubSendLpisMsg(vc42, &gSens.seqVc42,
                                                XRING_SH_TAG_PM_SCREEN_EVENT, XRING_SH_CMD_PM_SCREEN_ON, nullptr, 0u);
                    int rcWk  = shubSendLpisMsg(vc42, &gSens.seqVc42,
                                                XRING_SH_TAG_WKUP_SH_TEST, XRING_SH_CMD_WKUP_SH_TEST, nullptr, 0u);
                    kprintf("[XRING_SENSORS] shub oss_fallback sr=%d scr=%d wk=%d\n", rcSr, rcScr, rcWk);
                }

                waitTicks++;
                if (waitTicks >= 125u) { /* ~2.5 s timeout */
                    if (allowReset && !gSens.lpResetTried && gSens.winPeriIpc0.va != nullptr) {
                        gSens.lpResetTried = true;
                        xring_pl320_io_t periIo = {};
                        periIo.rd32     = winRd32Cb;
                        periIo.wr32     = winWr32Cb;
                        periIo.delay_us = adaptiveDelayUsCb;
                        periIo.ctx      = &gSens.winPeriIpc0;
                        xring_pl320_vc_cfg_t vc04 = xring_shub_vc_cfg_lpctrl();
                        int rcRst = xring_ipc_tx_send_msg(&periIo, &vc04, &gSens.seqVc04,
                                                          XRING_LP_TAG_SH_RST, XRING_LP_CMD_SH_RST,
                                                          nullptr, 0u, 50000u, 300000u);
                        kprintf("[XRING_SENSORS] shub LPCTRL CMD_LP_SH_RST rc=%d\n", rcRst);
                        waitTicks = 0u;
                        setShubStage(XRING_SHUB_STATE_NS_PROBED);
                    } else {
                        kprintf("[XRING_SENSORS] shub ready timeout (sys_stat=0x%x) -> Stage1 fallback\n",
                                rawStat);
                        setShubStage(XRING_SHUB_STATE_STAGE1_FALLBACK);
                    }
                }
                break;
            }

            case XRING_SHUB_STATE_ADT_CONNECTING: {
                /* Fix #2 (PROTOCOL.md §5 Step 1): Serial 1-at-a-time getSensorInfo discovery
                 * (type=1 ACCEL -> type=27 DEVICE_ORIENT -> type=4 GYRO, up to 500 ms each),
                 * matching Android HubManager::getSensorList + active multi-chunk LONG draining. */
                static const uint32_t kDiscoveryTypes[3] = {
                    XRING_ANDROID_SENSOR_TYPE_ACCEL,
                    XRING_ANDROID_SENSOR_TYPE_DEVICE_ORIENT,
                    XRING_ANDROID_SENSOR_TYPE_GYRO,
                };
                if (gSens.shubDiscoveryStep < 3u) {
                    if (gSens.shubDiscoveryStepTicks == 0u) {
                        gSens.shubDiscoveryStepDone = false;
                        uint32_t qType = kDiscoveryTypes[gSens.shubDiscoveryStep];
                        int rcQ = shubSendGetSensorInfo(qType);
                        kprintf("[XRING_SENSORS] shub discovery[%u] tx type=%u rc=%d\n",
                                static_cast<unsigned>(gSens.shubDiscoveryStep), qType, rcQ);
                        /* Live Android gets 5-frame reply in ~1 ms: drain immediately after short settle */
                        drainShubRxMailboxes();
                        if (!gSens.shubDiscoveryStepDone && rcQ == 0) {
                            IODelay(1000u);
                            drainShubRxMailboxes();
                        }
                    } else {
                        drainShubRxMailboxes();
                    }
                    gSens.shubDiscoveryStepTicks++;
                    if (gSens.shubDiscoveryStepDone || gSens.shubDiscoveryStepTicks >= 25u) { /* 500 ms max per query */
                        gSens.shubDiscoveryStep++;
                        gSens.shubDiscoveryStepTicks = 0u;
                        gSens.shubDiscoveryStepDone  = false;
                    }
                }
                if (gSens.shubDiscoveryStep >= 3u) {
                    kprintf("[XRING_SENSORS] shub ids acc=%u(d=%u,w=%u) orient=%u(d=%u,w=%u) gyro=%u(d=%u,w=%u)\n",
                            gSens.shubAccelId, gSens.accelIdDiscovered ? 1u : 0u, static_cast<unsigned>(gSens.shubAccelWakeup),
                            gSens.shubOrientId, gSens.orientIdDiscovered ? 1u : 0u, static_cast<unsigned>(gSens.shubOrientWakeup),
                            gSens.shubGyroId, gSens.gyroIdDiscovered ? 1u : 0u, static_cast<unsigned>(gSens.shubGyroWakeup));
                    if (!gSens.accelIdDiscovered && !gSens.orientIdDiscovered && !gSens.gyroIdDiscovered) {
                        dumpShubLogRingTailOnce("discovery_timeout");
                    }
                    setShubStage(XRING_SHUB_STATE_SUBSCRIBING);
                    waitTicks = 0u;
                }
                break;
            }

            case XRING_SHUB_STATE_SUBSCRIBING: {
                /* Steps 2 & 3 (PROTOCOL.md §5): ENABLE bmi3xy_acc @ 50Hz (w=0) + device_orient @ 15Hz (w=1!) (+ gyro) */
                int rcAcc = shubSendSensorRequest(gSens.shubAccelId, XRING_XRS_ACT_ENABLE,
                                                  gSens.shubAccelWakeup, XRING_XRS_PERIOD_50HZ_NS);
                int rcOri = shubSendSensorRequest(gSens.shubOrientId, XRING_XRS_ACT_ENABLE,
                                                  gSens.shubOrientWakeup, XRING_XRS_PERIOD_15HZ_NS);
                int rcGyr = 0;
                if (gSens.shubGyroId != 0u) {
                    rcGyr = shubSendSensorRequest(gSens.shubGyroId, XRING_XRS_ACT_ENABLE,
                                                  gSens.shubGyroWakeup, XRING_XRS_PERIOD_50HZ_NS);
                }
                kprintf("[XRING_SENSORS] shub ENABLE acc(%u,w=%u)=%d orient(%u,w=%u)=%d gyro(%u,w=%u)=%d\n",
                        gSens.shubAccelId, static_cast<unsigned>(gSens.shubAccelWakeup), rcAcc,
                        gSens.shubOrientId, static_cast<unsigned>(gSens.shubOrientWakeup), rcOri,
                        gSens.shubGyroId, static_cast<unsigned>(gSens.shubGyroWakeup), rcGyr);
                IODelay(2000u);
                drainShubRxMailboxes();
                gSens.shubSubscribed = (rcAcc == 0 || rcOri == 0);
                setShubStage(XRING_SHUB_STATE_STREAMING);
                break;
            }

            case XRING_SHUB_STATE_STREAMING: {
                const bool dispOn = (__atomic_load_n(&violin_backlight_power_state, __ATOMIC_ACQUIRE) != 0u);
                uint32_t pollMs = XRING_SHUB_POLL_ACTIVE_MS;
                xring_shub_pwr_action_t pwrAct =
                    xring_shub_eval_screen_power(true, gSens.shubScreenPaused, dispOn, &pollMs);

                if (pwrAct == XRING_SHUB_PWR_ACT_PAUSE) {
                    /* Screen OFF / auto-lock: suppress HID immediately (0 Hz), disable SHUB sensors,
                     * notify SHUB PM_SCREEN_OFF, drain residual RX once, then sleep 250 ms with 0 MMIO. */
                    lockSens();
                    gSens.shubScreenPaused = true;
                    gSens.lastHidPubNs     = 0ULL;
                    unlockSens();
                    syncMotionHidActiveState();
                    if (gSens.shubSubscribed) {
                        (void)shubSendSensorRequest(gSens.shubAccelId, XRING_XRS_ACT_DISABLE, gSens.shubAccelWakeup, 0LL);
                        (void)shubSendSensorRequest(gSens.shubOrientId, XRING_XRS_ACT_DISABLE, gSens.shubOrientWakeup, 0LL);
                        if (gSens.shubGyroId != 0u) {
                            (void)shubSendSensorRequest(gSens.shubGyroId, XRING_XRS_ACT_DISABLE, gSens.shubGyroWakeup, 0LL);
                        }
                        gSens.shubSubscribed = false;
                    }
                    xring_pl320_vc_cfg_t vc42 = xring_shub_vc_cfg_default();
                    (void)shubSendLpisMsg(vc42, &gSens.seqVc42,
                                          XRING_SH_TAG_PM_SCREEN_EVENT, XRING_SH_CMD_PM_SCREEN_OFF, nullptr, 0u);
                    IODelay(2000u);
                    drainShubRxMailboxes();
                    kprintf("[XRING_SENSORS] shub screen_off -> paused (0 Hz HID, bl.pwr=0)\n");
                    IOSleep(pollMs);
                    continue;
                }

                if (gSens.shubScreenPaused && !dispOn) {
                    IOSleep(pollMs);
                    continue;
                }

                if (pwrAct == XRING_SHUB_PWR_ACT_RESUME) {
                    /* Screen wake (bl.pwr 0->1): notify PM_SCREEN_ON, re-enable SHUB sensors, emit fresh pose <=250 ms */
                    xring_pl320_vc_cfg_t vc42 = xring_shub_vc_cfg_default();
                    (void)shubSendLpisMsg(vc42, &gSens.seqVc42,
                                          XRING_SH_TAG_PM_SCREEN_EVENT, XRING_SH_CMD_PM_SCREEN_ON, nullptr, 0u);
                    int rcAcc = shubSendSensorRequest(gSens.shubAccelId, XRING_XRS_ACT_ENABLE,
                                                      gSens.shubAccelWakeup, XRING_XRS_PERIOD_50HZ_NS);
                    int rcOri = shubSendSensorRequest(gSens.shubOrientId, XRING_XRS_ACT_ENABLE,
                                                      gSens.shubOrientWakeup, XRING_XRS_PERIOD_15HZ_NS);
                    int rcGyr = 0;
                    if (gSens.shubGyroId != 0u) {
                        rcGyr = shubSendSensorRequest(gSens.shubGyroId, XRING_XRS_ACT_ENABLE,
                                                      gSens.shubGyroWakeup, XRING_XRS_PERIOD_50HZ_NS);
                    }
                    lockSens();
                    gSens.shubScreenPaused = false;
                    gSens.lastHidPubNs     = 0ULL;
                    gSens.lastEmittedCm    = 0xFFu;
                    unlockSens();
                    gSens.shubSubscribed = (rcAcc == 0 || rcOri == 0);
                    IODelay(2000u);
                    drainShubRxMailboxes();
                    syncMotionHidActiveState();
                    kprintf("[XRING_SENSORS] shub screen_on -> resumed (acc=%d orient=%d gyro=%d)\n",
                            rcAcc, rcOri, rcGyr);
                    IOSleep(pollMs);
                    continue;
                }

                drainShubRxMailboxes();
                if (gSens.shubRspErrSeen && !gSens.shubLogDumped) {
                    dumpShubLogRingTailOnce("rsp_err");
                }
                break;
            }

            case XRING_SHUB_STATE_FAULT_RECOVERY:
            case XRING_SHUB_STATE_STAGE1_FALLBACK:
            default: {
                IOSleep(250u);
                continue;
            }
        }
        IOSleep(20u);
    }

    /* Clean shutdown (PROTOCOL.md §5 Step 5): DISABLE active sensors cleanly with matching wakeup_type */
    if (!gSens.stopping && gSens.shubSubscribed) {
        (void)shubSendSensorRequest(gSens.shubAccelId, XRING_XRS_ACT_DISABLE, gSens.shubAccelWakeup, 0LL);
        (void)shubSendSensorRequest(gSens.shubOrientId, XRING_XRS_ACT_DISABLE, gSens.shubOrientWakeup, 0LL);
        if (gSens.shubGyroId != 0u) {
            (void)shubSendSensorRequest(gSens.shubGyroId, XRING_XRS_ACT_DISABLE, gSens.shubGyroWakeup, 0LL);
        }
        gSens.shubSubscribed = false;
    }
    lockSens();
    gSens.shubScreenPaused = false;
    gSens.lastHidPubNs     = 0ULL;
    unlockSens();
    setShubStage(XRING_SHUB_STATE_OFF);
    __atomic_store_n(&gSens.workerRunning, 0u, __ATOMIC_RELEASE);
    syncMotionHidActiveState();
    kprintf("[XRING_SENSORS] shub worker exited\n");
}

static void startShubWorkerIfNeeded()
{
    if (gSens.isQemu || gSens.stopping) {
        return;
    }
    if (__atomic_load_n(&violin_knob_sensors_shub, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    if (__atomic_exchange_n(&gSens.workerRunning, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return; /* Already running */
    }
    setShubStage(XRING_SHUB_STATE_NS_PROBED);
    thread_t thr = THREAD_NULL;
    if (kernel_thread_start(shubWorkerThread, nullptr, &thr) == KERN_SUCCESS) {
        thread_deallocate(thr);
    } else {
        __atomic_store_n(&gSens.workerRunning, 0u, __ATOMIC_RELEASE);
        setShubStage(XRING_SHUB_STATE_STAGE1_FALLBACK);
        kprintf("[XRING_SENSORS] FAIL: kernel_thread_start(shubWorkerThread)\n");
    }
}

static inline void ensureBootInited()
{
    if (__atomic_load_n(&gSens.bootInited, __ATOMIC_ACQUIRE) == 0u) {
        (void)xring_sensors_boot_init();
    }
}

static void syncMotionHidActiveState()
{
    if (violin_hid_set_motion_active == nullptr) {
        return;
    }
    uint32_t en     = __atomic_load_n(&violin_knob_sensors_enable, __ATOMIC_ACQUIRE);
    uint32_t shub   = __atomic_load_n(&violin_knob_sensors_shub, __ATOMIC_ACQUIRE);
    bool     dispOn = (__atomic_load_n(&violin_backlight_power_state, __ATOMIC_ACQUIRE) != 0u);
    lockSens();
    bool hasSample = gSens.hasMotionSample;
    bool stopping  = gSens.stopping;
    bool paused    = gSens.shubScreenPaused;
    unlockSens();
    bool wantActive = !stopping && dispOn && !paused &&
                      xring_motion_knobs_want_active(en, shub, hasSample);
    violin_hid_set_motion_active(wantActive);
}

static void publishMotionToHidBridge(int32_t axMg, int32_t ayMg, int32_t azMg,
                                     int32_t gxDdps, int32_t gyDdps, int32_t gzDdps,
                                     int32_t tiltX, int32_t tiltY, int32_t tiltZ,
                                     uint32_t cmOrient)
{
    lockSens();
    gSens.hasMotionSample = true;
    unlockSens();
    syncMotionHidActiveState();

    uint64_t ts = monotonicNowNs();
    uint8_t rptAcc[XRING_HID_ACCEL_REPORT_BYTES];
    uint8_t rptGyr[XRING_HID_GYRO_REPORT_BYTES];
    uint8_t rptOri[XRING_HID_ORIENT_REPORT_BYTES];
    if (xring_sensor_encode_accel_report(rptAcc, sizeof(rptAcc), axMg, ayMg, azMg) == sizeof(rptAcc)) {
        dispatchHidReport(XRING_HID_RPT_ID_ACCEL, rptAcc, sizeof(rptAcc), ts);
    }
    if (xring_sensor_encode_gyro_report(rptGyr, sizeof(rptGyr), gxDdps, gyDdps, gzDdps) == sizeof(rptGyr)) {
        dispatchHidReport(XRING_HID_RPT_ID_GYRO, rptGyr, sizeof(rptGyr), ts);
    }
    if (xring_sensor_encode_orient_report(rptOri, sizeof(rptOri),
                                          static_cast<int16_t>(tiltX),
                                          static_cast<int16_t>(tiltY),
                                          static_cast<int16_t>(tiltZ)) == sizeof(rptOri)) {
        dispatchHidReport(XRING_HID_RPT_ID_ORIENT, rptOri, sizeof(rptOri), ts);
    }
    if (violin_hid_publish_motion_cm != nullptr) {
        violin_hid_publish_motion_cm(axMg, ayMg, azMg,
                                     gxDdps, gyDdps, gzDdps,
                                     tiltX, tiltY, tiltZ, cmOrient);
    } else if (violin_hid_publish_motion != nullptr) {
        violin_hid_publish_motion(axMg, ayMg, azMg,
                                  gxDdps, gyDdps, gzDdps,
                                  tiltX, tiltY, tiltZ);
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
    int imuRc = xring_imu_hid_core_selftest();
    if (imuRc != 0) {
        if (passed > 0u) passed--;
        rc = imuRc;
    }

    /* Run pure-C Stage 2 SHUB transport/DTS/ADT/f32 selftest using heap scratch (0 static __bss) */
    xring_shub_selftest_mock_t *mock =
        reinterpret_cast<xring_shub_selftest_mock_t *>(IOMalloc(sizeof(xring_shub_selftest_mock_t)));
    xring_ipc_rx_reasm_t *reasm =
        reinterpret_cast<xring_ipc_rx_reasm_t *>(IOMalloc(sizeof(xring_ipc_rx_reasm_t)));
    int shubRc = -1;
    if (mock != nullptr && reasm != nullptr) {
        shubRc = xring_shub_core_selftest_with_scratch(mock, reasm);
    }
    if (mock != nullptr) IOFree(mock, sizeof(xring_shub_selftest_mock_t));
    if (reasm != nullptr) IOFree(reasm, sizeof(xring_ipc_rx_reasm_t));
    if (shubRc != 0) {
        if (passed > 0u) passed--;
        rc = shubRc;
    }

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

    uint32_t bootShub = 0u;
    bool hasBootShub = (PE_parse_boot_argn("xring-sensors-shub", &bootShub, sizeof(bootShub)) != 0);

    uint32_t disableShub = 0u;
    bool hasDisableShub = (PE_parse_boot_argn("shub-disable", &disableShub, sizeof(disableShub)) != 0);

    uint32_t imuOrientArg = XRING_O81A_DEFAULT_PLANAR_ROT;
    (void)PE_parse_boot_argn("imu-orient", &imuOrientArg, sizeof(imuOrientArg));

    uint32_t lpResetArg = 0u;
    (void)PE_parse_boot_argn("shub-lp-reset", &lpResetArg, sizeof(lpResetArg));

    const bool isQemu = (qemuArg != 0u);
    const uint32_t initShub = xring_sensors_resolve_boot_shub(
        isQemu, hasDisableShub, disableShub, hasBootShub, bootShub);

    lockSens();
    if (gSens.initialized) {
        unlockSens();
        return 0;
    }
    xring_orientation_fsm_init(&gSens.orientFsm, 5u);
    xring_als_init(&gSens.alsState);
    xring_sensors_knob_arb_init(&gSens.knobArb, initShub);
    gSens.dockState        = XRING_PEN_DOCK_UNDOCKED;
    gSens.isQemu           = isQemu;
    gSens.stopping         = false;
    gSens.shubScreenPaused = false;
    gSens.lastHidPubNs     = 0ULL;
    gSens.allowLpReset     = (lpResetArg != 0u);
    gSens.planarRot        = static_cast<uint8_t>(imuOrientArg & 7u);
    gSens.initialized      = true;
    unlockSens();
    __atomic_store_n(&gSens.bootInited, 1u, __ATOMIC_RELEASE);

    if (hasBootEnable) {
        __atomic_store_n(&violin_knob_sensors_enable, 1u, __ATOMIC_RELEASE);
    }
    if (hasBootAb) {
        __atomic_store_n(&violin_knob_sensors_autobrightness, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&violin_knob_sensors_shub, initShub, __ATOMIC_RELEASE);

    uint32_t passed = 0u;
    int stRc = xring_sensors_selftest(&passed);
    kprintf("[XRING_SENSORS] init qemu=%u en=%u ab=%u shub=%u selftest=%s(%u/%u) rot=%u\n",
            gSens.isQemu ? 1u : 0u,
            __atomic_load_n(&violin_knob_sensors_enable, __ATOMIC_RELAXED),
            __atomic_load_n(&violin_knob_sensors_autobrightness, __ATOMIC_RELAXED),
            __atomic_load_n(&violin_knob_sensors_shub, __ATOMIC_RELAXED),
            (stRc == 0) ? "PASS" : "FAIL", passed, XRING_SENSORS_SELFTEST_COUNT,
            static_cast<unsigned>(gSens.planarRot));

    if (!gSens.isQemu && __atomic_load_n(&violin_knob_sensors_enable, __ATOMIC_ACQUIRE) != 0u) {
        probeLiveNsControlPlane();
    }
    if (!gSens.isQemu && __atomic_load_n(&violin_knob_sensors_shub, __ATOMIC_ACQUIRE) != 0u) {
        startShubWorkerIfNeeded();
    }

    __atomic_store_n(&xring_sensors_ready, 1u, __ATOMIC_RELEASE);
    return stRc;
}

extern "C" int xring_sensors_apply_runtime_knob(void)
{
    ensureBootInited();
    uint32_t en   = __atomic_load_n(&violin_knob_sensors_enable, __ATOMIC_ACQUIRE);
    uint32_t ab   = __atomic_load_n(&violin_knob_sensors_autobrightness, __ATOMIC_ACQUIRE);
    uint32_t ori  = __atomic_load_n(&violin_knob_sensors_orient, __ATOMIC_ACQUIRE);
    uint32_t shub = __atomic_load_n(&violin_knob_sensors_shub, __ATOMIC_ACQUIRE);

    if (en != 0u && !gSens.isQemu && !gSens.hwProbed && !gSens.stopping) {
        probeLiveNsControlPlane();
    }

    xring_sensors_knob_plan_t plan = {};
    bool ovrAfter = false;
    uint8_t rotVal = XRING_O81A_DEFAULT_PLANAR_ROT;
    lockSens();
    xring_sensors_knob_arb_step(&gSens.knobArb, shub, ori, gSens.stopping, &plan);
    if (plan.clear_lp_reset_tried) {
        gSens.lpResetTried = false;
    }
    ovrAfter = gSens.knobArb.manual_override;
    rotVal   = gSens.planarRot;
    unlockSens();

    if (plan.start_shub_worker && !gSens.isQemu) {
        startShubWorkerIfNeeded();
    }
    if (plan.apply_orient_preset) {
        (void)xring_sensors_set_orient(plan.orient_preset);
        lockSens();
        ovrAfter = gSens.knobArb.manual_override;
        unlockSens();
    }
    syncMotionHidActiveState();
    kprintf("[XRING_SENSORS] knob_apply en=%u ab=%u orient=%u shub=%u qemu=%u probed=%u stg=%u rot=%u ovr=%u\n",
            en, ab, ori, shub, gSens.isQemu ? 1u : 0u, gSens.hwProbed ? 1u : 0u,
            __atomic_load_n(&xring_sensors_shub_stage, __ATOMIC_RELAXED),
            static_cast<unsigned>(rotVal),
            ovrAfter ? 1u : 0u);
    return 0;
}

extern "C" void xring_sensors_prepare_reboot(void)
{
    ensureBootInited();
    lockSens();
    gSens.stopping = true;
    unlockSens();
    __atomic_store_n(&violin_knob_sensors_shub, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_knob_sensors_autobrightness, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_knob_sensors_enable, 0u, __ATOMIC_RELEASE);
    if (violin_hid_set_motion_active != nullptr) {
        violin_hid_set_motion_active(false);
    }
    for (unsigned i = 0u; i < 20u && __atomic_load_n(&gSens.workerRunning, __ATOMIC_ACQUIRE) != 0u; ++i) {
        IOSleep(10u);
    }
}

extern "C" void xring_sensors_register_hid_sink(xring_sensors_hid_sink_fn fn, void *ctx)
{
    lockSens();
    gSens.hidSink = fn;
    gSens.hidCtx  = ctx;
    unlockSens();
}

/* Raw BMI323 sensor-frame injection (for raw sensor testing — applies O81A [02 04 05] once). */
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
    gSens.lastAxMg   = devA[0];
    gSens.lastAyMg   = devA[1];
    gSens.lastAzMg   = devA[2];
    gSens.lastGxDdps = devG[0];
    gSens.lastGyDdps = devG[1];
    gSens.lastGzDdps = devG[2];
    gSens.lastTiltX  = tiltX;
    gSens.lastTiltY  = tiltY;
    gSens.lastTiltZ  = tiltZ;
    unlockSens();

    __atomic_store_n(&xring_sensors_orient, static_cast<uint32_t>(orient), __ATOMIC_RELEASE);
    __atomic_add_fetch(&xring_sensors_imu_reports, 1u, __ATOMIC_RELAXED);

    publishMotionToHidBridge(devA[0], devA[1], devA[2],
                             devG[0], devG[1], devG[2],
                             tiltX, tiltY, tiltZ,
                             static_cast<uint32_t>(orient));
    return 0;
}

/* Stage 2 SHUB-processed device-frame accel/gyro feed:
 *   - SHUB firmware ALREADY applied [02 04 05] (NO double remap!).
 *   - Converts Android device-frame -> Apple CoreMotion HID frame (negate + planarRot).
 *   - Drives hysteresis + dwell FSM -> ViolinHidInput 0xFF0C/0x64..0x6A CMUsage bridge. */
extern "C" int xring_sensors_feed_shub_accel_gyro_mg(int32_t and_ax_mg, int32_t and_ay_mg, int32_t and_az_mg,
                                                     int32_t and_gx_ddps, int32_t and_gy_ddps, int32_t and_gz_ddps)
{
    ensureBootInited();
    const bool dispOn = (__atomic_load_n(&violin_backlight_power_state, __ATOMIC_ACQUIRE) != 0u);
    lockSens();
    bool overrideActive = gSens.knobArb.manual_override;
    bool screenPaused   = gSens.shubScreenPaused;
    uint8_t rot         = gSens.planarRot;
    unlockSens();

    if (overrideActive || screenPaused || !dispOn) {
        return 0; /* Preserve COM4 manual override and suppress HID reports while screen is OFF */
    }

    int32_t appAx = 0, appAy = 0, appAz = 0;
    int32_t appGx = 0, appGy = 0, appGz = 0;
    xring_shub_android_to_apple_accel_mg(and_ax_mg, and_ay_mg, and_az_mg, rot,
                                         &appAx, &appAy, &appAz);
    xring_shub_android_to_apple_gyro_ddps(and_gx_ddps, and_gy_ddps, and_gz_ddps, rot,
                                          &appGx, &appGy, &appGz);

    int16_t tiltX = 0, tiltY = 0, tiltZ = 0;
    xring_sensor_accel_to_tilt_ddeg(appAx, appAy, appAz, &tiltX, &tiltY, &tiltZ);

    const uint64_t nowNs = monotonicNowNs();

    lockSens();
    xring_sensor_orientation_t orient =
        xring_orientation_fsm_update(&gSens.orientFsm, appAx, appAy, appAz);
    gSens.lastAxMg   = appAx;
    gSens.lastAyMg   = appAy;
    gSens.lastAzMg   = appAz;
    gSens.lastGxDdps = appGx;
    gSens.lastGyDdps = appGy;
    gSens.lastGzDdps = appGz;
    gSens.lastTiltX  = tiltX;
    gSens.lastTiltY  = tiltY;
    gSens.lastTiltZ  = tiltZ;
    uint8_t prevCm   = gSens.lastEmittedCm;
    if (orient != XRING_ORIENT_UNKNOWN) {
        gSens.lastEmittedCm = static_cast<uint8_t>(orient);
    }
    const bool orientChanged = (orient != XRING_ORIENT_UNKNOWN && static_cast<uint8_t>(orient) != prevCm);
    const bool shouldPub = xring_shub_should_publish_hid(dispOn, orientChanged, nowNs, gSens.lastHidPubNs);
    if (shouldPub) {
        gSens.lastHidPubNs = nowNs;
    }
    unlockSens();

    uint32_t cmToEmit = (orient != XRING_ORIENT_UNKNOWN)
                            ? static_cast<uint32_t>(orient)
                            : static_cast<uint32_t>(XRING_CM_ORIENT_AMBIGUOUS);
    __atomic_store_n(&xring_sensors_orient, cmToEmit, __ATOMIC_RELEASE);

    if (orientChanged) {
        kprintf("[XRING_SENSORS] shub auto-orient -> cm=0x%x acc=(%d,%d,%d)\n",
                static_cast<unsigned>(xring_imu_cm_usage_from_orient(cmToEmit)),
                appAx, appAy, appAz);
    }

    if (shouldPub) {
        __atomic_add_fetch(&xring_sensors_imu_reports, 1u, __ATOMIC_RELAXED);
        publishMotionToHidBridge(appAx, appAy, appAz,
                                 appGx, appGy, appGz,
                                 tiltX, tiltY, tiltZ, cmToEmit);
    }
    return 0;
}

static void publishMotionSampleLockedAndHid(const xring_imu_motion_sample_t &s)
{
    lockSens();
    gSens.lastAxMg          = s.ax_mg;
    gSens.lastAyMg          = s.ay_mg;
    gSens.lastAzMg          = s.az_mg;
    gSens.lastGxDdps        = s.gx_ddps;
    gSens.lastGyDdps        = s.gy_ddps;
    gSens.lastGzDdps        = s.gz_ddps;
    gSens.lastTiltX         = static_cast<int16_t>(s.tilt_x_ddeg);
    gSens.lastTiltY         = static_cast<int16_t>(s.tilt_y_ddeg);
    gSens.lastTiltZ         = static_cast<int16_t>(s.tilt_z_ddeg);
    gSens.orientFsm.current = static_cast<xring_sensor_orientation_t>(s.cm_orient);
    gSens.lastEmittedCm     = s.cm_orient;
    xring_sensors_knob_arb_note_manual_orient(&gSens.knobArb, s.preset);
    unlockSens();

    __atomic_store_n(&violin_knob_sensors_orient, static_cast<uint32_t>(s.preset), __ATOMIC_RELEASE);
    __atomic_store_n(&xring_sensors_orient, static_cast<uint32_t>(s.cm_orient), __ATOMIC_RELEASE);
    __atomic_add_fetch(&xring_sensors_imu_reports, 1u, __ATOMIC_RELAXED);

    publishMotionToHidBridge(s.ax_mg, s.ay_mg, s.az_mg,
                             s.gx_ddps, s.gy_ddps, s.gz_ddps,
                             s.tilt_x_ddeg, s.tilt_y_ddeg, s.tilt_z_ddeg,
                             static_cast<uint32_t>(s.cm_orient));
}

extern "C" int xring_sensors_set_orient(uint32_t preset_0_3)
{
    ensureBootInited();
    xring_imu_motion_sample_t s = {};
    if (xring_imu_sample_from_preset(preset_0_3, &s) != 0) {
        return -1;
    }
    publishMotionSampleLockedAndHid(s);
    kprintf("[XRING_SENSORS] orient preset=%u cm=0x%x ax=%d ay=%d az=%d\n",
            preset_0_3,
            static_cast<unsigned>(xring_imu_cm_usage_from_orient(s.cm_orient)),
            s.ax_mg, s.ay_mg, s.az_mg);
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
        return rc;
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
    snap.shub_status    = __atomic_load_n(&xring_sensors_shub_status, __ATOMIC_RELAXED);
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
    snap.shub_mode      = __atomic_load_n(&violin_knob_sensors_shub, __ATOMIC_RELAXED);
    snap.shub_state     = static_cast<uint32_t>(gSens.shubStage);
    snap.shub_tx        = __atomic_load_n(&xring_sensors_shub_tx_pkts, __ATOMIC_RELAXED);
    snap.shub_rx        = __atomic_load_n(&xring_sensors_shub_rx_pkts, __ATOMIC_RELAXED);
    snap.pmic_rails     = gSens.pmicRailMask;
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

extern "C" uint32_t xring_sensors_get_shub_stage(void)
{
    return __atomic_load_n(&xring_sensors_shub_stage, __ATOMIC_ACQUIRE);
}
