// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringPmController.cpp — Wave 1A + Wave 1B Power Management Controller for XRING O1 (O81A / violin)
 *
 * Wave 1A (Read-Only by default when xring-cpu-prof=1, opt-out via xring-pm=0):
 *   - 22-channel tsensor@0xEB00A000..0xEB00A2FF read-only sampling (STRICTLY NEVER maps or
 *     accesses 0xEB008000..0xEB009FFF controller config space).
 *   - vote_mng_xctrlcpu@0xEB010000 & vote_mng_xctrlddr@0xC0003000 & LPIS_ACTRL@0xE1508000
 *     (+0x794 DDR Mbps, +0x7A0 auxiliary status) read-only panoramic snapshot.
 *   - Safe BL31 read-only SMC queries: 0xC3002400 (CPU profile), 0xC3002300 (GPU power),
 *     0xC3002301 (GPU profile), 0xC3000300 (shmem info). NEVER invokes shmem-dependent
 *     0xC3002401 / 0xC3002302 or secure-addr 0xC3000B00.
 *   - Multi-source thermal pressure fusion (22-ch Tsensor + dual-cell XringBattery temp) ->
 *     publishes safe AppleSMCSensorDispatcher ('mTPL' ONLY, NEVER 'mTLL', kIOPMOverTemp gated).
 *   - Exports kern.unixnu_cpufreq read-only sysctl text snapshot + compact [XRING_PM] telemetry.
 *
 * Wave 1B (Boot-arg gated dynamic closed-loop DVFS via xdvfs_dyn=1; turbo via xdvfs_dyn=2):
 *   - 16 ms closed-loop 4-cluster CPU + L3 + Mali G925 GPU + LPDDR5T dynamic DVFS +
 *     monotonic hysteresis thermal derating (replaces static high-frequency lock).
 *   - Uses XNU native recount_processor_usage (xring_cpu_idle_mach) for 10-core busy share.
 *   - Fenced Mode-2 Vote Manager writes ONLY:
 *       * xctrlcpu CH0 (DMD) for arb 0..4,6 and CH2 (MAX) for thermal cap/release
 *         (NEVER CH1 vbat_drop, NEVER arb 5/7/8).
 *       * xctrlddr M2_1 CH1 (KERNEL) MIN (836..9600) while keeping MAX=9600 (or thermal cap
 *         6400/4200; NEVER CH0 TEMPERATURE, NEVER CH5 DPU, NEVER CH1 DMD).
 *   - Post-Mali-power-on one-shot GPU CH0 DMD re-vote when xring_mali_ready transitions 0 -> 1.
 */

#include "XringCpuProfile.h"
#include "XringCpuProfileCore.h"
#include "PlanCDvfsPolicyV7Core.h"
#include "PlanCDvfsPolicyV8Core.h"
#include "PlanCDvfsPolicyV9Core.h"
#include "PlanCDvfsPolicyV91Core.h"
#include "PlanCDvfsPolicyV92Core.h"
#include "PlanCDvfsPolicyV93Core.h"
#include "PlanCDvfsPolicyV94Core.h"
#include "PlanCDvfsPolicyV95Core.h"
static_assert(VIOLIN_PLANC_DVFS_V95 == 1u, "PlanCDvfsPolicyV95Core.h must be active");
static_assert(VIOLIN_PLANC_DVFS_V94 == 1u, "PlanCDvfsPolicyV94Core.h must be active");
static_assert(VIOLIN_PLANC_DVFS_V93 == 1u, "PlanCDvfsPolicyV93Core.h must be active");
static_assert(VIOLIN_PLANC_DVFS_V92 == 1u, "PlanCDvfsPolicyV92Core.h must be active");
static_assert(VIOLIN_PLANC_DVFS_V91 == 1u, "PlanCDvfsPolicyV91Core.h must be active");
static_assert(VIOLIN_PLANC_DVFS_V9 == 1u, "PlanCDvfsPolicyV9Core.h must be active");
static_assert(VIOLIN_PLANC_DVFS_V8 == 1u, "PlanCDvfsPolicyV8Core.h must be active");
static_assert(VIOLIN_PLANC_DVFS_V7 == 1u, "PlanCDvfsPolicyV7Core.h must be active");
#include "XringPmBridgeCore.h"
#include "ComboDvfsV3Core.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
void kprintf(const char *fmt, ...);

/* Native XNU recount per-CPU idle counter hook (osfmk/kern/recount.c) */
extern uint64_t xring_cpu_idle_mach(int cpu);
extern int kernel_sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);

/* Existing kernel driver telemetry counters */
extern volatile uint32_t xring_mali_ready;
extern volatile uint32_t xring_mali_submits;
extern volatile uint64_t xring_mali_busy_us_total __attribute__((weak_import));
extern volatile uint32_t violin_knob_perf120_scroll_dvfs __attribute__((weak_import));
extern volatile uint32_t violin_knob_perf120_touch_kick __attribute__((weak_import));
extern volatile uint32_t violin_knob_perf120_sparse_idle __attribute__((weak_import));
extern volatile uint32_t violin_knob_perf120_deadline_boost __attribute__((weak_import));
extern volatile uint32_t violin_knob_perf120_v94_smooth __attribute__((weak_import));
extern volatile uint32_t violin_knob_perf120_v95_ddr __attribute__((weak_import));
extern volatile uint32_t violin_knob_perf120_bench_opp __attribute__((weak_import));
extern volatile uint32_t violin_perf120_gpu_wait_max_us __attribute__((weak_import));
extern volatile uint32_t violin_touch_ready __attribute__((weak_import));
extern uint64_t xring_mali_inflight_elapsed_us(void) __attribute__((weak_import));
extern volatile uint32_t violin_fastfb_frames;
extern volatile uint32_t violin_touch_seq;
extern volatile uint32_t violin_backlight_power_state;
extern volatile uint32_t xring_batt_ready;
extern volatile uint32_t xring_batt_soc;
extern volatile uint32_t xring_batt_mv;
extern volatile int32_t  xring_batt_ma;
extern volatile uint32_t xring_batt_charging;
extern volatile int32_t  xring_batt_temp_centi_c;
extern volatile uint32_t xring_batt_ext_conn;

/* Safe AppleSMCSensorDispatcher bridge (XringThermalSmc.cpp) */
extern int32_t xring_thermal_smc_start(
    uint32_t allowIopmWarn,
    uint32_t allowOvertemp,
    void (*refreshCb)(void));
extern void xring_thermal_smc_update_level(uint32_t level, uint64_t nowNs);
extern volatile int32_t  xring_thermal_smc_state;
extern volatile uint32_t xring_thermal_smc_iopm_val;

/* Legacy Stage-8E/9D exported globals (preserved 100% for zero regression) */
volatile uint32_t xring_cpu_prof_ready = 0u;
volatile uint32_t xring_cpu_prof_mask = 0u;
volatile uint32_t xring_cpu_freq_mhz[5] = { 0u, 0u, 0u, 0u, 0u };
volatile uint32_t xring_cpu_volt_mv[5] = { 0u, 0u, 0u, 0u, 0u };
volatile uint32_t xring_gpu_prof_a1 = 0u;
volatile uint32_t xring_gpu_prof_a2 = 0u;
volatile uint32_t xring_gpu_prof_a3 = 0u;
volatile uint32_t xring_gpu_prof_a4 = 0u;

/* New Wave 1 PM exported telemetry globals */
volatile uint32_t xring_pm_ready = 0u;
volatile uint32_t xring_pm_mode = XRING_PM_MODE_OFF;
volatile uint32_t xring_pm_thermal_level = XRING_THERMAL_LEVEL_NOMINAL;
volatile int32_t  xring_pm_soc_max_c = XRING_TSENS_TEMP_INVALID;
volatile uint32_t xring_pm_ddr_mbps = 0u;
volatile uint32_t xring_pm_gov_ticks = 0u;
volatile uint32_t xring_pm_gov_writes = 0u;
volatile uint32_t xring_pm_selftest_pass = 0u;
volatile uint32_t xring_pm_v3_selftest_ok = 0u;
volatile uint32_t xring_pm_v7_selftest_ok = 0u;
volatile uint32_t xring_pm_v7_gpu_busy_pm = 0u;
volatile uint32_t xring_pm_v8_selftest_ok = 0u;
volatile uint32_t xring_pm_v8_scroll_burst_active = 0u;
volatile uint64_t xring_pm_v8_scroll_burst_ticks = 0ULL;
volatile uint32_t xring_pm_v9_selftest_ok = 0u;
volatile uint64_t xring_pm_v9_touch_kicks = 0ULL;
volatile uint64_t xring_pm_v9_kick_slices = 0ULL;
volatile uint64_t xring_pm_v9_sparse_windows = 0ULL;
volatile uint64_t xring_pm_v9_deadline_boosts = 0ULL;
volatile uint64_t xring_pm_v9_burst_gated = 0ULL;
volatile uint32_t xring_pm_v9_last_wait_us = 0u;
volatile uint32_t xring_pm_v91_selftest_ok = 0u;
volatile uint64_t xring_pm_v91_hold_windows = 0ULL;
volatile uint64_t xring_pm_v91_escalations = 0ULL;
volatile uint64_t xring_pm_v91_mali_triggers = 0ULL;
volatile uint32_t xring_pm_v92_selftest_ok = 0u;
volatile uint64_t xring_pm_v92_therm_backoffs = 0ULL;
volatile uint64_t xring_pm_v92_sustain_caps = 0ULL;
volatile uint32_t xring_pm_v93_selftest_ok = 0u;
volatile uint64_t xring_pm_v93_sub_bursts = 0ULL;
volatile uint64_t xring_pm_v93_cpu_floor_wins = 0ULL;
volatile uint64_t xring_pm_v93_static_suppressed = 0ULL;
volatile uint32_t xring_pm_v94_selftest_ok = 0u;
volatile uint64_t xring_pm_v94_transient_spared = 0ULL;
volatile uint64_t xring_pm_v94_tail_wins = 0ULL;
volatile uint64_t xring_pm_v94_tier2_wins = 0ULL;
volatile uint32_t xring_pm_v95_selftest_ok = 0u;
volatile uint64_t xring_pm_v95_cpu_ddr_wins = 0ULL;
volatile uint64_t xring_pm_v95_gpu_ddr_wins = 0ULL;
volatile uint64_t xring_pm_v95_bench_wins = 0ULL;
volatile uint64_t xring_pm_v95_bench_trips = 0ULL;
volatile uint64_t xring_pm_v95_therm_yields = 0ULL;
volatile uint32_t xring_pm_v95_bench_active = 0u;

size_t xring_pm_snapshot_text(char *out, size_t cap);
size_t xring_pm_format_hb_line(char *out, size_t cap);
size_t xring_pm_format_diag_hb_line(char *out, size_t cap);
}

namespace {

static constexpr uint64_t kTouchBoostNs   = 250000000ULL; /* 250 ms */
static constexpr uint64_t kFrameBoostNs   = 120000000ULL; /* 120 ms */
static constexpr uint64_t kSmcMinPollNs   = 500000000ULL; /* 500 ms */
static constexpr uint32_t kThermCadence   = 32u;          /* ~512 ms at 16 ms tick */

static IOLock *gPmLock = nullptr;
static xring_pm_policy_cfg_t gPolicy;
static bool gIsQemu = false;
static bool gCpuProfLive = false;
static bool gGpuPostPwrVoted = false;

static IOMemoryDescriptor *gTsensMd = nullptr;
static IOMemoryMap *gTsensMap = nullptr;
static void *gTsensVa = nullptr;

static IOMemoryDescriptor *gLpisMd = nullptr;
static IOMemoryMap *gLpisMap = nullptr;
static void *gLpisVa = nullptr;

static IOMemoryDescriptor *gVoteCpuMd = nullptr;
static IOMemoryMap *gVoteCpuMap = nullptr;
static void *gVoteCpuVa = nullptr;

static IOMemoryDescriptor *gVoteDdrMd = nullptr;
static IOMemoryMap *gVoteDdrMap = nullptr;
static void *gVoteDdrVa = nullptr;

/* Virtual MMIO backing used ONLY in QEMU (violin_qemu=1) so Wave 1B exercises the real writer */
static uint32_t gQemuCpuMmio[0x400u];
static uint32_t gQemuDdrMmio[0x400u];

static xring_power_snapshot_t gSnapshot;
static xring_thermal_level_state_t gThermState;
static xring_dvfs_v2_state_t gDvfsState;
static xring_pm_vote_cache_t gVoteCache;
static volatile uint32_t gCpuResMask = 0u;

static uint32_t gTsensSampleSeq = 0u;
static uint64_t gLastSmcPollNs = 0ULL;

static bool gIdlePrimed = false;
static uint64_t gPrevTimeAbs = 0ULL;
static uint64_t gPrevIdleAbs[XRING_DVFS_CPU_COUNT] = {};
static uint32_t gPrevMaliSubmits = 0u;
static uint64_t gPrevMaliBusyUs = 0ULL;
static PlanCV8ScrollBurstState gScrollBurst;
static PlanCV9Cadence gV9Cadence;
static PlanCV91DeadlineHold gV91Hold;
static PlanCV92SustainState gV92Sustain;
static PlanCV93TransitionState gV93Trans;
static PlanCV94SmoothState gV94Smooth;
static PlanCV95DdrOptState gV95DdrOpt;
static bool gV9KickedEarly = false;
static uint64_t gV9WindowStartNs = 0ULL;
static inline bool v9KnobOn(volatile uint32_t *knob)
{
    return (knob == nullptr) || (__atomic_load_n(knob, __ATOMIC_ACQUIRE) != 0u);
}
static inline bool v95KnobDefaultOff(volatile uint32_t *knob)
{
    return (knob != nullptr) && (__atomic_load_n(knob, __ATOMIC_ACQUIRE) != 0u);
}
static uint32_t gPrevFastFbFrames = 0u;
static uint32_t gPrevTouchSeq = 0u;
static uint64_t gTouchBoostUntilNs = 0ULL;
static uint64_t gFrameBoostUntilNs = 0ULL;

static uint64_t nowMonotonicNs()
{
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

static uint32_t mmioRead32(void *ctx, uint32_t off)
{
    volatile uint32_t *base = reinterpret_cast<volatile uint32_t *>(ctx);
    uint32_t v = base[off >> 2];
    __asm__ volatile("dmb ld" ::: "memory");
    return v;
}

static void mmioWrite32(void *ctx, uint32_t off, uint32_t val)
{
    volatile uint32_t *base = reinterpret_cast<volatile uint32_t *>(ctx);
    __asm__ volatile("dmb st" ::: "memory");
    base[off >> 2] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static uint32_t tsensRoRead32(void *ctx, uint32_t ro_off)
{
    if (!ctx || !xring_tsens_ro_offset_is_safe(ro_off)) {
        return 0u;
    }
    return mmioRead32(ctx, ro_off);
}

static void qemuBufWrite32(void *ctx, uint32_t off, uint32_t val)
{
    uint32_t *buf = reinterpret_cast<uint32_t *>(ctx);
    if (buf && (off & 3u) == 0u && (off >> 2) < 0x400u) {
        buf[off >> 2] = val;
    }
}

static uint32_t qemuBufRead32(void *ctx, uint32_t off)
{
    const uint32_t *buf = reinterpret_cast<const uint32_t *>(ctx);
    if (buf && (off & 3u) == 0u && (off >> 2) < 0x400u) {
        return buf[off >> 2];
    }
    return 0u;
}

static void smcCallRaw(
    uint64_t fid,
    uint64_t arg1,
    uint64_t *r0,
    uint64_t *r1,
    uint64_t *r2,
    uint64_t *r3,
    uint64_t *r4,
    uint64_t *r5)
{
    register uint64_t x0 __asm__("x0") = fid;
    register uint64_t x1 __asm__("x1") = arg1;
    register uint64_t x2 __asm__("x2") = 0ULL;
    register uint64_t x3 __asm__("x3") = 0ULL;
    register uint64_t x4 __asm__("x4") = 0ULL;
    register uint64_t x5 __asm__("x5") = 0ULL;
    register uint64_t x6 __asm__("x6") = 0ULL;
    register uint64_t x7 __asm__("x7") = 0ULL;
    __asm__ volatile(
        "smc #0\n"
        : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
        :
        : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory"
    );
    if (r0) *r0 = x0;
    if (r1) *r1 = x1;
    if (r2) *r2 = x2;
    if (r3) *r3 = x3;
    if (r4) *r4 = x4;
    if (r5) *r5 = x5;
}

static void smcCallCpuProfile(void *, uint64_t fid, uint64_t arg1, xring_cpu_smc_res_t *out)
{
    smcCallRaw(fid, arg1, &out->a0, &out->a1, &out->a2, &out->a3, nullptr, nullptr);
}

typedef struct {
    bool     valid;
    uint32_t raw_a1;
    uint32_t raw_a2;
    uint32_t raw_a3;
    uint32_t raw_a4;
} xring_pm_gpu_prof_t;

static bool sampleGpuProfile(xring_pm_gpu_prof_t *out)
{
    uint64_t a0 = 1ULL, a1 = 0ULL, a2 = 0ULL, a3 = 0ULL, a4 = 0ULL, a5 = 0ULL;
    smcCallRaw(XRING_FID_BL31_GPU_PROFILE_GET, 0ULL, &a0, &a1, &a2, &a3, &a4, &a5);
    if (out) {
        out->valid = (a0 == 0ULL);
        out->raw_a1 = static_cast<uint32_t>(a1 & 0xFFFFFFFFULL);
        out->raw_a2 = static_cast<uint32_t>(a2 & 0xFFFFFFFFULL);
        out->raw_a3 = static_cast<uint32_t>(a3 & 0xFFFFFFFFULL);
        out->raw_a4 = static_cast<uint32_t>(a4 & 0xFFFFFFFFULL);
    }
    if (a0 != 0ULL) {
        return false;
    }
    xring_gpu_prof_a1 = static_cast<uint32_t>(a1 & 0xFFFFFFFFULL);
    xring_gpu_prof_a2 = static_cast<uint32_t>(a2 & 0xFFFFFFFFULL);
    xring_gpu_prof_a3 = static_cast<uint32_t>(a3 & 0xFFFFFFFFULL);
    xring_gpu_prof_a4 = static_cast<uint32_t>(a4 & 0xFFFFFFFFULL);
    return true;
}

static bool mapMmioRegion(
    uint64_t phys,
    uint32_t size,
    bool readOnly,
    IOMemoryDescriptor **outMd,
    IOMemoryMap **outMap,
    void **outVa)
{
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(phys),
        static_cast<IOByteCount>(size),
        readOnly ? kIODirectionIn : kIODirectionInOut);
    if (!md) {
        return false;
    }
    IOOptionBits opts = kIOMapAnywhere | kIOMapInhibitCache;
    if (readOnly) {
        opts |= kIOMapReadOnly;
    }
    IOMemoryMap *map = md->map(opts);
    if (!map || !map->getVirtualAddress()) {
        if (map) map->release();
        md->release();
        return false;
    }
    *outMd = md;
    *outMap = map;
    *outVa = reinterpret_cast<void *>(map->getVirtualAddress());
    return true;
}

static void sampleCpuBusyPm(uint32_t outBusy[XRING_DVFS_CPU_COUNT], bool *outValid)
{
    const uint64_t nowAbs = mach_absolute_time();
    uint64_t curIdle[XRING_DVFS_CPU_COUNT];
    for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) {
        curIdle[c] = xring_cpu_idle_mach(static_cast<int>(c));
        outBusy[c] = 0u;
    }

    if (!gIdlePrimed || nowAbs <= gPrevTimeAbs) {
        gPrevTimeAbs = nowAbs;
        for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) {
            gPrevIdleAbs[c] = curIdle[c];
        }
        gIdlePrimed = true;
        if (outValid) *outValid = false;
        return;
    }

    const uint64_t dt = nowAbs - gPrevTimeAbs;
    for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) {
        const uint64_t dIdle = (curIdle[c] >= gPrevIdleAbs[c])
            ? (curIdle[c] - gPrevIdleAbs[c])
            : dt;
        if (dIdle >= dt) {
            outBusy[c] = 0u;
        } else {
            uint64_t busy = ((dt - dIdle) * 1000ULL) / dt;
            if (busy > XRING_DVFS_BUSY_PM_MAX) {
                busy = XRING_DVFS_BUSY_PM_MAX;
            }
            outBusy[c] = static_cast<uint32_t>(busy);
        }
        gPrevIdleAbs[c] = curIdle[c];
    }
    gPrevTimeAbs = nowAbs;
    if (outValid) *outValid = true;
}

static void populateBatteryIntoSnapshot(xring_power_snapshot_t *snap, bool *outValid, int32_t *outTempCenti)
{
    const bool ready = (__atomic_load_n(&xring_batt_ready, __ATOMIC_ACQUIRE) != 0u);
    const int32_t tempC = __atomic_load_n(&xring_batt_temp_centi_c, __ATOMIC_ACQUIRE);
    if (ready) {
        snap->batt.valid = true;
        snap->batt.soc_pct = __atomic_load_n(&xring_batt_soc, __ATOMIC_RELAXED);
        snap->batt.voltage_mv = __atomic_load_n(&xring_batt_mv, __ATOMIC_RELAXED);
        snap->batt.current_ma = __atomic_load_n(&xring_batt_ma, __ATOMIC_RELAXED);
        snap->batt.is_charging = (__atomic_load_n(&xring_batt_charging, __ATOMIC_RELAXED) != 0u);
        snap->batt.external_connected = (__atomic_load_n(&xring_batt_ext_conn, __ATOMIC_RELAXED) != 0u);
        snap->batt.temp_centi_c = tempC;
    }
    if (outValid) {
        *outValid = ready && (tempC != XRING_THERMAL_NONE);
    }
    if (outTempCenti) {
        *outTempCenti = tempC;
    }
}

static void refreshSiliconSnapshot(uint64_t nowNs, bool updateThermal)
{
    xring_cpu_profile_snapshot_t cpuProf;
    const uint32_t cpuOk = xring_cpu_profile_sample_all(smcCallCpuProfile, nullptr, &cpuProf);
    xring_cpu_prof_mask = cpuProf.valid_mask;
    for (uint32_t i = 0u; i < XRING_CPU_CLUSTER_MAX; ++i) {
        xring_cpu_freq_mhz[i] = cpuProf.clusters[i].freq_mhz;
        xring_cpu_volt_mv[i] = cpuProf.clusters[i].logic_volt_mv;
    }

    xring_pm_gpu_prof_t gpuProf = {};
    const bool gpuOk = sampleGpuProfile(&gpuProf);

    xring_vote_xctrlcpu_snapshot_t vcpu;
    const bool vcpuOk = gVoteCpuVa && xring_vote_sample_xctrlcpu(mmioRead32, gVoteCpuVa, &vcpu);

    xring_vote_xctrlddr_snapshot_t vddr;
    const bool vddrOk = gVoteDdrVa &&
        xring_vote_sample_xctrlddr(mmioRead32, gVoteDdrVa, gLpisVa ? mmioRead32 : nullptr, gLpisVa, &vddr);

    uint32_t lpisDdrMbps = 0u;
    bool lpisDdrOk = false;
    if (vddrOk) {
        lpisDdrMbps = vddr.cur_ddr_mbps;
        lpisDdrOk = vddr.cur_ddr_valid;
    } else if (gLpisVa) {
        lpisDdrOk = xring_vote_read_lpis_ddr_mbps(mmioRead32, gLpisVa, &lpisDdrMbps);
    }

    xring_tsens_snapshot_t tsens;
    xring_tsens_snapshot_reset(&tsens);
    if (gTsensVa) {
        if (xring_tsens_sample_all(tsensRoRead32, gTsensVa, &tsens) > 0u) {
            gTsensSampleSeq++;
        }
    }

    bool battTempValid = false;
    int32_t battTempCenti = XRING_THERMAL_NONE;
    uint32_t thermLevel = XRING_THERMAL_LEVEL_NOMINAL;

    static const uint32_t kMinMhz[5] = { 334u, 418u, 691u, 1891u, 239u };
    static const uint32_t kMaxMhz[5] = { 1795u, 1891u, 3043u, 3398u, 1594u };

    IOLockLock(gPmLock);
    gSnapshot.version = XRING_POWER_SNAPSHOT_VERSION;
    gSnapshot.sequence++;
    gSnapshot.sample_ns = nowNs;
    gSnapshot.age_ns = 0ULL;
    gSnapshot.interval_ns = gPolicy.dyn_dvfs_enabled ? XRING_DVFS_WINDOW_NS : 1000000000ULL;
    gSnapshot.mode = gPolicy.mode_code;
    gSnapshot.turbo_enabled = gPolicy.turbo_enabled;
    gSnapshot.qemu_synthetic = false;

    for (uint32_t d = 0u; d < XRING_POWER_CPU_DOMAINS; ++d) {
        gSnapshot.domains[d].valid = (cpuProf.valid_mask & (1u << d)) != 0u;
        gSnapshot.domains[d].state_mhz = cpuProf.clusters[d].freq_mhz;
        gSnapshot.domains[d].logic_mv = static_cast<uint16_t>(cpuProf.clusters[d].logic_volt_mv);
        gSnapshot.domains[d].mem_mv = static_cast<uint16_t>(cpuProf.clusters[d].mem_volt_mv);
        gSnapshot.domains[d].min_mhz = kMinMhz[d];
        gSnapshot.domains[d].max_mhz = kMaxMhz[d];
        if (vcpuOk) {
            gSnapshot.domains[d].vote_dmd_mhz = vcpu.arb[d].ch_dmd[XRING_XCTRLCPU_CH_DVFS_DMD];
            gSnapshot.domains[d].vote_max_mhz = vcpu.arb[d].ch_max[XRING_XCTRLCPU_CH_THERM_MAX];
            gSnapshot.domains[d].arb_dmd_mhz = vcpu.arb[d].arb_dmd;
            gSnapshot.domains[d].arb_max_mhz = vcpu.arb[d].arb_max;
            gSnapshot.domains[d].residual_floor = vcpu.arb[d].has_residual_floor;
        }
        gSnapshot.domains[d].turbo_active = (d == 3u) && (cpuProf.clusters[3].freq_mhz >= 3500u);
    }

    if (vcpuOk) {
        __atomic_store_n(&gCpuResMask, vcpu.residual_arb_mask, __ATOMIC_RELEASE);
    }

    gSnapshot.gpu.valid = gpuOk || vcpuOk;
    if (vcpuOk) {
        gSnapshot.gpu.vote_dmd_mhz = vcpu.arb[XRING_VOTE_ARB_GPU].ch_dmd[XRING_XCTRLCPU_CH_DVFS_DMD];
        gSnapshot.gpu.arb_dmd_mhz = vcpu.arb[XRING_VOTE_ARB_GPU].arb_dmd;
        gSnapshot.gpu.cap_mhz = vcpu.arb[XRING_VOTE_ARB_GPU].arb_max;
    }
    gSnapshot.gpu.state_mhz = xring_pm_resolve_gpu_cur_mhz(
        gpuOk ? gpuProf.raw_a1 : 0u,
        gpuOk ? gpuProf.raw_a2 : 0u,
        gpuOk ? gpuProf.raw_a3 : 0u,
        gSnapshot.gpu.arb_dmd_mhz);

    gSnapshot.ddr.valid = lpisDdrOk || vddrOk;
    gSnapshot.ddr.cur_mbps = lpisDdrMbps;
    if (vddrOk) {
        gSnapshot.ddr.vote_min_mbps = vddr.ch_min[XRING_DDR_CH_KERNEL];
        gSnapshot.ddr.vote_max_mbps = vddr.ch_max[XRING_DDR_CH_KERNEL];
        gSnapshot.ddr.arb_min_mbps = vddr.arb_min;
        gSnapshot.ddr.arb_max_mbps = vddr.arb_max;
        gSnapshot.ddr.residual_floor = vddr.has_residual_floor;
    }

    gSnapshot.tsens.valid_mask = tsens.valid_mask;
    gSnapshot.tsens.soc_max_c = tsens.soc_max_c;
    gSnapshot.tsens.soc_min_c = tsens.soc_min_c;
    gSnapshot.tsens.cpu_max_c = tsens.cpu_max_c;
    gSnapshot.tsens.gpu_max_c = tsens.gpu_max_c;
    gSnapshot.tsens.media_max_c = tsens.media_max_c;
    gSnapshot.tsens.npu_max_c = tsens.npu_max_c;
    gSnapshot.tsens.peri_c = tsens.peri_c;
    gSnapshot.tsens.mmsg_mismatch = tsens.mmsg_mismatch;

    populateBatteryIntoSnapshot(&gSnapshot, &battTempValid, &battTempCenti);

    if (updateThermal) {
        xring_thermal_input_t tin;
        xring_thermal_input_from_tsens(&tsens, gTsensSampleSeq, battTempValid, battTempCenti, nowNs, &tin);
        thermLevel = xring_thermal_level_step(&gThermState, &tin);
        gSnapshot.thermal_level = thermLevel;
    } else {
        thermLevel = gSnapshot.thermal_level;
    }
    gSnapshot.iopm_warning = __atomic_load_n(&xring_thermal_smc_iopm_val, __ATOMIC_ACQUIRE);
    IOLockUnlock(gPmLock);

    __atomic_store_n(&xring_pm_thermal_level, thermLevel, __ATOMIC_RELEASE);
    __atomic_store_n(&xring_pm_soc_max_c, tsens.soc_max_c, __ATOMIC_RELEASE);
    __atomic_store_n(&xring_pm_ddr_mbps, lpisDdrMbps, __ATOMIC_RELEASE);
    if (cpuOk > 0u) {
        gCpuProfLive = true;
        xring_cpu_prof_ready = 1u;
    }
    if (updateThermal) {
        xring_thermal_smc_update_level(thermLevel, nowNs);
    }
}

static void pmSmcRefreshCallback(void)
{
    const uint64_t nowNs = nowMonotonicNs();
    if (nowNs >= gLastSmcPollNs && (nowNs - gLastSmcPollNs) < kSmcMinPollNs) {
        return;
    }
    gLastSmcPollNs = nowNs;
    if (!gIsQemu && gPmLock) {
        refreshSiliconSnapshot(nowNs, true);
    }
}

static void applyLegacyStaticDvfsFenced(uint32_t mode)
{
    if (!gVoteCpuVa || !gVoteDdrVa) {
        return;
    }
    const uint32_t tgtC0 = 1795u;
    const uint32_t tgtC1 = 1891u;
    const uint32_t tgtC2 = (mode >= 2u) ? 3043u : 2813u;
    const uint32_t tgtC3 = (mode >= 2u) ? 3398u : 3149u;
    const uint32_t tgtL3 = 1594u;
    const uint32_t tgtGpu = (mode >= 4u) ? 1200u : ((mode >= 3u) ? 1075u : ((mode >= 2u) ? 960u : 806u));
    const uint32_t tgtDdr = (mode >= 3u) ? 9600u : ((mode >= 2u) ? 8533u : 0u);

    if (mode >= 3u) {
        (void)xring_vote_fenced_write32(mmioWrite32, gVoteCpuVa, XRING_VOTE_CTRL_XCTRLCPU,
                                        XRING_VOTE_ARB_CPU0, XRING_XCTRLCPU_CH_DVFS_DMD, XRING_VOTE_M2_DMD,
                                        tgtC0, 0u, nullptr, nullptr);
        (void)xring_vote_fenced_write32(mmioWrite32, gVoteCpuVa, XRING_VOTE_CTRL_XCTRLCPU,
                                        XRING_VOTE_ARB_L3, XRING_XCTRLCPU_CH_DVFS_DMD, XRING_VOTE_M2_DMD,
                                        tgtL3, 0u, nullptr, nullptr);
    }
    (void)xring_vote_fenced_write32(mmioWrite32, gVoteCpuVa, XRING_VOTE_CTRL_XCTRLCPU,
                                    XRING_VOTE_ARB_CPU1, XRING_XCTRLCPU_CH_DVFS_DMD, XRING_VOTE_M2_DMD,
                                    tgtC1, 0u, nullptr, nullptr);
    (void)xring_vote_fenced_write32(mmioWrite32, gVoteCpuVa, XRING_VOTE_CTRL_XCTRLCPU,
                                    XRING_VOTE_ARB_CPU2, XRING_XCTRLCPU_CH_DVFS_DMD, XRING_VOTE_M2_DMD,
                                    tgtC2, 0u, nullptr, nullptr);
    (void)xring_vote_fenced_write32(mmioWrite32, gVoteCpuVa, XRING_VOTE_CTRL_XCTRLCPU,
                                    XRING_VOTE_ARB_CPU3, XRING_XCTRLCPU_CH_DVFS_DMD, XRING_VOTE_M2_DMD,
                                    tgtC3, 0u, nullptr, nullptr);
    (void)xring_vote_fenced_write32(mmioWrite32, gVoteCpuVa, XRING_VOTE_CTRL_XCTRLCPU,
                                    XRING_VOTE_ARB_GPU, XRING_XCTRLCPU_CH_DVFS_DMD, XRING_VOTE_M2_DMD,
                                    tgtGpu, 0u, nullptr, nullptr);

    /* Red line: DDR MAX stays 9600, ONLY CH1 MIN tuned (NEVER CH1 DMD / CH0 / CH5) */
    if (tgtDdr >= XRING_DDR_MIN_OPP_MBPS) {
        (void)xring_vote_fenced_write32(mmioWrite32, gVoteDdrVa, XRING_VOTE_CTRL_XCTRLDDR_M2_1,
                                        0u, XRING_DDR_CH_KERNEL, XRING_VOTE_M2_MAX,
                                        XRING_DDR_MAX_OPP_MBPS, XRING_DDR_MAX_OPP_MBPS, nullptr, nullptr);
        (void)xring_vote_fenced_write32(mmioWrite32, gVoteDdrVa, XRING_VOTE_CTRL_XCTRLDDR_M2_1,
                                        0u, XRING_DDR_CH_KERNEL, XRING_VOTE_M2_MIN,
                                        tgtDdr, XRING_DDR_MAX_OPP_MBPS, nullptr, nullptr);
    }

    IODelay(5000);
    refreshSiliconSnapshot(nowMonotonicNs(), true);
    kprintf("[XRING_DVFS] LEGACY_STATIC mode=%u mhz=(%u,%u,%u,%u,%u) gpu=%u ddr=%u\n",
            mode, xring_cpu_freq_mhz[0], xring_cpu_freq_mhz[1], xring_cpu_freq_mhz[2],
            xring_cpu_freq_mhz[3], xring_cpu_freq_mhz[4], tgtGpu, xring_pm_ddr_mbps);
}

static void xringPmGovernorThread(void *, wait_result_t)
{
    uint32_t tick = 0u;
    kprintf("[XRING_PM_GOV] started (mode=%u turbo=%u qemu=%u window=%ums)\n",
            gPolicy.mode_code, gPolicy.turbo_enabled ? 1u : 0u,
            gIsQemu ? 1u : 0u, XRING_DVFS_WINDOW_MS);

    for (;;) {
        {
            /* perf-120hz v2: touch sentinel (4 x 4 ms slices only while screen-on, touch-ready, NOT boosted) */
            const uint64_t sentNowNs = nowMonotonicNs();
            const bool sentDisp = !gIsQemu &&
                                  (__atomic_load_n(&violin_backlight_power_state, __ATOMIC_ACQUIRE) != 0u);
            const bool sentTouchReady = (&violin_touch_ready != nullptr) &&
                                        (__atomic_load_n(&violin_touch_ready, __ATOMIC_ACQUIRE) != 0u);
            const bool sentArmed = planc_v9_sentinel_armed(v9KnobOn(&violin_knob_perf120_touch_kick),
                                                           sentDisp, sentTouchReady,
                                                           sentNowNs < gTouchBoostUntilNs);
            const uint32_t sentSlices = planc_v9_sentinel_slices(sentArmed);
            const uint32_t sentSliceMs = planc_v9_sentinel_slice_ms(sentArmed);
            gV9KickedEarly = false;
            for (uint32_t s = 0u; s < sentSlices; ++s) {
                IOSleep(sentSliceMs);
                if (sentArmed && (s + 1u) < sentSlices &&
                    __atomic_load_n(&violin_touch_seq, __ATOMIC_ACQUIRE) != gPrevTouchSeq) {
                    gV9KickedEarly = true;
                    __atomic_add_fetch(&xring_pm_v9_touch_kicks, 1ULL, __ATOMIC_RELAXED);
                    __atomic_add_fetch(&xring_pm_v9_kick_slices, static_cast<uint64_t>(s + 1u), __ATOMIC_RELAXED);
                    break;
                }
            }
        }
        const uint64_t nowNs = nowMonotonicNs();
        const uint64_t v9ElapsedUs = (gV9WindowStartNs != 0ULL && nowNs > gV9WindowStartNs)
            ? ((nowNs - gV9WindowStartNs) / 1000ULL) : 16000ULL;
        gV9WindowStartNs = nowNs;

        uint32_t cpuBusy[XRING_DVFS_CPU_COUNT];
        bool busyValid = false;
        sampleCpuBusyPm(cpuBusy, &busyValid);

        const uint32_t curSubmits = __atomic_load_n(&xring_mali_submits, __ATOMIC_RELAXED);
        const uint32_t curFrames = __atomic_load_n(&violin_fastfb_frames, __ATOMIC_RELAXED);
        const uint32_t curTouch = __atomic_load_n(&violin_touch_seq, __ATOMIC_RELAXED);
        const uint32_t subDelta = curSubmits - gPrevMaliSubmits;
        const uint32_t frmDelta = curFrames - gPrevFastFbFrames;
        const bool touchEvent = (curTouch != gPrevTouchSeq);
        gPrevMaliSubmits = curSubmits;
        gPrevFastFbFrames = curFrames;
        gPrevTouchSeq = curTouch;

        const bool dispOn = gIsQemu ? true : (__atomic_load_n(&violin_backlight_power_state, __ATOMIC_ACQUIRE) != 0u);
        const bool v9DlOn = v9KnobOn(&violin_knob_perf120_deadline_boost);
        const bool v94On  = v9KnobOn(&violin_knob_perf120_v94_smooth);
        PlanCV92ThermalState v92Therm;
        {
            const int32_t preSoc = __atomic_load_n(&xring_pm_soc_max_c, __ATOMIC_ACQUIRE);
            const uint32_t preTh = __atomic_load_n(&xring_pm_thermal_level, __ATOMIC_ACQUIRE);
            const bool preBatRdy = !gIsQemu && (__atomic_load_n(&xring_batt_ready, __ATOMIC_ACQUIRE) != 0u);
            const int32_t preBatCc = preBatRdy ? __atomic_load_n(&xring_batt_temp_centi_c, __ATOMIC_ACQUIRE) : 0;
            v92Therm.therm_level = preTh;
            v92Therm.soc_valid = (preSoc != XRING_TSENS_TEMP_INVALID);
            v92Therm.soc_temp_c = v92Therm.soc_valid ? preSoc : 30;
            v92Therm.batt_valid = preBatRdy;
            v92Therm.batt_temp_cc = preBatCc;
        }
        bool v94SparedPre = false;
        const PlanCV92ThermalState v92ThermPreEff = planc_v94_effective_v92_thermal(
            &v92Therm, gV92Sustain.sustained_windows, v94On, &v94SparedPre);
        if (!dispOn || planc_v94_thermal_backoff_active(&v92Therm, gV92Sustain.sustained_windows, v94On)) {
            gTouchBoostUntilNs = 0ULL;
            if (!dispOn) {
                gFrameBoostUntilNs = 0ULL;
            }
        } else {
            if (touchEvent) {
                (void)kTouchBoostNs;
                const bool sdOn = (&violin_knob_perf120_scroll_dvfs == nullptr) ||
                                  (__atomic_load_n(&violin_knob_perf120_scroll_dvfs, __ATOMIC_ACQUIRE) != 0u);
                const uint64_t tbNs = planc_v94_touch_boost_duration_ns(
                    sdOn, v9DlOn, &v92Therm, gV92Sustain.sustained_windows, v94On);
                gTouchBoostUntilNs = (tbNs > 0ULL) ? (nowNs + tbNs) : 0ULL;
            }
        }
        const bool touchBoost = dispOn && (nowNs < gTouchBoostUntilNs);
        uint64_t busyUsDelta = 0ULL;
        if (&xring_mali_busy_us_total != nullptr) {
            const uint64_t curBusyUs = __atomic_load_n(&xring_mali_busy_us_total, __ATOMIC_RELAXED);
            busyUsDelta = (curBusyUs >= gPrevMaliBusyUs) ? (curBusyUs - gPrevMaliBusyUs) : 0ULL;
            gPrevMaliBusyUs = curBusyUs;
        }
        const uint64_t inflightUs = (&xring_mali_inflight_elapsed_us != nullptr)
            ? xring_mali_inflight_elapsed_us() : 0ULL;
        /* perf-120hz v2.4 / PM v9.3: GPU deadline + Mali submit-burst + transition hold */
        const uint32_t v9WaitUs = (&violin_perf120_gpu_wait_max_us != nullptr)
            ? violin_v2_consume_wait_max(&violin_perf120_gpu_wait_max_us) : 0u;
        __atomic_store_n(&xring_pm_v9_last_wait_us, v9WaitUs, __ATOMIC_RELAXED);
        const uint32_t v91WaitLvl = violin_v2_deadline_level(v9WaitUs);
        const uint32_t v91MaliLvl = planc_v91_mali_level(busyUsDelta, inflightUs);
        const uint32_t v91RawDl = (dispOn && v9DlOn)
            ? planc_v91_effective_deadline_level(v9WaitUs, busyUsDelta, inflightUs) : 0u;
        const uint32_t v93RawDl = planc_v93_augment_raw_level(
            &gV93Trans, v91RawDl, subDelta, frmDelta, busyUsDelta, inflightUs,
            dispOn, v9DlOn, touchBoost);
        const bool v93MaliContrib = (v91MaliLvl > 0u && v91MaliLvl >= v91WaitLvl) || (v93RawDl > v91RawDl);
        const uint32_t v9DlLevel = planc_v93_hold_step(
            &gV91Hold, &gV92Sustain, &gV93Trans, v93RawDl, v93MaliContrib,
            dispOn, v9DlOn, touchBoost, &v92ThermPreEff);
        const uint32_t v9Last4 = planc_v9_cadence_push(&gV9Cadence, frmDelta);
        const bool v9Dense = planc_v9_cadence_dense(frmDelta, v9Last4, touchBoost, v9DlLevel);
        const bool v9SparseOn = v9KnobOn(&violin_knob_perf120_sparse_idle);
        const bool v9Relief = planc_v9_sparse_relief(v9SparseOn, dispOn, v9Dense, busyUsDelta, inflightUs);
        if (v9Relief) {
            __atomic_add_fetch(&xring_pm_v9_sparse_windows, 1ULL, __ATOMIC_RELAXED);
        }
        if (dispOn && planc_v9_arm_frame_boost(frmDelta, v9Relief)) {
            gFrameBoostUntilNs = nowNs + kFrameBoostNs;
        }
        const bool frameBoost = dispOn && (nowNs < gFrameBoostUntilNs);
        const uint32_t gpuBusy = planc_gpu_busy_pm_v9(
            subDelta, frmDelta, frameBoost, busyUsDelta, inflightUs,
            planc_v9_window_us(gV9KickedEarly, v9ElapsedUs), v9Relief);
        __atomic_store_n(&xring_pm_v7_gpu_busy_pm, gpuBusy, __ATOMIC_RELAXED);

        /* Periodic thermal / sensor refresh (~512 ms) */
        if ((tick % kThermCadence) == 0u && !gIsQemu) {
            refreshSiliconSnapshot(nowNs, true);
        }

        const int32_t socMaxC = __atomic_load_n(&xring_pm_soc_max_c, __ATOMIC_ACQUIRE);
        const uint32_t thermLvl = __atomic_load_n(&xring_pm_thermal_level, __ATOMIC_ACQUIRE);

        xring_dvfs_input_t in;
        for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) {
            in.cpu_busy_pm[c] = cpuBusy[c];
        }
        in.gpu_busy_pm = gpuBusy;
        in.touch_boost_active = touchBoost;
        in.frame_boost_active = frameBoost;
        in.thermal_valid = (socMaxC != XRING_TSENS_TEMP_INVALID);
        in.over_temp = (thermLvl >= XRING_THERMAL_LEVEL_TRAPPING);
        in.soc_temp_c = in.thermal_valid ? socMaxC : 30;

        bool forceGpuRevote = false;
        if (!gGpuPostPwrVoted && __atomic_load_n(&xring_mali_ready, __ATOMIC_ACQUIRE) == 1u) {
            gGpuPostPwrVoted = true;
            forceGpuRevote = true;
        }

        xring_dvfs_decision_t dec;
        if (combo_dvfs_v3_step(&gDvfsState, &in, dispOn, &dec)) {
            const bool scrollDvfsEn = (&violin_knob_perf120_scroll_dvfs == nullptr) ||
                                      (__atomic_load_n(&violin_knob_perf120_scroll_dvfs, __ATOMIC_ACQUIRE) != 0u);
            const bool v93StaticSupp = planc_v93_suppress_static_scroll_burst(&gV93Trans, frmDelta, touchBoost);
            const uint32_t v9BurstFrm = v93StaticSupp ? 0u : planc_v9_burst_frm_input(frmDelta, v9Dense, v9SparseOn);
            if (v9BurstFrm != frmDelta) {
                __atomic_add_fetch(&xring_pm_v9_burst_gated, 1ULL, __ATOMIC_RELAXED);
            }
            v92Therm.therm_level = thermLvl;
            v92Therm.soc_valid = in.thermal_valid;
            v92Therm.soc_temp_c = in.soc_temp_c;
            v92Therm.batt_valid = !gIsQemu && (__atomic_load_n(&xring_batt_ready, __ATOMIC_ACQUIRE) != 0u);
            v92Therm.batt_temp_cc = v92Therm.batt_valid ? __atomic_load_n(&xring_batt_temp_centi_c, __ATOMIC_ACQUIRE) : 0;
            bool v94SparedPost = false;
            const PlanCV92ThermalState v92ThermEff = planc_v94_effective_v92_thermal(
                &v92Therm, gV92Sustain.sustained_windows, v94On, &v94SparedPost);
            const bool v92ThermBo = planc_v94_thermal_backoff_active(
                &v92Therm, gV92Sustain.sustained_windows, v94On);
            const bool scrollBurst = planc_v8_scroll_burst_step(
                &gScrollBurst, v9BurstFrm, subDelta, touchBoost, !dispOn, scrollDvfsEn && !v92ThermBo);
            __atomic_store_n(&xring_pm_v8_scroll_burst_active, scrollBurst ? 1u : 0u, __ATOMIC_RELAXED);
            __atomic_store_n(&xring_pm_v8_scroll_burst_ticks, gScrollBurst.active_ticks, __ATOMIC_RELAXED);
            (void)planc_v8_apply_scroll_floors(&gDvfsState, &dec, scrollBurst, !dispOn);
            {
                const uint32_t gpuBeforeDl = dec.gpu_mhz;
                const uint32_t ddrBeforeDl = dec.ddr_min_mbps;
                (void)planc_v93_apply_hold_floors(
                    &gV91Hold, &gV92Sustain, &gV93Trans, &gDvfsState, &dec, !dispOn, v9DlOn, &v92ThermEff);
                const uint32_t cpuPPeak = (dec.cluster_busy_pm[3] > dec.cluster_busy_pm[2])
                    ? dec.cluster_busy_pm[3] : dec.cluster_busy_pm[2];
                (void)planc_v94_tail_step(
                    &gV94Smooth, &gV92Sustain, dispOn, v9DlOn, v94On, touchBoost,
                    v9DlLevel, subDelta, frmDelta, cpuPPeak, &v92Therm, v94SparedPre || v94SparedPost);
                (void)planc_v94_apply_floors(
                    &gV94Smooth, &gV92Sustain, &gDvfsState, &dec, !dispOn, v9DlOn, v94On, &v92Therm);
                const bool v95DdrOn = v9KnobOn(&violin_knob_perf120_v95_ddr);
                const bool benchOppOn = v95KnobDefaultOff(&violin_knob_perf120_bench_opp);
                (void)planc_v95_step_and_apply(
                    &gV95DdrOpt, &gV92Sustain, &gDvfsState, &in, &dec,
                    !dispOn, touchBoost, frmDelta, v94On, v95DdrOn, benchOppOn, &v92Therm);
                if (dec.gpu_mhz > gpuBeforeDl || dec.ddr_min_mbps > ddrBeforeDl) {
                    __atomic_add_fetch(&xring_pm_v9_deadline_boosts, 1ULL, __ATOMIC_RELAXED);
                }
                __atomic_store_n(&xring_pm_v91_hold_windows, gV91Hold.hold_active_windows, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v91_escalations, gV91Hold.escalations, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v91_mali_triggers, gV91Hold.mali_triggers, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v92_therm_backoffs, gV92Sustain.therm_backoffs, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v92_sustain_caps, gV92Sustain.sustain_caps, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v93_sub_bursts, gV93Trans.sub_burst_triggers, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v93_cpu_floor_wins, gV93Trans.cpu_floor_windows, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v93_static_suppressed, gV93Trans.static_scroll_suppressed, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v94_transient_spared, gV94Smooth.transient_soc_spared, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v94_tail_wins, gV94Smooth.tail_boost_windows, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v94_tier2_wins, gV94Smooth.tier2_windows, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v95_cpu_ddr_wins, gV95DdrOpt.cpu_ddr_boost_windows, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v95_gpu_ddr_wins, gV95DdrOpt.gpu_ddr_boost_windows, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v95_bench_wins, gV95DdrOpt.bench_opp_windows, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v95_bench_trips, gV95DdrOpt.bench_therm_trips, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v95_therm_yields, gV95DdrOpt.therm_yield_windows, __ATOMIC_RELAXED);
                __atomic_store_n(&xring_pm_v95_bench_active, gV95DdrOpt.bench_active_now, __ATOMIC_RELAXED);
            }
            xring_pm_vote_apply_result_t ar;
            bool ok = false;
            if (gIsQemu) {
                ok = xring_pm_apply_dvfs_decision(
                    qemuBufWrite32, gQemuCpuMmio,
                    qemuBufWrite32, gQemuDdrMmio,
                    &dec, forceGpuRevote, &gVoteCache, &ar);
            } else {
                ok = xring_pm_apply_dvfs_decision(
                    gVoteCpuVa ? mmioWrite32 : nullptr, gVoteCpuVa,
                    gVoteDdrVa ? mmioWrite32 : nullptr, gVoteDdrVa,
                    &dec, forceGpuRevote, &gVoteCache, &ar);
            }
            if (ok) {
                const uint32_t totalW = ar.cpu_writes + ar.therm_cap_writes + ar.ddr_writes;
                if (totalW > 0u) {
                    __atomic_add_fetch(&xring_pm_gov_writes, totalW, __ATOMIC_RELAXED);
                }
            }

            IOLockLock(gPmLock);
            gSnapshot.sequence++;
            gSnapshot.sample_ns = nowNs;
            gSnapshot.age_ns = 0ULL;
            gSnapshot.interval_ns = XRING_DVFS_WINDOW_NS;
            gSnapshot.busy_valid = busyValid;
            gSnapshot.touch_boost = touchBoost;
            gSnapshot.frame_floor = frameBoost;
            gSnapshot.thermal_cap_pct = dec.thermal_cap_pct;
            gSnapshot.iopm_warning = __atomic_load_n(&xring_thermal_smc_iopm_val, __ATOMIC_ACQUIRE);

            for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) {
                gSnapshot.cpu_busy_pm[c] = cpuBusy[c];
            }
            for (uint32_t d = 0u; d < XRING_DVFS_CLUSTER_COUNT; ++d) {
                gSnapshot.domains[d].busy_pm = dec.cluster_busy_pm[d];
                gSnapshot.domains[d].vote_dmd_mhz = dec.cpu_mhz[d];
                if (gIsQemu) {
                    gSnapshot.domains[d].state_mhz = dec.cpu_mhz[d];
                    gSnapshot.domains[d].arb_dmd_mhz = dec.cpu_mhz[d];
                    gSnapshot.domains[d].turbo_active = (d == 3u) && dec.turbo_active;
                }
            }
            gSnapshot.domains[4].vote_dmd_mhz = dec.l3_mhz;
            gSnapshot.gpu.busy_pm = gpuBusy;
            gSnapshot.gpu.vote_dmd_mhz = dec.gpu_mhz;
            gSnapshot.ddr.vote_min_mbps = dec.ddr_min_mbps;
            gSnapshot.ddr.vote_max_mbps = dec.ddr_max_mbps;
            if (gIsQemu) {
                const uint32_t rbMin = xring_vote_m2_decode_ch_word(qemuBufRead32(gQemuDdrMmio, 0x2B4u));
                const uint32_t rbMax = xring_vote_m2_decode_ch_word(qemuBufRead32(gQemuDdrMmio, 0x2B0u));
                gSnapshot.domains[4].state_mhz = dec.l3_mhz;
                gSnapshot.domains[4].arb_dmd_mhz = dec.l3_mhz;
                gSnapshot.gpu.state_mhz = dec.gpu_mhz;
                gSnapshot.gpu.arb_dmd_mhz = dec.gpu_mhz;
                gSnapshot.ddr.cur_mbps = rbMin;
                gSnapshot.ddr.vote_min_mbps = rbMin;
                gSnapshot.ddr.vote_max_mbps = rbMax;
                gSnapshot.ddr.arb_min_mbps = rbMin;
                gSnapshot.ddr.arb_max_mbps = rbMax;
                __atomic_store_n(&xring_pm_ddr_mbps, rbMin, __ATOMIC_RELEASE);
                bool bv = false;
                int32_t bt = XRING_THERMAL_NONE;
                populateBatteryIntoSnapshot(&gSnapshot, &bv, &bt);
            }
            IOLockUnlock(gPmLock);
        }

        tick++;
        __atomic_store_n(&xring_pm_gov_ticks, tick, __ATOMIC_RELEASE);
    }
}

} // namespace

extern "C" size_t xring_pm_snapshot_text(char *out, size_t cap)
{
    if (!out || cap == 0u) {
        return 0u;
    }
    xring_power_snapshot_t localSnap;
    if (gPmLock) {
        IOLockLock(gPmLock);
        localSnap = gSnapshot;
        IOLockUnlock(gPmLock);
    } else {
        xring_power_snapshot_reset(&localSnap);
    }
    const uint64_t nowNs = nowMonotonicNs();
    if (localSnap.sample_ns > 0ULL && nowNs >= localSnap.sample_ns) {
        localSnap.age_ns = nowNs - localSnap.sample_ns;
    }
    return xring_power_snapshot_format(&localSnap, out, cap);
}

extern "C" size_t xring_pm_format_hb_line(char *out, size_t cap)
{
    if (!out || cap == 0u) {
        return 0u;
    }
    xring_power_snapshot_t localSnap;
    if (gPmLock) {
        IOLockLock(gPmLock);
        localSnap = gSnapshot;
        IOLockUnlock(gPmLock);
    } else {
        xring_power_snapshot_reset(&localSnap);
    }
    const uint32_t smcOk = (__atomic_load_n(&xring_thermal_smc_state, __ATOMIC_ACQUIRE) == 1) ? 1u : 0u;
    const uint32_t stOk = __atomic_load_n(&xring_pm_selftest_pass, __ATOMIC_ACQUIRE);
    const uint32_t ticks = __atomic_load_n(&xring_pm_gov_ticks, __ATOMIC_ACQUIRE);
    return xring_pm_format_telemetry_line(&localSnap, smcOk, stOk, ticks, out, cap);
}

extern "C" size_t xring_pm_format_diag_hb_line(char *out, size_t cap)
{
    if (!out || cap == 0u) {
        return 0u;
    }
    xring_power_snapshot_t localSnap;
    if (gPmLock) {
        IOLockLock(gPmLock);
        localSnap = gSnapshot;
        IOLockUnlock(gPmLock);
    } else {
        xring_power_snapshot_reset(&localSnap);
    }
    const uint32_t cpuRes = __atomic_load_n(&gCpuResMask, __ATOMIC_ACQUIRE);
    const uint32_t writes = __atomic_load_n(&xring_pm_gov_writes, __ATOMIC_ACQUIRE);
    return xring_pm_format_diag_line(&localSnap, cpuRes, writes, out, cap);
}

extern "C" void xring_cpu_profile_start(void)
{
    xring_pm_boot_args_t raw;
    memset(&raw, 0, sizeof(raw));

    uint32_t v = 0u;
    if (PE_parse_boot_argn("xring-cpu-prof", &v, sizeof(v))) {
        raw.xring_cpu_prof = v;
    }
    if (PE_parse_boot_argn("xring-pm", &v, sizeof(v))) {
        raw.xring_pm_present = true;
        raw.xring_pm = v;
    }
    if (PE_parse_boot_argn("xdvfs", &v, sizeof(v))) {
        raw.xdvfs = v;
    }
    if (PE_parse_boot_argn("xdvfs_dyn", &v, sizeof(v))) {
        raw.xdvfs_dyn = v;
    }
    if (PE_parse_boot_argn("xdvfs_turbo", &v, sizeof(v))) {
        raw.xdvfs_turbo = v;
    }
    if (PE_parse_boot_argn("xring-pm-overtemp", &v, sizeof(v))) {
        raw.xring_pm_overtemp = v;
    }

    /* Safe-by-default: treat sleep-disabled as TRUE unless explicitly set to 0 */
    uint32_t sleepDis = 1u;
    (void)PE_parse_boot_argn("sleep-disabled", &sleepDis, sizeof(sleepDis));
    raw.sleep_disabled = (sleepDis != 0u);

    uint32_t isQemu = 0u;
    (void)PE_parse_boot_argn("violin_qemu", &isQemu, sizeof(isQemu));
    raw.qemu_mode = (isQemu == 1u);
    gIsQemu = raw.qemu_mode;

    xring_pm_resolve_boot_cfg(&raw, &gPolicy);
    if (!gPolicy.pm_enabled) {
        return;
    }

    gPmLock = IOLockAlloc();
    if (!gPmLock) {
        kprintf("[XRING_PM] FAIL: IOLockAlloc\n");
        return;
    }

    xring_power_snapshot_reset(&gSnapshot);
    xring_thermal_level_init(&gThermState);
    xring_pm_vote_cache_init(&gVoteCache);
    xring_dvfs_config_t dcfg = xring_dvfs_config_default();
    dcfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
    dcfg.turbo_enabled = gPolicy.turbo_enabled;
    xring_dvfs_v2_init(&gDvfsState, &dcfg);

    /* Run deterministic in-kernel PM red-line self-test (8 invariant checks) */
    xring_pm_selftest_report_t stRep;
    const bool stOk = xring_pm_run_core_selftest(&stRep);
    const uint32_t stMask =
        (stRep.tsens_ok ? 0x01u : 0u) |
        (stRep.tsens_fence_ok ? 0x02u : 0u) |
        (stRep.vote_fence_ok ? 0x04u : 0u) |
        (stRep.dvfs_ok ? 0x08u : 0u) |
        (stRep.smc_mtpl_ok ? 0x10u : 0u) |
        (stRep.smc_no_mtll_ok ? 0x20u : 0u) |
        (stRep.iopm_overtemp_gated_ok ? 0x40u : 0u) |
        (stRep.snapshot_ok ? 0x80u : 0u);
    __atomic_store_n(&xring_pm_selftest_pass, stOk ? 1u : 0u, __ATOMIC_RELEASE);
    kprintf("[XRING_PM_SELFTEST] %s %u/%u mask=0x%x\n",
            stOk ? "PASS" : "FAIL", stRep.passed, stRep.total, stMask);

    uint32_t v3Pass = 0u;
    int v3Rc = combo_dvfs_v3_run_selftest(&v3Pass);
    const bool v3Ok = (v3Rc == 0 && v3Pass == 5u);
    __atomic_store_n(&xring_pm_v3_selftest_ok, v3Ok ? 1u : 0u, __ATOMIC_RELEASE);
    kprintf("[XRING_PM_V3_SELFTEST] %s %u/5 rc=%d\n",
            v3Ok ? "PASS" : "FAIL", v3Pass, v3Rc);
    uint32_t v7Pass = 0u;
    int v7Rc = planc_pm_v7_run_selftest(&v7Pass);
    const bool v7Ok = (v7Rc == 0 && v7Pass == PLANC_PM_V7_SELFTEST_COUNT);
    __atomic_store_n(&xring_pm_v7_selftest_ok, v7Ok ? 1u : 0u, __ATOMIC_RELEASE);
    kprintf("[XRING_PM_V7_SELFTEST] %s %u/%u rc=%d\n",
            v7Ok ? "PASS" : "FAIL", v7Pass, PLANC_PM_V7_SELFTEST_COUNT, v7Rc);
    planc_v8_scroll_burst_init(&gScrollBurst);
    uint32_t v8Pass = 0u;
    int v8Rc = planc_pm_v8_run_selftest(&v8Pass);
    const bool v8Ok = (v8Rc == 0 && v8Pass == PLANC_PM_V8_SELFTEST_COUNT);
    __atomic_store_n(&xring_pm_v8_selftest_ok, v8Ok ? 1u : 0u, __ATOMIC_RELEASE);
    kprintf("[XRING_PM_V8_SELFTEST] %s %u/%u rc=%d\n",
            v8Ok ? "PASS" : "FAIL", v8Pass, PLANC_PM_V8_SELFTEST_COUNT, v8Rc);
    planc_v9_cadence_init(&gV9Cadence);
    uint32_t v9Pass = 0u;
    int v9Rc = planc_pm_v9_run_selftest(&v9Pass);
    const bool v9Ok = (v9Rc == 0 && v9Pass == PLANC_PM_V9_SELFTEST_COUNT);
    __atomic_store_n(&xring_pm_v9_selftest_ok, v9Ok ? 1u : 0u, __ATOMIC_RELEASE);
    kprintf("[XRING_PM_V9_SELFTEST] %s %u/%u rc=%d\n",
            v9Ok ? "PASS" : "FAIL", v9Pass, PLANC_PM_V9_SELFTEST_COUNT, v9Rc);
    planc_v91_hold_init(&gV91Hold);
    uint32_t v91Pass = 0u;
    int v91Rc = planc_pm_v91_run_selftest(&v91Pass);
    const bool v91Ok = (v91Rc == 0 && v91Pass == PLANC_PM_V91_SELFTEST_COUNT);
    __atomic_store_n(&xring_pm_v91_selftest_ok, v91Ok ? 1u : 0u, __ATOMIC_RELEASE);
    kprintf("[XRING_PM_V91_SELFTEST] %s %u/%u rc=%d\n",
            v91Ok ? "PASS" : "FAIL", v91Pass, PLANC_PM_V91_SELFTEST_COUNT, v91Rc);
    planc_v92_sustain_init(&gV92Sustain);
    uint32_t v92Pass = 0u;
    int v92Rc = planc_pm_v92_run_selftest(&v92Pass);
    const bool v92Ok = (v92Rc == 0 && v92Pass == PLANC_PM_V92_SELFTEST_COUNT);
    __atomic_store_n(&xring_pm_v92_selftest_ok, v92Ok ? 1u : 0u, __ATOMIC_RELEASE);
    kprintf("[XRING_PM_V92_SELFTEST] %s %u/%u rc=%d\n",
            v92Ok ? "PASS" : "FAIL", v92Pass, PLANC_PM_V92_SELFTEST_COUNT, v92Rc);
    planc_v93_state_init(&gV93Trans);
    uint32_t v93Pass = 0u;
    int v93Rc = planc_pm_v93_run_selftest(&v93Pass);
    const bool v93Ok = (v93Rc == 0 && v93Pass == PLANC_PM_V93_SELFTEST_COUNT);
    __atomic_store_n(&xring_pm_v93_selftest_ok, v93Ok ? 1u : 0u, __ATOMIC_RELEASE);
    kprintf("[XRING_PM_V93_SELFTEST] %s %u/%u rc=%d\n",
            v93Ok ? "PASS" : "FAIL", v93Pass, PLANC_PM_V93_SELFTEST_COUNT, v93Rc);
    planc_v94_state_init(&gV94Smooth);
    uint32_t v94Pass = 0u;
    int v94Rc = planc_pm_v94_run_selftest(&v94Pass);
    const bool v94Ok = (v94Rc == 0 && v94Pass == PLANC_PM_V94_SELFTEST_COUNT);
    __atomic_store_n(&xring_pm_v94_selftest_ok, v94Ok ? 1u : 0u, __ATOMIC_RELEASE);
    kprintf("[XRING_PM_V94_SELFTEST] %s %u/%u rc=%d\n",
            v94Ok ? "PASS" : "FAIL", v94Pass, PLANC_PM_V94_SELFTEST_COUNT, v94Rc);
    planc_v95_state_init(&gV95DdrOpt);
    uint32_t v95Pass = 0u;
    int v95Rc = planc_pm_v95_run_selftest(&v95Pass);
    const bool v95Ok = (v95Rc == 0 && v95Pass == PLANC_PM_V95_SELFTEST_COUNT);
    __atomic_store_n(&xring_pm_v95_selftest_ok, v95Ok ? 1u : 0u, __ATOMIC_RELEASE);
    kprintf("[XRING_PM_V95_SELFTEST] %s %u/%u rc=%d\n",
            v95Ok ? "PASS" : "FAIL", v95Pass, PLANC_PM_V95_SELFTEST_COUNT, v95Rc);

    __atomic_store_n(&xring_pm_mode, gPolicy.mode_code, __ATOMIC_RELEASE);

    if (gIsQemu) {
        /* Preserve legacy Stage-9D QEMU standby markers for zero regression */
        xring_cpu_prof_ready = 0u;
        kprintf("[XRING_CPU_PROF] PASS: QEMU standby\n");
        kprintf("[XRING_DVFS] PASS: QEMU standby\n");

        memset(gQemuCpuMmio, 0, sizeof(gQemuCpuMmio));
        memset(gQemuDdrMmio, 0, sizeof(gQemuDdrMmio));
        /* Pre-seed QEMU virtual DDR MAX=9600, MIN=836 */
        gQemuDdrMmio[0x2B0u >> 2] = xring_vote_m2_encode_ch_word(XRING_DDR_MAX_OPP_MBPS);
        gQemuDdrMmio[0x2B4u >> 2] = xring_vote_m2_encode_ch_word(XRING_DDR_MIN_OPP_MBPS);

        const uint64_t nowNs = nowMonotonicNs();
        IOLockLock(gPmLock);
        xring_power_snapshot_make_qemu_synthetic(&gSnapshot);
        gSnapshot.sample_ns = nowNs;
        gSnapshot.mode = gPolicy.mode_code;
        gSnapshot.turbo_enabled = gPolicy.turbo_enabled;
        gSnapshot.interval_ns = gPolicy.dyn_dvfs_enabled ? XRING_DVFS_WINDOW_NS : 1000000000ULL;
        IOLockUnlock(gPmLock);

        __atomic_store_n(&xring_pm_soc_max_c, 30, __ATOMIC_RELEASE);
        __atomic_store_n(&xring_pm_ddr_mbps, XRING_DDR_MIN_OPP_MBPS, __ATOMIC_RELEASE);
    } else {
        /* Real XRING O1 silicon: map tsensor RO ONLY (0xEB00A000..A2FF) + LPIS RO + Vote Managers */
        const bool voteRo = (!gPolicy.dyn_dvfs_enabled && !gPolicy.legacy_static_dvfs);
        const bool tsOk = mapMmioRegion(XRING_TSENS_RO_PHYS, XRING_TSENS_RO_SIZE, true,
                                        &gTsensMd, &gTsensMap, &gTsensVa);
        const bool lpisOk = mapMmioRegion(XRING_LPIS_ACTRL_PHYS, XRING_LPIS_ACTRL_SIZE, true,
                                          &gLpisMd, &gLpisMap, &gLpisVa);
        const bool vcOk = mapMmioRegion(XRING_VOTE_XCTRLCPU_PHYS, XRING_VOTE_MMIO_SIZE, voteRo,
                                        &gVoteCpuMd, &gVoteCpuMap, &gVoteCpuVa);
        const bool vdOk = mapMmioRegion(XRING_VOTE_XCTRLDDR_PHYS, XRING_VOTE_MMIO_SIZE, voteRo,
                                        &gVoteDdrMd, &gVoteDdrMap, &gVoteDdrVa);

        uint64_t gp0 = 1ULL, gp1 = 0ULL, gp2 = 0ULL, gp3 = 0ULL;
        smcCallRaw(XRING_FID_BL31_GPU_POWER_GET, 0ULL, &gp0, &gp1, &gp2, &gp3, nullptr, nullptr);
        xring_bl31_gpu_power_t gpuPwr;
        (void)xring_bl31_decode_gpu_power(gp0, gp1, gp2, gp3, &gpuPwr);

        uint64_t sh0 = 1ULL, sh1 = 0ULL, sh2 = 0ULL;
        smcCallRaw(XRING_FID_BL31_SHMEM_INFO, 0ULL, &sh0, &sh1, &sh2, nullptr, nullptr, nullptr);
        xring_bl31_shmem_info_t shInfo;
        (void)xring_bl31_decode_shmem_info(sh0, sh1, sh2, &shInfo);

        uint32_t lpisAux = gLpisVa ? mmioRead32(gLpisVa, XRING_LPIS_PM_RESERVE_OFFSET) : 0u;

        refreshSiliconSnapshot(nowMonotonicNs(), true);

        kprintf("[XRING_CPU_PROF] %s: mask=0x%x mhz=(%u,%u,%u,%u,%u)\n",
                gCpuProfLive ? "PASS" : "SKIP",
                xring_cpu_prof_mask,
                xring_cpu_freq_mhz[0], xring_cpu_freq_mhz[1], xring_cpu_freq_mhz[2],
                xring_cpu_freq_mhz[3], xring_cpu_freq_mhz[4]);
        kprintf("[XRING_GPU_PROF] PRE a1=%u a2=%u a3=%u a4=%u pwr=(%u,%u,%u)\n",
                xring_gpu_prof_a1, xring_gpu_prof_a2, xring_gpu_prof_a3, xring_gpu_prof_a4,
                gpuPwr.gpu_exist, gpuPwr.gpu_subchip_on, gpuPwr.gpu_subsys_on);
        kprintf("[XRING_PM_MAP] ts=%u lpis=%u vcpu=%u vddr=%u vote_ro=%u lpis_aux=0x%x shmem_ok=%u\n",
                tsOk ? 1u : 0u, lpisOk ? 1u : 0u, vcOk ? 1u : 0u, vdOk ? 1u : 0u,
                voteRo ? 1u : 0u, lpisAux, shInfo.valid ? 1u : 0u);
    }

    /* Publish safe AppleSMCSensorDispatcher ('mTPL' ONLY, NEVER 'mTLL') */
    if (gPolicy.smc_dispatcher_enabled) {
        (void)xring_thermal_smc_start(
            gPolicy.allow_iopm_warning ? 1u : 0u,
            gPolicy.allow_iopm_overtemp ? 1u : 0u,
            pmSmcRefreshCallback);
    }

    __atomic_store_n(&xring_pm_ready, 1u, __ATOMIC_RELEASE);

    /* Verify kern.unixnu_cpufreq snapshot formatting AND live XNU sysctl OID read + RO rejection */
    char snapCheck[XRING_POWER_SNAPSHOT_TEXT_CAP];
    const size_t snapLen = xring_pm_snapshot_text(snapCheck, sizeof(snapCheck));
    kprintf("[XRING_PM_SYSCTL] %s: kern.unixnu_cpufreq len=%u mode=%u\n",
            (snapLen > 200u) ? "PASS" : "FAIL",
            static_cast<unsigned>(snapLen),
            gPolicy.mode_code);

    memset(snapCheck, 0, sizeof(snapCheck));
    size_t sysLen = sizeof(snapCheck);
    const int rErr = kernel_sysctlbyname("kern.unixnu_cpufreq", snapCheck, &sysLen, nullptr, 0u);
    char wrByte = '1';
    const int wErr = kernel_sysctlbyname("kern.unixnu_cpufreq", nullptr, nullptr, &wrByte, 1u);
    snapCheck[sizeof(snapCheck) - 1u] = '\0';
    const bool hasVer = (rErr == 0 && sysLen > 200u && xring_pm_st_contains_substr(snapCheck, "version=1 available=1"));
    const bool hasTs  = (rErr == 0 && xring_pm_st_contains_substr(snapCheck, "tsens mask="));
    const bool hasDdr = (rErr == 0 && xring_pm_st_contains_substr(snapCheck, "ddr valid="));
    const bool hasTh  = (rErr == 0 && xring_pm_st_contains_substr(snapCheck, "thermal level="));
    kprintf("[XRING_PM_SYSCTL_PROBE] %s err=%d len=%u ro_rej=%d tok=(%u,%u,%u,%u)\n",
            (hasVer && hasTs && hasDdr && hasTh && wErr != 0) ? "PASS" : "FAIL",
            rErr, static_cast<unsigned>(sysLen), wErr,
            hasVer ? 1u : 0u, hasTs ? 1u : 0u, hasDdr ? 1u : 0u, hasTh ? 1u : 0u);

    /* Start Wave 1B dynamic governor OR legacy static fallback */
    if (gPolicy.dyn_dvfs_enabled) {
        /* Prime idle baselines immediately before launching 16 ms loop */
        uint32_t dummyBusy[XRING_DVFS_CPU_COUNT];
        bool dummyValid = false;
        sampleCpuBusyPm(dummyBusy, &dummyValid);
        gPrevMaliSubmits = __atomic_load_n(&xring_mali_submits, __ATOMIC_RELAXED);
        gPrevMaliBusyUs = (&xring_mali_busy_us_total != nullptr)
            ? __atomic_load_n(&xring_mali_busy_us_total, __ATOMIC_RELAXED) : 0ULL;
        gPrevFastFbFrames = __atomic_load_n(&violin_fastfb_frames, __ATOMIC_RELAXED);
        gPrevTouchSeq = __atomic_load_n(&violin_touch_seq, __ATOMIC_RELAXED);

        thread_t govThr = THREAD_NULL;
        if (kernel_thread_start(xringPmGovernorThread, nullptr, &govThr) == KERN_SUCCESS) {
            thread_deallocate(govThr);
        } else {
            kprintf("[XRING_PM_GOV] FAIL: kernel_thread_start failed\n");
        }
    } else if (gPolicy.legacy_static_dvfs && !gIsQemu) {
        applyLegacyStaticDvfsFenced(gPolicy.legacy_xdvfs_mode);
    }

    char hbLine[256];
    if (xring_pm_format_hb_line(hbLine, sizeof(hbLine)) > 0u) {
        kprintf("%s\n", hbLine);
    }
    if (xring_pm_format_diag_hb_line(hbLine, sizeof(hbLine)) > 0u) {
        kprintf("%s\n", hbLine);
    }
}

extern "C" void xring_cpu_profile_refresh(void)
{
    if (!gPmLock || __atomic_load_n(&xring_pm_ready, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    if (gIsQemu) {
        /* In QEMU Wave 1A RO mode, keep battery/thermal snapshot fields fresh without writing hardware */
        if (!gPolicy.dyn_dvfs_enabled) {
            const uint64_t nowNs = nowMonotonicNs();
            IOLockLock(gPmLock);
            gSnapshot.sequence++;
            gSnapshot.sample_ns = nowNs;
            gSnapshot.iopm_warning = __atomic_load_n(&xring_thermal_smc_iopm_val, __ATOMIC_ACQUIRE);
            bool bv = false;
            int32_t bt = XRING_THERMAL_NONE;
            populateBatteryIntoSnapshot(&gSnapshot, &bv, &bt);
            IOLockUnlock(gPmLock);
        }
        return;
    }

    if (gPolicy.legacy_static_dvfs && !gGpuPostPwrVoted &&
        __atomic_load_n(&xring_mali_ready, __ATOMIC_ACQUIRE) == 1u) {
        gGpuPostPwrVoted = true;
        if (gVoteCpuVa) {
            const uint32_t tgtGpu = (gPolicy.legacy_xdvfs_mode >= 4u) ? 1200u
                : ((gPolicy.legacy_xdvfs_mode >= 3u) ? 1075u
                : ((gPolicy.legacy_xdvfs_mode >= 2u) ? 960u : 806u));
            (void)xring_vote_fenced_write32(mmioWrite32, gVoteCpuVa, XRING_VOTE_CTRL_XCTRLCPU,
                                            XRING_VOTE_ARB_GPU, XRING_XCTRLCPU_CH_DVFS_DMD,
                                            XRING_VOTE_M2_DMD, tgtGpu, 0u, nullptr, nullptr);
            kprintf("[XRING_DVFS] GPU_POST_PWR tgt=%u\n", tgtGpu);
        }
    }

    /* When Wave 1B governor is inactive, periodic heartbeat refreshes silicon RO snapshot + thermal */
    if (!gPolicy.dyn_dvfs_enabled) {
        refreshSiliconSnapshot(nowMonotonicNs(), true);
    }
}
