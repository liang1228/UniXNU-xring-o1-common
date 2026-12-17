// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * ViolinLegacyDisplayProbe — Stage-7/8C board probe for NativeLegacyDisplay.
 *
 * Deferred kext loader + OSMetaClass registration + telemetry callbacks +
 * Stage-8C High-Hz Write-Combining 4-worker GPR streaming presenter via
 * native_legacy_gpu_offer / native_legacy_gpu_complete (zero edits to source/UniXNU).
 */

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <pexpert/pexpert.h>

#include "ViolinFastFbCore.h"
#include "ViolinDpuFlipCoreV5.h"
#include "XringUsbScreenCore.h"

#include <kern/clock.h>
#include <kern/sched_prim.h>
#include "ViolinDpuTbuCoreV2.h"

#include "ViolinDpuTbuCoreV3.h"
#include "PlanCDvfsPolicyV8Core.h"
#include "XringUsbMirrorPaceCore.h"
#include "ViolinFrameDeadlineCoreV2.h"
#include "PlanCDvfsPolicyV9Core.h"
#include "XringUsbTxPaceCore.h"
#include "ViolinTbuFallbackCoreV21.h"
#include "PlanCDvfsPolicyV91Core.h"
#include "PlanCDvfsPolicyV92Core.h"
#include "PlanCDvfsPolicyV93Core.h"
#include "ViolinFastFbV24Core.h"
#include "ViolinOslogWakeupCore.h"
#include "PlanCDvfsPolicyV94Core.h"
#include "PlanCDvfsPolicyV95Core.h"
#include "ViolinMaliFaultRecoveryCoreV26b.h"

extern "C" {
void xring_mali_dpu_pre_arm(uint64_t next_pa) __attribute__((weak_import));
void xring_mali_dpu_cancel_pre_arm(void) __attribute__((weak_import));
extern volatile uint64_t xring_mali_dpu_fence_pre_arms __attribute__((weak_import));
extern volatile uint64_t xring_mali_dpu_fence_waits __attribute__((weak_import));
extern volatile uint32_t xring_pm_v8_scroll_burst_active __attribute__((weak_import));
extern volatile uint64_t xring_pm_v8_scroll_burst_ticks __attribute__((weak_import));

volatile uint32_t violin_knob_perf120_early_retire = 1u;
volatile uint32_t violin_knob_perf120_mirror_async = 1u;
volatile uint32_t violin_knob_perf120_scroll_dvfs  = 1u;
volatile uint32_t violin_knob_perf120_touch_kick     = 1u;
volatile uint32_t violin_knob_perf120_sparse_idle    = 1u;
volatile uint32_t violin_knob_perf120_deadline_boost = 1u;
volatile uint32_t violin_knob_perf120_usb_tx_pace    = 1u;
volatile uint32_t violin_knob_perf120_tbu_recommit   = 1u;
volatile uint32_t violin_knob_perf120_fastfb_skip    = 1u;
volatile uint32_t violin_knob_perf120_v94_smooth     = 1u;
volatile uint32_t violin_knob_perf120_mali_pa_flush  = 1u;
volatile uint32_t violin_knob_perf120_v26_smooth     = 1u;
volatile uint32_t violin_knob_perf120_v95_ddr        = 1u;
volatile uint32_t violin_knob_perf120_bench_opp      = 0u;
volatile uint32_t violin_perf120_selftest_ok       = 0u;

volatile uint64_t violin_perf120_early_retires     = 0ULL;
volatile uint64_t violin_perf120_single_worker_flips = 0ULL;
volatile uint64_t violin_perf120_mirror_dispatches = 0ULL;
volatile uint64_t violin_perf120_mirror_paced_skips = 0ULL;
volatile uint64_t violin_perf120_mirror_busy_skips = 0ULL;
volatile uint64_t violin_perf120_mirror_rows_flushed = 0ULL;
volatile uint32_t violin_perf120_mirror_burst_active = 0u;
volatile uint32_t violin_perf120_gpu_wait_max_us   = 0u;
volatile uint64_t violin_perf120_gpu_late_frames   = 0ULL;
volatile uint64_t violin_perf120_gpu_miss_frames   = 0ULL;
volatile uint32_t violin_perf120_v2_selftest_ok    = 0u;
volatile uint32_t violin_perf120_v21_selftest_ok   = 0u;
volatile uint32_t violin_perf120_v22_selftest_ok   = 0u;
volatile uint32_t violin_perf120_v23_selftest_ok   = 0u;
volatile uint32_t violin_perf120_v24_selftest_ok   = 0u;
volatile uint32_t violin_perf120_v25_selftest_ok   = 0u;
volatile uint32_t violin_perf120_v26_selftest_ok   = 0u;
volatile uint32_t violin_perf120_v26b_selftest_ok  = 0u;
volatile uint32_t violin_perf120_v27_selftest_ok   = 0u;
volatile uint64_t violin_perf120_fastfb_static_skips = 0ULL;
volatile uint64_t violin_perf120_fastfb_cached_flips = 0ULL;
volatile uint64_t violin_perf120_fastfb_copies       = 0ULL;
extern volatile uint64_t xring_pm_v92_therm_backoffs __attribute__((weak_import));
extern volatile uint64_t xring_pm_v92_sustain_caps __attribute__((weak_import));
extern volatile uint64_t xring_pm_v93_sub_bursts __attribute__((weak_import));
extern volatile uint64_t xring_pm_v93_cpu_floor_wins __attribute__((weak_import));
extern volatile uint64_t xring_pm_v93_static_suppressed __attribute__((weak_import));
extern volatile uint64_t xring_mali_v24_cd_blocks __attribute__((weak_import));
extern volatile uint64_t xring_mali_v24_nb_blocks __attribute__((weak_import));
extern volatile uint64_t violin_oslog_spurious_suppressed __attribute__((weak_import));
extern volatile uint64_t violin_oslog_stale_select_cleared __attribute__((weak_import));
extern bool xring_mali_scanout_last_cpu_dirtied(void) __attribute__((weak_import));
extern volatile uint64_t xring_pm_v94_transient_spared __attribute__((weak_import));
extern volatile uint64_t xring_pm_v94_tail_wins __attribute__((weak_import));
extern volatile uint64_t xring_pm_v94_tier2_wins __attribute__((weak_import));
extern volatile uint64_t xring_mali_v25_pa_flushes __attribute__((weak_import));
extern volatile uint64_t xring_mali_v25_pa_fallbacks __attribute__((weak_import));
extern volatile uint64_t xring_mali_v25_run_hits __attribute__((weak_import));
extern volatile uint64_t xring_mali_v25_pool0_jobs __attribute__((weak_import));
extern volatile uint64_t xring_mali_v25_pool1_jobs __attribute__((weak_import));
extern volatile uint64_t xring_mali_v25_pool_fallbacks __attribute__((weak_import));
extern volatile uint64_t xring_mali_v25_ro_post_skips __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26_bb_prio_subs __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26_app_prio_subs __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26_evict_idle_hits __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26_evict_busy_hits __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26_evict_wait_us_max __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26_unmap_pa_flushes __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26_unmap_pa_fallbacks __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26_fence_overlap_hits __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26_fence_pre_waits __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26_fence_overlap_us_total __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26_ro_vma_fixes __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26_seed_tracked_imports __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26b_as_isolations __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26b_csg_fault_evicts __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26b_gpu_resets __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26b_replay_guards __attribute__((weak_import));
extern volatile uint32_t xring_mali_v26b_last_fault_as __attribute__((weak_import));
extern volatile uint32_t xring_mali_v26b_last_fault_status __attribute__((weak_import));
extern volatile uint64_t xring_mali_v26b_last_fault_addr __attribute__((weak_import));
extern volatile uint32_t xring_pm_v95_selftest_ok __attribute__((weak_import));
extern volatile uint64_t xring_pm_v95_cpu_ddr_wins __attribute__((weak_import));
extern volatile uint64_t xring_pm_v95_gpu_ddr_wins __attribute__((weak_import));
extern volatile uint64_t xring_pm_v95_bench_wins __attribute__((weak_import));
extern volatile uint64_t xring_pm_v95_bench_trips __attribute__((weak_import));
extern volatile uint64_t xring_pm_v95_therm_yields __attribute__((weak_import));
extern volatile uint32_t xring_pm_v95_bench_active __attribute__((weak_import));
extern volatile uint64_t xring_pm_v91_hold_windows __attribute__((weak_import));
extern volatile uint64_t xring_pm_v91_escalations __attribute__((weak_import));
extern volatile uint64_t xring_pm_v91_mali_triggers __attribute__((weak_import));
volatile uint64_t violin_perf120_tbu_recommit_hits = 0ULL;
volatile uint64_t violin_perf120_fastfb_dyn_promotes = 0ULL;
volatile uint64_t violin_perf120_fastfb_fallbacks_zero = 0ULL;
volatile uint64_t violin_perf120_fastfb_fallbacks_blocked = 0ULL;
bool xring_mali_scanout_last_is_backboardd_gpu(void) __attribute__((weak_import));
extern volatile uint64_t xring_mali_v21_par_cpu_syncs __attribute__((weak_import));
extern volatile uint64_t xring_mali_v21_par_import_syncs __attribute__((weak_import));
extern volatile uint64_t xring_mali_v21_par_alloc_syncs __attribute__((weak_import));
extern volatile uint64_t xring_pm_v9_touch_kicks __attribute__((weak_import));
extern volatile uint64_t xring_pm_v9_sparse_windows __attribute__((weak_import));
extern volatile uint64_t xring_pm_v9_deadline_boosts __attribute__((weak_import));
extern volatile uint64_t xring_pm_v9_burst_gated __attribute__((weak_import));
extern volatile uint64_t xring_dwc3_txp_trbs __attribute__((weak_import));
extern volatile uint64_t xring_dwc3_txp_sleeps __attribute__((weak_import));
extern volatile uint64_t xring_dwc3_txp_spin_steps __attribute__((weak_import));
extern volatile uint64_t xring_dwc3_txp_stall_backoffs __attribute__((weak_import));
extern volatile uint64_t xring_dwc3_txp_static_idle_sleeps __attribute__((weak_import));

int violin_perf120_apply_knob(void)
{
    return 0;
}

static_assert(VIOLIN_DPU_TBU_V3_SELFTEST_COUNT + PLANC_PM_V8_SELFTEST_COUNT +
              XR_USB_MIRROR_PACE_SELFTEST_COUNT + PLANC_PM_V9_SELFTEST_COUNT +
              VIOLIN_V2_DEADLINE_SELFTEST_COUNT + XR_USB_TXP_SELFTEST_COUNT +
              VIOLIN_TBU_V21_SELFTEST_COUNT + PLANC_PM_V91_SELFTEST_COUNT +
              PLANC_PM_V92_SELFTEST_COUNT + VIOLIN_FASTFB_V24_SELFTEST_COUNT +
              PLANC_PM_V93_SELFTEST_COUNT + VIOLIN_OSLOG_V24_SELFTEST_COUNT +
              PLANC_PM_V94_SELFTEST_COUNT + VIOLIN_MALI_V25_SELFTEST_COUNT +
              VIOLIN_MALI_V26_SELFTEST_COUNT + VIOLIN_MALI_V26B_SELFTEST_COUNT +
              PLANC_PM_V95_SELFTEST_COUNT == 146u,
              "perf-120hz v2.7 plugin selftest total must stay 146");
int violin_perf120_selftest(uint32_t *passed_out)
{
    uint32_t p3 = 0u, p8 = 0u, pu = 0u, p9 = 0u, pd = 0u, pt = 0u;
    uint32_t p21 = 0u, p91 = 0u, p92 = 0u, p24 = 0u, p93 = 0u, pos = 0u;
    uint32_t p94 = 0u, pm25 = 0u, pm26 = 0u, pm26b = 0u, p95 = 0u;
    int r3 = violin_dpu_tbu_v3_run_selftest(&p3);
    int r8 = planc_pm_v8_run_selftest(&p8);
    int ru = xr_usb_mirror_pace_run_selftest(&pu);
    int r9 = planc_pm_v9_run_selftest(&p9);
    int rd = violin_v2_deadline_run_selftest(&pd);
    int rt = xr_usb_tx_pace_run_selftest(&pt);
    int r21 = violin_tbu_v21_run_selftest(&p21);
    int r91 = planc_pm_v91_run_selftest(&p91);
    int r92 = planc_pm_v92_run_selftest(&p92);
    int r24 = violin_fastfb_v24_run_selftest(&p24);
    int r93 = planc_pm_v93_run_selftest(&p93);
    int ros = violin_oslog_v24_run_selftest(&pos);
    int r94 = planc_pm_v94_run_selftest(&p94);
    int rm25 = violin_mali_v25_run_selftest(&pm25);
    int rm26 = violin_mali_smooth_v26_selftest(&pm26);
    int rm26b = violin_mali_v26b_selftest(&pm26b);
    int r95 = planc_pm_v95_run_selftest(&p95);
    const uint32_t total = p3 + p8 + pu + p9 + pd + pt + p21 + p91 + p92 + p24 + p93 + pos + p94 + pm25 + pm26 + pm26b + p95;
    const bool v2Ok = (r9 == 0 && rd == 0 && rt == 0 &&
                       (p9 + pd + pt) == (PLANC_PM_V9_SELFTEST_COUNT +
                                          VIOLIN_V2_DEADLINE_SELFTEST_COUNT +
                                          XR_USB_TXP_SELFTEST_COUNT));
    const bool v21Ok = (r21 == 0 && p21 == VIOLIN_TBU_V21_SELFTEST_COUNT);
    const bool v22Ok = (r91 == 0 && p91 == PLANC_PM_V91_SELFTEST_COUNT);
    const bool v23Ok = (r92 == 0 && p92 == PLANC_PM_V92_SELFTEST_COUNT);
    const bool v24Ok = (r24 == 0 && r93 == 0 && ros == 0 &&
                        p24 == VIOLIN_FASTFB_V24_SELFTEST_COUNT &&
                        p93 == PLANC_PM_V93_SELFTEST_COUNT &&
                        pos == VIOLIN_OSLOG_V24_SELFTEST_COUNT);
    const bool v25Ok = (r94 == 0 && rm25 == 0 &&
                        p94 == PLANC_PM_V94_SELFTEST_COUNT &&
                        pm25 == VIOLIN_MALI_V25_SELFTEST_COUNT);
    const bool v26Ok = (rm26 == 0 && pm26 == VIOLIN_MALI_V26_SELFTEST_COUNT);
    const bool v26bOk = (rm26b == 0 && pm26b == VIOLIN_MALI_V26B_SELFTEST_COUNT);
    const bool v27Ok = (r95 == 0 && p95 == PLANC_PM_V95_SELFTEST_COUNT);
    const bool ok = (r3 == 0 && r8 == 0 && ru == 0 && v2Ok && v21Ok && v22Ok && v23Ok && v24Ok && v25Ok && v26Ok && v26bOk && v27Ok && total == 146u);
    __atomic_store_n(&violin_perf120_v2_selftest_ok, v2Ok ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_perf120_v21_selftest_ok, v21Ok ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_perf120_v22_selftest_ok, v22Ok ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_perf120_v23_selftest_ok, v23Ok ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_perf120_v24_selftest_ok, v24Ok ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_perf120_v25_selftest_ok, v25Ok ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_perf120_v26_selftest_ok, v26Ok ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_perf120_v26b_selftest_ok, v26bOk ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_perf120_v27_selftest_ok, v27Ok ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_perf120_selftest_ok, ok ? 1u : 0u, __ATOMIC_RELEASE);
    if (passed_out != nullptr) {
        *passed_out = total;
    }
    return ok ? 0 : -1;
}

bool violin_dpu_tbu_is_active(void);
bool violin_dpu_early_retire_allowed(uint32_t boot_early_arg);
size_t violin_perf120_format_diag(char *out, size_t cap);
}

static IOLock *gSrcMapLock = nullptr;
static uint32_t gFastFbGen0 = 0u;
static uint32_t gFastFbGenAux = 0u;
static bool gJobSingleWorker = false;
static bool gJobPreArmed = false;

/* Dedicated low-priority async USB Mirror worker (completely off DPU flip / retire path) */
static IOLock *gMirrorAsyncLock = nullptr;
static bool gMirrorAsyncReady = false;
static volatile uint32_t gMirrorAsyncBusy = 0u;
static uint32_t gMirrorAsyncGen = 0u;
static IOMemoryDescriptor *gMirrorAsyncMem = nullptr;
static uint32_t gMirrorAsyncSrcW = 0u;
static uint32_t gMirrorAsyncSrcH = 0u;
static uint64_t gMirrorAsyncSrcStride = 0ULL;
static uint8_t *gMirrorAsyncDst = nullptr;
static uint16_t gMirrorAsyncDstW = 0u;
static uint16_t gMirrorAsyncDstH = 0u;
static bool gMirrorAsyncBox = false;
static uint32_t gMirrorAsyncDoneGen = 0u;
static uint32_t gMirrorAsyncColX[XR_GSC2_MAX_WIDTH] = {};
static ViolinPerf120MirrorPacer gMirrorPacer = {};


extern "C" {
uint64_t xring_mali_scanout_last_seq(void) __attribute__((weak_import));
void xring_mali_dpu_arm_pending(uint64_t next_pa, uint64_t arm_seq) __attribute__((weak_import));
void xring_mali_dpu_on_latch(uint64_t latched_seq) __attribute__((weak_import));
void xring_mali_dpu_clear_pins(void) __attribute__((weak_import));
IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *),
                           void *context, uint32_t *readback, uint64_t *router);
IOReturn armcpu_spi_mask(uint32_t intid, bool masked);

volatile uint32_t violin_dpu_tbu_ready = 0u;
volatile uint32_t violin_dpu_tbu_faults = 0u;
volatile uint32_t violin_dpu_tbu_selftest_ok = 0u;
volatile uint32_t violin_dpu_irq_attached = 0u;
volatile uint32_t violin_dpu_storm_fallbacks = 0u;
volatile uint64_t violin_dpu_tbu_flips = 0ULL;
volatile uint64_t violin_dpu_tbu_cache_hits = 0ULL;
volatile uint64_t violin_dpu_tbu_cache_misses = 0ULL;
volatile uint64_t violin_dpu_hw_vsync_count = 0ULL;
volatile uint64_t violin_dpu_irq_latch_count = 0ULL;
volatile uint64_t violin_dpu_underflow_count = 0ULL;
volatile uint64_t violin_dpu_underflow_masked_count = 0ULL;
volatile uint64_t violin_dpu_vsync_guard_waits = 0ULL;

int violin_dpu_tbu_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;
    int rc = violin_dpu_tbu_run_selftest(&passed);
    violin_dpu_tbu_selftest_ok = (rc == 0 && passed == VIOLIN_DPU_TBU_SELFTEST_COUNT) ? 1u : 0u;
    if (passed_out != nullptr) {
        *passed_out = passed;
    }
    return rc;
}
}


extern "C" {
void kprintf(const char *fmt, ...);
void flush_dcache64(addr64_t addr, unsigned count, int phys);
void native_legacy_gpu_complete(void *display, int status);
bool xring_mali_scanout_init() __attribute__((weak_import));
void xring_mali_scanout_read_begin(IOMemoryDescriptor *memory) __attribute__((weak_import));
bool xring_mali_scanout_read_wait() __attribute__((weak_import));
void xring_mali_scanout_read_end() __attribute__((weak_import));

/* Globalized static constructor from NativeLegacyDisplay.late.o (__mod_init_func removed). */
void native_legacy_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
IOService *native_legacy_display_allocate(void);

/* Disabled strong fallbacks for optional Adreno / SM8550-DPU / GPU-trace weak_import symbols
 * (strong non-weak definitions avoid ld64 coalesced weak-bind chained fixup imports in MH_FILESET). */
bool native_adreno_fences(uint32_t *submitted, uint32_t *retired)
{
    if (submitted) *submitted = 0u;
    if (retired) *retired = 0u;
    return false;
}
bool native_adreno_fences_detail(uint32_t *submitted, uint32_t *retired, uint32_t *detail)
{
    if (submitted) *submitted = 0u;
    if (retired) *retired = 0u;
    if (detail) { detail[0] = 0u; detail[1] = 0u; detail[2] = 0u; }
    return false;
}
int native_gpu_trace_enabled(void) { return 0; }
void native_gpu_trace_record(uint32_t event, uint32_t pid, const uint64_t *values, uint32_t count)
{
    (void)event; (void)pid; (void)values; (void)count;
}
uint32_t native_ufs_dpu_map(unsigned slot, const uint64_t *pages, unsigned count)
{
    (void)slot; (void)pages; (void)count;
    return 0u;
}
volatile uint32_t native_ufs_dpu_state = 0u;

extern volatile uint32_t native_legacy_swapstat[16];
extern volatile uint32_t native_legacy_formats[10];

volatile uint32_t violin_legacy_stage = 0;
volatile uint32_t violin_legacy_pm_ready = 0;
volatile uint32_t violin_legacy_default_surface_ok = 0;
volatile uint32_t violin_legacy_clients = 0;
volatile uint32_t violin_legacy_validations = 0;
volatile uint32_t violin_legacy_rejected = 0;
volatile uint32_t violin_legacy_transfers = 0;
volatile uint32_t violin_legacy_retirements = 0;
volatile uint32_t violin_legacy_vsync_ticks = 0;
volatile uint64_t violin_legacy_last_copy_us = 0;
volatile uint64_t violin_legacy_copy_min_us = UINT64_MAX;
volatile uint64_t violin_legacy_copy_max_us = 0;
volatile uint64_t violin_legacy_copy_sum_us = 0;
volatile uint32_t violin_legacy_copy_count = 0;
volatile uint32_t violin_fastfb_active = 0;
volatile uint32_t violin_fastfb_frames = 0;
volatile uint32_t violin_fastfb_fallbacks = 0;
volatile uint32_t violin_dsi_tmg_regs[8] = {};

static IOService *gViolinLegacyDisplay = nullptr;
static volatile uint32_t *gViolinGopFb = nullptr;
static uint32_t gViolinGopWidth = 0;
static uint32_t gViolinGopHeight = 0;
static uint64_t gViolinGopBytes = 0;
static uint64_t gViolinGopStride = 0;

/* Stage-8C Write-Combining GOP mapping & striped 4-worker GPR presenter */
static IOMemoryDescriptor *gViolinWcDesc = nullptr;
static IOMemoryMap *gViolinWcMap = nullptr;
static uint8_t *gViolinWcVa = nullptr;
static uint64_t gViolinWcBytes = 0;

static IOLock *gFastFbLock = nullptr;
static uint32_t gFastFbWorkers = 0;
static uint32_t gFastFbFlush = 1;
static bool gFastFbBusy = false;
static bool gMaliScanout = false;
static uint32_t gFastFbGen = 0;
static uint32_t gFastFbRemaining = 0;
static void *gJobDisplay = nullptr;
static IOMemoryDescriptor *gJobMemory = nullptr;
static IOMemoryMap *gJobSrcMap = nullptr;
static const uint8_t *gJobSrcVa = nullptr;
static uint64_t gJobSrcStride = 0;
static uint32_t gJobWidth = 0;
static uint32_t gJobHeight = 0;
static uint64_t gJobStartTicks = 0;
static uint64_t gJobWaitEndTicks = 0;
static uint64_t gJobLastWaitUs = 0;
static uint64_t gJobLastCopyUs = 0;
static uint64_t gJobLastFlipUs = 0;
struct ViolinSrcMapSlot {
    IOMemoryDescriptor *mem;
    IOMemoryMap *map;
    uint64_t pa0;
    uint64_t len;
    uint64_t seq;
};
static constexpr uint32_t kViolinSrcMapSlots = 4u;
static ViolinSrcMapSlot gSrcMapCache[kViolinSrcMapSlots] = {};
static uint64_t gSrcMapSeq = 0ULL;
static uint32_t gSrcMapHits = 0u;
static uint32_t gSrcMapMisses = 0u;
static volatile uint32_t gMirrorState = 0u; /* 0=IDLE, 1=REQUESTED, 2=WRITING, 3=READY */
static uint8_t *gMirrorDst = nullptr;
static uint16_t gMirrorW = 0u;
static uint16_t gMirrorH = 0u;
static bool gMirrorBox = false;
static uint32_t gMirrorDoneGen = 0u;
static bool gJobMirrorActive = false;
static uint8_t *gJobMirrorDst = nullptr;
static uint16_t gJobMirrorW = 0u;
static uint16_t gJobMirrorH = 0u;
static bool gJobMirrorBox = false;
static uint32_t gJobMirrorColX[XR_GSC2_MAX_WIDTH] = {};
static IOMemoryMap *violin_fastfb_acquire_src_map(IOMemoryDescriptor *mem, uint64_t need)
{
    if (!mem) return nullptr;
    IOByteCount seg0 = 0;
    const uint64_t pa0 = static_cast<uint64_t>(mem->getPhysicalSegment(0, &seg0, kIOMemoryMapperNone));
    const uint64_t len = static_cast<uint64_t>(mem->getLength());
    if (pa0 != 0ULL && len >= need) {
        if (gSrcMapLock) IOLockLock(gSrcMapLock);
        for (uint32_t i = 0u; i < kViolinSrcMapSlots; ++i) {
            if (gSrcMapCache[i].mem == mem && gSrcMapCache[i].map != nullptr &&
                gSrcMapCache[i].pa0 == pa0 && gSrcMapCache[i].len == len) {
                gSrcMapCache[i].seq = ++gSrcMapSeq;
                ++gSrcMapHits;
                IOMemoryMap *hitMap = gSrcMapCache[i].map;
                hitMap->retain();
                if (gSrcMapLock) IOLockUnlock(gSrcMapLock);
                return hitMap;
            }
        }
        if (gSrcMapLock) IOLockUnlock(gSrcMapLock);
    }
    IOMemoryMap *smap = mem->map(kIOMapAnywhere | kIOMapReadOnly | kIOMapCopybackCache);
    if (!smap) return nullptr;
    if (pa0 != 0ULL && smap->getVirtualAddress() && smap->getLength() >= need) {
        IOMemoryDescriptor *oldMem = nullptr;
        IOMemoryMap *oldMap = nullptr;
        if (gSrcMapLock) IOLockLock(gSrcMapLock);
        uint32_t victim = 0u;
        for (uint32_t i = 1u; i < kViolinSrcMapSlots; ++i) {
            if (gSrcMapCache[i].seq < gSrcMapCache[victim].seq) victim = i;
        }
        oldMem = gSrcMapCache[victim].mem;
        oldMap = gSrcMapCache[victim].map;
        mem->retain();
        smap->retain();
        gSrcMapCache[victim].mem = mem;
        gSrcMapCache[victim].map = smap;
        gSrcMapCache[victim].pa0 = pa0;
        gSrcMapCache[victim].len = len;
        gSrcMapCache[victim].seq = ++gSrcMapSeq;
        ++gSrcMapMisses;
        if (gSrcMapLock) IOLockUnlock(gSrcMapLock);
        OSSafeReleaseNULL(oldMap);
        OSSafeReleaseNULL(oldMem);
    }
    return smap;
}

static inline uint64_t violin_perf120_now_us(void)
{
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ULL;
}

static void violin_mirror_async_worker(void *, wait_result_t)
{
    uint32_t myGen = 0u;
    for (;;) {
        IOLockLock(gMirrorAsyncLock);
        while (gMirrorAsyncGen == myGen) {
            IOLockSleep(gMirrorAsyncLock, &gMirrorAsyncGen, THREAD_UNINT);
        }
        myGen = gMirrorAsyncGen;
        IOMemoryDescriptor *mem = gMirrorAsyncMem;
        const uint32_t srcW = gMirrorAsyncSrcW;
        const uint32_t srcH = gMirrorAsyncSrcH;
        const uint64_t srcStride = gMirrorAsyncSrcStride;
        uint8_t *mdst = gMirrorAsyncDst;
        const uint16_t mw = gMirrorAsyncDstW;
        const uint16_t mh = gMirrorAsyncDstH;
        const bool mbox = gMirrorAsyncBox;
        const uint32_t doneGen = gMirrorAsyncDoneGen;
        gMirrorAsyncMem = nullptr;
        gMirrorAsyncDst = nullptr;
        IOLockUnlock(gMirrorAsyncLock);

        bool completed = false;
        if (mem != nullptr && mdst != nullptr && srcW > 0u && srcH > 0u &&
            mw > 0u && mh > 0u && mw <= XR_GSC2_MAX_WIDTH && mh <= XR_GSC2_MAX_HEIGHT) {
            const uint64_t need = srcStride * static_cast<uint64_t>(srcH);
            IOMemoryMap *smap = violin_fastfb_acquire_src_map(mem, need);
            if (smap != nullptr && smap->getVirtualAddress() != 0 && smap->getLength() >= need) {
                const uint8_t *srcVa = reinterpret_cast<const uint8_t *>(smap->getVirtualAddress());
                xr_gsc_build_col_map(srcW, mw, mbox, gMirrorAsyncColX);
                uint32_t lastFlushed = 0xFFFFFFFFu;
                uint64_t rowsFlushed = 0ULL;
                const bool doFlush = (gFastFbFlush != 0u && srcStride <= 0xFFFFFFFFULL);
                for (uint32_t dy = 0u; dy < static_cast<uint32_t>(mh); ++dy) {
                    const uint32_t sy = violin_perf120_mirror_source_row(dy, mh, srcH, mbox);
                    if (doFlush && sy != lastFlushed) {
                        violin_fastfb_flush_band_poc(srcVa + static_cast<size_t>(sy) * static_cast<size_t>(srcStride), srcStride);
                        lastFlushed = sy;
                        rowsFlushed++;
                    }
                    const uint32_t *r0 = reinterpret_cast<const uint32_t *>(
                        srcVa + static_cast<size_t>(sy) * static_cast<size_t>(srcStride));
                    const uint32_t *r1 = nullptr;
                    if (mbox) {
                        const uint32_t sy1 = (sy + 1u < srcH) ? (sy + 1u) : sy;
                        if (doFlush && sy1 != lastFlushed) {
                            violin_fastfb_flush_band_poc(srcVa + static_cast<size_t>(sy1) * static_cast<size_t>(srcStride), srcStride);
                            lastFlushed = sy1;
                            rowsFlushed++;
                        }
                        r1 = reinterpret_cast<const uint32_t *>(
                            srcVa + static_cast<size_t>(sy1) * static_cast<size_t>(srcStride));
                    }
                    xr_gsc_downsample_row_bgra_to_rgb565(
                        r0, r1, mw, gMirrorAsyncColX, mbox,
                        mdst + static_cast<size_t>(dy) * static_cast<size_t>(mw) * 2u);
                }
                if (rowsFlushed > 0ULL) {
                    __atomic_fetch_add(&violin_perf120_mirror_rows_flushed, rowsFlushed, __ATOMIC_RELAXED);
                }
                completed = true;
            }
            OSSafeReleaseNULL(smap);
        }
        OSSafeReleaseNULL(mem);

        if (completed) {
            gMirrorDoneGen = doneGen;
            __atomic_store_n(&gMirrorState, 3u, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&gMirrorState, 0u, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&gMirrorAsyncBusy, 0u, __ATOMIC_RELEASE);
    }
}

static void violin_mirror_try_dispatch_async(
    IOMemoryDescriptor *mem,
    uint32_t srcW,
    uint32_t srcH,
    uint64_t srcStride,
    uint32_t doneGen)
{
    if (!gMirrorAsyncReady || !gMirrorAsyncLock || !mem) {
        return;
    }
    const uint64_t nowUs = violin_perf120_now_us();
    const bool armed = (__atomic_load_n(&gMirrorState, __ATOMIC_ACQUIRE) == 1u);
    const bool busy = (__atomic_load_n(&gMirrorAsyncBusy, __ATOMIC_ACQUIRE) != 0u);
    const bool asyncEn = (__atomic_load_n(&violin_knob_perf120_mirror_async, __ATOMIC_ACQUIRE) != 0u);

    /* Guard gMirrorPacer under gMirrorAsyncLock so live perf120.mirror_async 0->1
     * transitions across multi-worker -> single-worker flips cannot race on pacer state. */
    IOLockLock(gMirrorAsyncLock);
    violin_perf120_mirror_note_frame(&gMirrorPacer, nowUs);
    const uint64_t prevLastDisp = gMirrorPacer.last_dispatch_us;
    const uint64_t prevDispCnt = gMirrorPacer.dispatched_count;
    const bool shouldDisp = violin_perf120_mirror_should_dispatch(&gMirrorPacer, nowUs, armed, busy, asyncEn);
    if (!shouldDisp) {
        const uint64_t pacedSkips = gMirrorPacer.paced_skip_count;
        const uint64_t busySkips = gMirrorPacer.busy_skip_count;
        const uint32_t burstAct = gMirrorPacer.burst_active ? 1u : 0u;
        IOLockUnlock(gMirrorAsyncLock);
        __atomic_store_n(&violin_perf120_mirror_paced_skips, pacedSkips, __ATOMIC_RELAXED);
        __atomic_store_n(&violin_perf120_mirror_busy_skips, busySkips, __ATOMIC_RELAXED);
        __atomic_store_n(&violin_perf120_mirror_burst_active, burstAct, __ATOMIC_RELAXED);
        return;
    }

    uint32_t exp = 1u;
    if (!__atomic_compare_exchange_n(&gMirrorState, &exp, 2u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        gMirrorPacer.last_dispatch_us = prevLastDisp;
        gMirrorPacer.dispatched_count = prevDispCnt;
        const uint32_t burstAct = gMirrorPacer.burst_active ? 1u : 0u;
        IOLockUnlock(gMirrorAsyncLock);
        __atomic_store_n(&violin_perf120_mirror_burst_active, burstAct, __ATOMIC_RELAXED);
        return;
    }
    uint8_t *mdst = gMirrorDst;
    uint16_t mw = gMirrorW;
    uint16_t mh = gMirrorH;
    bool mbox = gMirrorBox && (srcW >= static_cast<uint32_t>(mw) * 2u) &&
                (srcH >= static_cast<uint32_t>(mh) * 2u);
    if (mdst == nullptr || mw == 0u || mh == 0u || mw > XR_GSC2_MAX_WIDTH || mh > XR_GSC2_MAX_HEIGHT) {
        gMirrorPacer.last_dispatch_us = prevLastDisp;
        gMirrorPacer.dispatched_count = prevDispCnt;
        __atomic_store_n(&gMirrorState, 0u, __ATOMIC_RELEASE);
        IOLockUnlock(gMirrorAsyncLock);
        return;
    }

    mem->retain();
    gMirrorAsyncMem = mem;
    gMirrorAsyncSrcW = srcW;
    gMirrorAsyncSrcH = srcH;
    gMirrorAsyncSrcStride = srcStride;
    gMirrorAsyncDst = mdst;
    gMirrorAsyncDstW = mw;
    gMirrorAsyncDstH = mh;
    gMirrorAsyncBox = mbox;
    gMirrorAsyncDoneGen = doneGen;
    __atomic_store_n(&gMirrorAsyncBusy, 1u, __ATOMIC_RELEASE);
    ++gMirrorAsyncGen;
    IOLockWakeup(gMirrorAsyncLock, &gMirrorAsyncGen, true);
    const uint64_t dispCnt = gMirrorPacer.dispatched_count;
    const uint64_t pacedSkips = gMirrorPacer.paced_skip_count;
    const uint64_t busySkips = gMirrorPacer.busy_skip_count;
    const uint32_t burstAct = gMirrorPacer.burst_active ? 1u : 0u;
    IOLockUnlock(gMirrorAsyncLock);

    __atomic_store_n(&violin_perf120_mirror_dispatches, dispCnt, __ATOMIC_RELAXED);
    __atomic_store_n(&violin_perf120_mirror_paced_skips, pacedSkips, __ATOMIC_RELAXED);
    __atomic_store_n(&violin_perf120_mirror_busy_skips, busySkips, __ATOMIC_RELAXED);
    __atomic_store_n(&violin_perf120_mirror_burst_active, burstAct, __ATOMIC_RELAXED);
}

extern "C" bool violin_dpu_early_retire_allowed(uint32_t boot_early_arg)
{
    const bool tbuAct = violin_dpu_tbu_is_active();
    const uint32_t knobEr = __atomic_load_n(&violin_knob_perf120_early_retire, __ATOMIC_ACQUIRE);
    const bool preArmWired = (&xring_mali_dpu_pre_arm != nullptr && &xring_mali_dpu_cancel_pre_arm != nullptr);
    const bool ok = violin_perf120_early_retire_allowed(boot_early_arg, tbuAct, knobEr, preArmWired);
    if (ok && tbuAct) {
        __atomic_fetch_add(&violin_perf120_early_retires, 1ULL, __ATOMIC_RELAXED);
    }
    return ok;
}

extern "C" size_t violin_perf120_format_diag(char *out, size_t cap)
{
    if (!out || cap == 0u) return 0u;
    const uint32_t stOk = __atomic_load_n(&violin_perf120_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t v2Ok = __atomic_load_n(&violin_perf120_v2_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t v21Ok = __atomic_load_n(&violin_perf120_v21_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t v22Ok = __atomic_load_n(&violin_perf120_v22_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t v23Ok = __atomic_load_n(&violin_perf120_v23_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t v24Ok = __atomic_load_n(&violin_perf120_v24_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t kEr = __atomic_load_n(&violin_knob_perf120_early_retire, __ATOMIC_ACQUIRE);
    const uint32_t kMa = __atomic_load_n(&violin_knob_perf120_mirror_async, __ATOMIC_ACQUIRE);
    const uint32_t kSd = __atomic_load_n(&violin_knob_perf120_scroll_dvfs, __ATOMIC_ACQUIRE);
    const uint32_t kTk = __atomic_load_n(&violin_knob_perf120_touch_kick, __ATOMIC_ACQUIRE);
    const uint32_t kSi = __atomic_load_n(&violin_knob_perf120_sparse_idle, __ATOMIC_ACQUIRE);
    const uint32_t kDb = __atomic_load_n(&violin_knob_perf120_deadline_boost, __ATOMIC_ACQUIRE);
    const uint32_t kUt = __atomic_load_n(&violin_knob_perf120_usb_tx_pace, __ATOMIC_ACQUIRE);
    const uint32_t kRc = __atomic_load_n(&violin_knob_perf120_tbu_recommit, __ATOMIC_ACQUIRE);
    const uint32_t kFs = __atomic_load_n(&violin_knob_perf120_fastfb_skip, __ATOMIC_ACQUIRE);
    const uint64_t erCnt = __atomic_load_n(&violin_perf120_early_retires, __ATOMIC_RELAXED);
    const uint64_t swCnt = __atomic_load_n(&violin_perf120_single_worker_flips, __ATOMIC_RELAXED);
    const uint64_t paCnt = (&xring_mali_dpu_fence_pre_arms != nullptr)
        ? __atomic_load_n(&xring_mali_dpu_fence_pre_arms, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t wtCnt = (&xring_mali_dpu_fence_waits != nullptr)
        ? __atomic_load_n(&xring_mali_dpu_fence_waits, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t lateF = __atomic_load_n(&violin_perf120_gpu_late_frames, __ATOMIC_RELAXED);
    const uint64_t missF = __atomic_load_n(&violin_perf120_gpu_miss_frames, __ATOMIC_RELAXED);
    const uint64_t rcHits = __atomic_load_n(&violin_perf120_tbu_recommit_hits, __ATOMIC_RELAXED);
    const uint64_t dynPro = __atomic_load_n(&violin_perf120_fastfb_dyn_promotes, __ATOMIC_RELAXED);
    const uint64_t fbZero = __atomic_load_n(&violin_perf120_fastfb_fallbacks_zero, __ATOMIC_RELAXED);
    const uint64_t fbBlk = __atomic_load_n(&violin_perf120_fastfb_fallbacks_blocked, __ATOMIC_RELAXED);
    const uint64_t mParCpu = (&xring_mali_v21_par_cpu_syncs != nullptr)
        ? __atomic_load_n(&xring_mali_v21_par_cpu_syncs, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t mParImp = (&xring_mali_v21_par_import_syncs != nullptr)
        ? __atomic_load_n(&xring_mali_v21_par_import_syncs, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t mParAlc = (&xring_mali_v21_par_alloc_syncs != nullptr)
        ? __atomic_load_n(&xring_mali_v21_par_alloc_syncs, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t ffSk = __atomic_load_n(&violin_perf120_fastfb_static_skips, __ATOMIC_RELAXED);
    const uint64_t ffCf = __atomic_load_n(&violin_perf120_fastfb_cached_flips, __ATOMIC_RELAXED);
    const uint64_t ffCp = __atomic_load_n(&violin_perf120_fastfb_copies, __ATOMIC_RELAXED);
    const uint64_t mDisp = __atomic_load_n(&violin_perf120_mirror_dispatches, __ATOMIC_RELAXED);
    const uint64_t mPaced = __atomic_load_n(&violin_perf120_mirror_paced_skips, __ATOMIC_RELAXED);
    const uint64_t mBusy = __atomic_load_n(&violin_perf120_mirror_busy_skips, __ATOMIC_RELAXED);
    const uint64_t mRows = __atomic_load_n(&violin_perf120_mirror_rows_flushed, __ATOMIC_RELAXED);
    const uint32_t sbAct = (&xring_pm_v8_scroll_burst_active != nullptr)
        ? __atomic_load_n(&xring_pm_v8_scroll_burst_active, __ATOMIC_RELAXED) : 0u;
    const uint64_t sbTicks = (&xring_pm_v8_scroll_burst_ticks != nullptr)
        ? __atomic_load_n(&xring_pm_v8_scroll_burst_ticks, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t pmKick = (&xring_pm_v9_touch_kicks != nullptr)
        ? __atomic_load_n(&xring_pm_v9_touch_kicks, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t pmSparse = (&xring_pm_v9_sparse_windows != nullptr)
        ? __atomic_load_n(&xring_pm_v9_sparse_windows, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t pmDl = (&xring_pm_v9_deadline_boosts != nullptr)
        ? __atomic_load_n(&xring_pm_v9_deadline_boosts, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t pmGate = (&xring_pm_v9_burst_gated != nullptr)
        ? __atomic_load_n(&xring_pm_v9_burst_gated, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t v91Hw = (&xring_pm_v91_hold_windows != nullptr)
        ? __atomic_load_n(&xring_pm_v91_hold_windows, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t v91Esc = (&xring_pm_v91_escalations != nullptr)
        ? __atomic_load_n(&xring_pm_v91_escalations, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t v91Mt = (&xring_pm_v91_mali_triggers != nullptr)
        ? __atomic_load_n(&xring_pm_v91_mali_triggers, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t v92Tb = (&xring_pm_v92_therm_backoffs != nullptr)
        ? __atomic_load_n(&xring_pm_v92_therm_backoffs, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t v92Sc = (&xring_pm_v92_sustain_caps != nullptr)
        ? __atomic_load_n(&xring_pm_v92_sustain_caps, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t osSup = (&violin_oslog_spurious_suppressed != nullptr)
        ? __atomic_load_n(&violin_oslog_spurious_suppressed, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t osClr = (&violin_oslog_stale_select_cleared != nullptr)
        ? __atomic_load_n(&violin_oslog_stale_select_cleared, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t uTrb = (&xring_dwc3_txp_trbs != nullptr)
        ? __atomic_load_n(&xring_dwc3_txp_trbs, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t uSlp = (&xring_dwc3_txp_sleeps != nullptr)
        ? __atomic_load_n(&xring_dwc3_txp_sleeps, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t uSpin = (&xring_dwc3_txp_spin_steps != nullptr)
        ? __atomic_load_n(&xring_dwc3_txp_spin_steps, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t uStall = (&xring_dwc3_txp_stall_backoffs != nullptr)
        ? __atomic_load_n(&xring_dwc3_txp_stall_backoffs, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t uIdle = (&xring_dwc3_txp_static_idle_sleeps != nullptr)
        ? __atomic_load_n(&xring_dwc3_txp_static_idle_sleeps, __ATOMIC_RELAXED) : 0ULL;
    int n = snprintf(
        out, cap,
        "[VIOLIN_PERF120] ok=%u v=%u/%u/%u/%u/%u k=(%u,%u,%u,%u,%u,%u,%u,%u,%u) "
        "dpu=(er=%llu,sw=%llu,pa=%llu,wt=%llu,lt=%llu,ms=%llu) "
        "v21=(rc=%llu,dp=%llu,fb0=%llu,fbb=%llu,ps=%llu/%llu/%llu) "
        "ff=(%llu/%llu/%llu) "
        "mir=(d=%llu,p=%llu,b=%llu,r=%llu,bs=%u) "
        "pm=(sb=%u,t=%llu,k=%llu,sp=%llu,dl=%llu,g=%llu) "
        "v91=(%llu/%llu/%llu) v92=(%llu/%llu) osl=(%llu/%llu) "
        "usb=(%llu/%llu/%llu/%llu/%llu)",
        stOk, v2Ok, v21Ok, v22Ok, v23Ok, v24Ok,
        kEr, kMa, kSd, kTk, kSi, kDb, kUt, kRc, kFs,
        static_cast<unsigned long long>(erCnt),
        static_cast<unsigned long long>(swCnt),
        static_cast<unsigned long long>(paCnt),
        static_cast<unsigned long long>(wtCnt),
        static_cast<unsigned long long>(lateF),
        static_cast<unsigned long long>(missF),
        static_cast<unsigned long long>(rcHits),
        static_cast<unsigned long long>(dynPro),
        static_cast<unsigned long long>(fbZero),
        static_cast<unsigned long long>(fbBlk),
        static_cast<unsigned long long>(mParCpu),
        static_cast<unsigned long long>(mParImp),
        static_cast<unsigned long long>(mParAlc),
        static_cast<unsigned long long>(ffSk),
        static_cast<unsigned long long>(ffCf),
        static_cast<unsigned long long>(ffCp),
        static_cast<unsigned long long>(mDisp),
        static_cast<unsigned long long>(mPaced),
        static_cast<unsigned long long>(mBusy),
        static_cast<unsigned long long>(mRows),
        __atomic_load_n(&violin_perf120_mirror_burst_active, __ATOMIC_RELAXED),
        sbAct,
        static_cast<unsigned long long>(sbTicks),
        static_cast<unsigned long long>(pmKick),
        static_cast<unsigned long long>(pmSparse),
        static_cast<unsigned long long>(pmDl),
        static_cast<unsigned long long>(pmGate),
        static_cast<unsigned long long>(v91Hw),
        static_cast<unsigned long long>(v91Esc),
        static_cast<unsigned long long>(v91Mt),
        static_cast<unsigned long long>(v92Tb),
        static_cast<unsigned long long>(v92Sc),
        static_cast<unsigned long long>(osSup),
        static_cast<unsigned long long>(osClr),
        static_cast<unsigned long long>(uTrb),
        static_cast<unsigned long long>(uSlp),
        static_cast<unsigned long long>(uSpin),
        static_cast<unsigned long long>(uStall),
        static_cast<unsigned long long>(uIdle));
    return (n > 0) ? (static_cast<size_t>(n) < cap ? static_cast<size_t>(n) : (cap - 1u)) : 0u;
}

extern "C" size_t violin_wave30_format_diag(char *out, size_t cap)
{
    if (!out || cap == 0u) return 0u;
    const uint32_t stOk = __atomic_load_n(&violin_perf120_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t v24Ok = __atomic_load_n(&violin_perf120_v24_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t kFs = __atomic_load_n(&violin_knob_perf120_fastfb_skip, __ATOMIC_ACQUIRE);
    const uint32_t kRc = __atomic_load_n(&violin_knob_perf120_tbu_recommit, __ATOMIC_ACQUIRE);
    const uint64_t ffSk = __atomic_load_n(&violin_perf120_fastfb_static_skips, __ATOMIC_RELAXED);
    const uint64_t ffCf = __atomic_load_n(&violin_perf120_fastfb_cached_flips, __ATOMIC_RELAXED);
    const uint64_t ffCp = __atomic_load_n(&violin_perf120_fastfb_copies, __ATOMIC_RELAXED);
    const uint64_t rcHits = __atomic_load_n(&violin_perf120_tbu_recommit_hits, __ATOMIC_RELAXED);
    const uint64_t fbBlk = __atomic_load_n(&violin_perf120_fastfb_fallbacks_blocked, __ATOMIC_RELAXED);
    const uint64_t mCd = (&xring_mali_v24_cd_blocks != nullptr)
        ? __atomic_load_n(&xring_mali_v24_cd_blocks, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t mNb = (&xring_mali_v24_nb_blocks != nullptr)
        ? __atomic_load_n(&xring_mali_v24_nb_blocks, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t v93Sb = (&xring_pm_v93_sub_bursts != nullptr)
        ? __atomic_load_n(&xring_pm_v93_sub_bursts, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t v93Cf = (&xring_pm_v93_cpu_floor_wins != nullptr)
        ? __atomic_load_n(&xring_pm_v93_cpu_floor_wins, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t v93Ss = (&xring_pm_v93_static_suppressed != nullptr)
        ? __atomic_load_n(&xring_pm_v93_static_suppressed, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t osSup = (&violin_oslog_spurious_suppressed != nullptr)
        ? __atomic_load_n(&violin_oslog_spurious_suppressed, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t osClr = (&violin_oslog_stale_select_cleared != nullptr)
        ? __atomic_load_n(&violin_oslog_stale_select_cleared, __ATOMIC_RELAXED) : 0ULL;
    int n = snprintf(
        out, cap,
        "[VIOLIN_WAVE30] ok=%u v24=%u fs=%u rc_k=%u tbu=(rc=%llu,fbb=%llu) "
        "ff=(sk=%llu,cf=%llu,cp=%llu) mali=(cd=%llu,nb=%llu) "
        "v93=(sb=%llu,cf=%llu,ss=%llu) oslog=(sup=%llu,clr=%llu)",
        stOk, v24Ok, kFs, kRc,
        static_cast<unsigned long long>(rcHits),
        static_cast<unsigned long long>(fbBlk),
        static_cast<unsigned long long>(ffSk),
        static_cast<unsigned long long>(ffCf),
        static_cast<unsigned long long>(ffCp),
        static_cast<unsigned long long>(mCd),
        static_cast<unsigned long long>(mNb),
        static_cast<unsigned long long>(v93Sb),
        static_cast<unsigned long long>(v93Cf),
        static_cast<unsigned long long>(v93Ss),
        static_cast<unsigned long long>(osSup),
        static_cast<unsigned long long>(osClr));
    return (n > 0) ? (static_cast<size_t>(n) < cap ? static_cast<size_t>(n) : (cap - 1u)) : 0u;
}

extern "C" size_t violin_wave30b_format_diag(char *out, size_t cap)
{
    if (!out || cap == 0u) return 0u;
    const uint32_t stOk  = __atomic_load_n(&violin_perf120_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t v25Ok = __atomic_load_n(&violin_perf120_v25_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t kV94  = __atomic_load_n(&violin_knob_perf120_v94_smooth, __ATOMIC_ACQUIRE);
    const uint32_t kPa   = __atomic_load_n(&violin_knob_perf120_mali_pa_flush, __ATOMIC_ACQUIRE);
    const uint64_t v94Sp = (&xring_pm_v94_transient_spared != nullptr)
        ? __atomic_load_n(&xring_pm_v94_transient_spared, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t v94Tl = (&xring_pm_v94_tail_wins != nullptr)
        ? __atomic_load_n(&xring_pm_v94_tail_wins, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t v94T2 = (&xring_pm_v94_tier2_wins != nullptr)
        ? __atomic_load_n(&xring_pm_v94_tier2_wins, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t v92Tb = (&xring_pm_v92_therm_backoffs != nullptr)
        ? __atomic_load_n(&xring_pm_v92_therm_backoffs, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t v92Sc = (&xring_pm_v92_sustain_caps != nullptr)
        ? __atomic_load_n(&xring_pm_v92_sustain_caps, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t mPa   = (&xring_mali_v25_pa_flushes != nullptr)
        ? __atomic_load_n(&xring_mali_v25_pa_flushes, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t mFb   = (&xring_mali_v25_pa_fallbacks != nullptr)
        ? __atomic_load_n(&xring_mali_v25_pa_fallbacks, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t mRun  = (&xring_mali_v25_run_hits != nullptr)
        ? __atomic_load_n(&xring_mali_v25_run_hits, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t mP0   = (&xring_mali_v25_pool0_jobs != nullptr)
        ? __atomic_load_n(&xring_mali_v25_pool0_jobs, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t mP1   = (&xring_mali_v25_pool1_jobs != nullptr)
        ? __atomic_load_n(&xring_mali_v25_pool1_jobs, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t mPfb  = (&xring_mali_v25_pool_fallbacks != nullptr)
        ? __atomic_load_n(&xring_mali_v25_pool_fallbacks, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t mRoP  = (&xring_mali_v25_ro_post_skips != nullptr)
        ? __atomic_load_n(&xring_mali_v25_ro_post_skips, __ATOMIC_RELAXED) : 0ULL;
    int n = snprintf(
        out, cap,
        "[VIOLIN_WAVE30B] ok=%u v25=%u k=(v94=%u,pa=%u) "
        "pm94=(sp=%llu,tl=%llu,t2=%llu,tb=%llu,sc=%llu) "
        "mali25=(pa=%llu,pafb=%llu,run=%llu,p0=%llu,p1=%llu,pfb=%llu,rop=%llu)",
        stOk, v25Ok, kV94, kPa,
        static_cast<unsigned long long>(v94Sp),
        static_cast<unsigned long long>(v94Tl),
        static_cast<unsigned long long>(v94T2),
        static_cast<unsigned long long>(v92Tb),
        static_cast<unsigned long long>(v92Sc),
        static_cast<unsigned long long>(mPa),
        static_cast<unsigned long long>(mFb),
        static_cast<unsigned long long>(mRun),
        static_cast<unsigned long long>(mP0),
        static_cast<unsigned long long>(mP1),
        static_cast<unsigned long long>(mPfb),
        static_cast<unsigned long long>(mRoP));
    return (n > 0) ? (static_cast<size_t>(n) < cap ? static_cast<size_t>(n) : (cap - 1u)) : 0u;
}

extern "C" size_t violin_wave30c_format_diag(char *out, size_t cap)
{
    if (!out || cap == 0u) return 0u;
    const uint32_t stOk  = __atomic_load_n(&violin_perf120_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t v26Ok = __atomic_load_n(&violin_perf120_v26_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t kV26  = __atomic_load_n(&violin_knob_perf120_v26_smooth, __ATOMIC_ACQUIRE);
    const uint32_t kPa   = __atomic_load_n(&violin_knob_perf120_mali_pa_flush, __ATOMIC_ACQUIRE);
    const uint64_t bbP   = (&xring_mali_v26_bb_prio_subs != nullptr)
        ? __atomic_load_n(&xring_mali_v26_bb_prio_subs, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t appP  = (&xring_mali_v26_app_prio_subs != nullptr)
        ? __atomic_load_n(&xring_mali_v26_app_prio_subs, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t evI   = (&xring_mali_v26_evict_idle_hits != nullptr)
        ? __atomic_load_n(&xring_mali_v26_evict_idle_hits, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t evB   = (&xring_mali_v26_evict_busy_hits != nullptr)
        ? __atomic_load_n(&xring_mali_v26_evict_busy_hits, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t evW   = (&xring_mali_v26_evict_wait_us_max != nullptr)
        ? __atomic_load_n(&xring_mali_v26_evict_wait_us_max, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t uPa   = (&xring_mali_v26_unmap_pa_flushes != nullptr)
        ? __atomic_load_n(&xring_mali_v26_unmap_pa_flushes, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t uFb   = (&xring_mali_v26_unmap_pa_fallbacks != nullptr)
        ? __atomic_load_n(&xring_mali_v26_unmap_pa_fallbacks, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t fOv   = (&xring_mali_v26_fence_overlap_hits != nullptr)
        ? __atomic_load_n(&xring_mali_v26_fence_overlap_hits, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t fPre  = (&xring_mali_v26_fence_pre_waits != nullptr)
        ? __atomic_load_n(&xring_mali_v26_fence_pre_waits, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t fUs   = (&xring_mali_v26_fence_overlap_us_total != nullptr)
        ? __atomic_load_n(&xring_mali_v26_fence_overlap_us_total, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t roFix = (&xring_mali_v26_ro_vma_fixes != nullptr)
        ? __atomic_load_n(&xring_mali_v26_ro_vma_fixes, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t sImp  = (&xring_mali_v26_seed_tracked_imports != nullptr)
        ? __atomic_load_n(&xring_mali_v26_seed_tracked_imports, __ATOMIC_RELAXED) : 0ULL;
    int n = snprintf(
        out, cap,
        "[VIOLIN_WAVE30C] ok=%u v26=%u k=(v26=%u,pa=%u) "
        "prio=(bb=%llu,app=%llu) ev=(idle=%llu,busy=%llu,maxus=%llu) "
        "unmap=(pa=%llu,fb=%llu) fence=(ovlp=%llu,pre=%llu,ovus=%llu) "
        "sync=(rofix=%llu,seed=%llu)",
        stOk, v26Ok, kV26, kPa,
        static_cast<unsigned long long>(bbP),
        static_cast<unsigned long long>(appP),
        static_cast<unsigned long long>(evI),
        static_cast<unsigned long long>(evB),
        static_cast<unsigned long long>(evW),
        static_cast<unsigned long long>(uPa),
        static_cast<unsigned long long>(uFb),
        static_cast<unsigned long long>(fOv),
        static_cast<unsigned long long>(fPre),
        static_cast<unsigned long long>(fUs),
        static_cast<unsigned long long>(roFix),
        static_cast<unsigned long long>(sImp));
    return (n > 0) ? (static_cast<size_t>(n) < cap ? static_cast<size_t>(n) : (cap - 1u)) : 0u;
}

extern "C" size_t violin_wave30e_format_diag(char *out, size_t cap)
{
    if (!out || cap == 0u) return 0u;
    const uint32_t stOk   = __atomic_load_n(&violin_perf120_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t v26bOk = __atomic_load_n(&violin_perf120_v26b_selftest_ok, __ATOMIC_ACQUIRE);
    const uint64_t iso    = (&xring_mali_v26b_as_isolations != nullptr)
        ? __atomic_load_n(&xring_mali_v26b_as_isolations, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t csge   = (&xring_mali_v26b_csg_fault_evicts != nullptr)
        ? __atomic_load_n(&xring_mali_v26b_csg_fault_evicts, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t rst    = (&xring_mali_v26b_gpu_resets != nullptr)
        ? __atomic_load_n(&xring_mali_v26b_gpu_resets, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t rpg    = (&xring_mali_v26b_replay_guards != nullptr)
        ? __atomic_load_n(&xring_mali_v26b_replay_guards, __ATOMIC_RELAXED) : 0ULL;
    const uint32_t las    = (&xring_mali_v26b_last_fault_as != nullptr)
        ? __atomic_load_n(&xring_mali_v26b_last_fault_as, __ATOMIC_RELAXED) : 0u;
    const uint32_t lst    = (&xring_mali_v26b_last_fault_status != nullptr)
        ? __atomic_load_n(&xring_mali_v26b_last_fault_status, __ATOMIC_RELAXED) : 0u;
    const uint64_t lva    = (&xring_mali_v26b_last_fault_addr != nullptr)
        ? __atomic_load_n(&xring_mali_v26b_last_fault_addr, __ATOMIC_RELAXED) : 0ULL;
    int n = snprintf(
        out, cap,
        "[VIOLIN_WAVE30E] ok=%u v26b=%u iso=%llu csge=%llu rst=%llu rpg=%llu last=(as=%u,st=0x%x,va=0x%llx)",
        stOk, v26bOk,
        static_cast<unsigned long long>(iso),
        static_cast<unsigned long long>(csge),
        static_cast<unsigned long long>(rst),
        static_cast<unsigned long long>(rpg),
        las, lst, static_cast<unsigned long long>(lva));
    return (n > 0) ? (static_cast<size_t>(n) < cap ? static_cast<size_t>(n) : (cap - 1u)) : 0u;
}

extern "C" size_t violin_wave30h_format_diag(char *out, size_t cap)
{
    if (!out || cap == 0u) return 0u;
    const uint32_t stOk   = __atomic_load_n(&violin_perf120_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t v27Ok  = __atomic_load_n(&violin_perf120_v27_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t pm95Ok = (&xring_pm_v95_selftest_ok != nullptr)
        ? __atomic_load_n(&xring_pm_v95_selftest_ok, __ATOMIC_ACQUIRE) : 0u;
    const uint32_t kV95   = __atomic_load_n(&violin_knob_perf120_v95_ddr, __ATOMIC_ACQUIRE);
    const uint32_t kBench = __atomic_load_n(&violin_knob_perf120_bench_opp, __ATOMIC_ACQUIRE);
    const uint32_t bAct   = (&xring_pm_v95_bench_active != nullptr)
        ? __atomic_load_n(&xring_pm_v95_bench_active, __ATOMIC_RELAXED) : 0u;
    const uint64_t cpuW   = (&xring_pm_v95_cpu_ddr_wins != nullptr)
        ? __atomic_load_n(&xring_pm_v95_cpu_ddr_wins, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t gpuW   = (&xring_pm_v95_gpu_ddr_wins != nullptr)
        ? __atomic_load_n(&xring_pm_v95_gpu_ddr_wins, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t benW   = (&xring_pm_v95_bench_wins != nullptr)
        ? __atomic_load_n(&xring_pm_v95_bench_wins, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t trips  = (&xring_pm_v95_bench_trips != nullptr)
        ? __atomic_load_n(&xring_pm_v95_bench_trips, __ATOMIC_RELAXED) : 0ULL;
    const uint64_t ty     = (&xring_pm_v95_therm_yields != nullptr)
        ? __atomic_load_n(&xring_pm_v95_therm_yields, __ATOMIC_RELAXED) : 0ULL;
    int n = snprintf(
        out, cap,
        "[VIOLIN_WAVE30H] ok=%u v27=%u pm95=%u k=(v95=%u,bopp=%u) bact=%u "
        "w=(cpu=%llu,gpu=%llu,bench=%llu,trip=%llu,ty=%llu)",
        stOk, v27Ok, pm95Ok, kV95, kBench, bAct,
        static_cast<unsigned long long>(cpuW),
        static_cast<unsigned long long>(gpuW),
        static_cast<unsigned long long>(benW),
        static_cast<unsigned long long>(trips),
        static_cast<unsigned long long>(ty));
    return (n > 0) ? (static_cast<size_t>(n) < cap ? static_cast<size_t>(n) : (cap - 1u)) : 0u;
}

static uint32_t gJobMapGen = 0;
static bool gJobMapFailed = false;
static bool gJobProducerFailed = false;
static bool gJobBlank = false;
static uint8_t *gJobDstVa = nullptr;
static uint32_t gJobDstIdx = 0u;
static ViolinFastFbStaticCache gFastFbCache = {};
static ViolinFastFbStaticAction gJobFastFbAction = VIOLIN_FASTFB_COPY_AND_FLIP;
static int32_t gJobFastFbCachedSlot = -1;
static uint64_t gJobFastFbPa0 = 0ULL;
static uint64_t gJobFastFbMemLen = 0ULL;
static uint64_t gJobFastFbMaliSeq = 0ULL;
static bool gJobFastFbCpuDirtied = false;
static ViolinDpuFlip gDpuFlip = {};
static bool gDpuFlipActive = false;
static IOMemoryMap *gDpuMap = nullptr;
static IOBufferMemoryDescriptor *gDpuBackDesc[3] = {};
static bool gDpuBackPrepared[3] = {};
static uint8_t *gDpuVa[4] = {};
static uint32_t gDpuFlips = 0;
static volatile uint32_t gDisplayBlanked = 0u;
extern "C" void violin_backlight_set_display_power(bool powered_on);
extern "C" void violin_backlight_note_blank(bool is_blank);
extern "C" void violin_backlight_note_frame(uint32_t frame_count);

bool violin_dpu_flip_required(void) { return gDpuFlipActive; }

static uint32_t violin_dpu_read(void *ctx, uint32_t off)
{
    return static_cast<volatile uint32_t *>(ctx)[off / 4u];
}
static void violin_dpu_write(void *ctx, uint32_t off, uint32_t value)
{
    static_cast<volatile uint32_t *>(ctx)[off / 4u] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
static void violin_dpu_delay(void *) { IODelay(10); }

/* =========================================================================
 * Plan C Module 0A (dpu-tbu-v2-hardening): RCH9 Built-In TBU (0xE7013100)
 * Zero-Copy Direct Scanout + GIC_SPI 236 (INTID 268) Hardware VSYNC/Latch
 * Hardening: QOS=0xD, one-shot underflow mask, sync-before-retire, guard-band
 * ========================================================================= */
static bool gTbuEnabled = true;
static bool gDpuIrqEnabled = true;
static bool gTbuReady = false;
static bool gTbuFaultTripped = false;
static bool gDpuIrqActive = false;

static IOMemoryDescriptor *gTbuTableDesc = nullptr;
static IOMemoryMap *gTbuTableMap = nullptr;
static uint64_t gTbuTablePa[VIOLIN_DPU_TBU_SLOTS] = {};
static uint32_t *gTbuTableVa[VIOLIN_DPU_TBU_SLOTS] = {};
static uint64_t *gTbuPageScratch = nullptr;
static ViolinDpuTbuCache gTbuCache = {};
static IOMemoryDescriptor *gTbuSlotMem[VIOLIN_DPU_TBU_SLOTS] = {};
static bool gTbuSlotPrepared[VIOLIN_DPU_TBU_SLOTS] = {};

static IOSimpleLock *gDpuIrqLock = nullptr;
static ViolinDpuIrqState gDpuIrqState = {};
static uint32_t gDpuLatchEvent = 0u;
static uint64_t gDpuLatchSeq = 0ULL;
static uint64_t gDpuArmedLatchSeq = 0ULL;
static uint64_t gDpuFenceArmSeq = 0ULL;
static uint64_t gDpuFencePendingSeq = 0ULL;
static uint64_t gDpuTicksPerUs = 24ULL;

static bool gDpuHasPending = false;
static bool gDpuPendingIsTbu = false;
static uint64_t gDpuPendingBase = 0ULL;
static uint32_t gDpuPendingFastFbIdx = 0u;
static bool gJobDirectTbu = false;
static int gJobTbuSlot = -1;

extern "C" bool violin_dpu_tbu_is_active(void)
{
    return gDpuFlipActive &&
           __atomic_load_n(&gTbuReady, __ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&gTbuFaultTripped, __ATOMIC_ACQUIRE) &&
           gTbuEnabled;
}

extern "C" uint64_t violin_dpu_vsync_next_deadline(uint64_t now, uint64_t fallbackNext, uint64_t interval)
{
    if (!gDpuIrqLock || !__atomic_load_n(&gDpuIrqActive, __ATOMIC_ACQUIRE)) {
        return fallbackNext;
    }
    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gDpuIrqLock);
    ViolinDpuIrqState snap = gDpuIrqState;
    IOSimpleLockUnlockEnableInterrupt(gDpuIrqLock, istate);
    return violin_dpu_vsync_compute_deadline(&snap, now, fallbackNext, interval);
}

static void violin_dpu_wait_vsync_guard_band(void)
{
    if (!gDpuIrqLock || !__atomic_load_n(&gDpuIrqActive, __ATOMIC_ACQUIRE)) {
        return;
    }
    const uint64_t now = mach_absolute_time();
    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gDpuIrqLock);
    ViolinDpuIrqState snap = gDpuIrqState;
    IOSimpleLockUnlockEnableInterrupt(gDpuIrqLock, istate);
    const uint32_t waitUs = violin_dpu_vsync_guard_wait_us(
        &snap, now, gDpuTicksPerUs, VIOLIN_DPU_VSYNC_GUARD_US);
    if (waitUs > 0u) {
        __atomic_fetch_add(&violin_dpu_vsync_guard_waits, 1ULL, __ATOMIC_RELAXED);
        IODelay(waitUs);
    }
}

static void violin_dpu_rearm_underflow_locked(void)
{
    if (!gDpuMap || !gDpuMap->getVirtualAddress()) return;
    if (!__atomic_load_n(&gDpuIrqActive, __ATOMIC_ACQUIRE)) return;
    if (violin_dpu_irq_rearm_underflow(&gDpuIrqState)) {
        void *dpuBase = reinterpret_cast<void *>(gDpuMap->getVirtualAddress());
        violin_dpu_write(dpuBase, VIOLIN_DPU_REG_ONL0_INTS, VIOLIN_DPU_ONL0_UNDERFLOW_BIT);
        violin_dpu_write(dpuBase, VIOLIN_DPU_REG_ONL0_INT_MSK, VIOLIN_DPU_ONL0_ENABLE_MASK);
        (void)violin_dpu_read(dpuBase, VIOLIN_DPU_REG_ONL0_INT_MSK);
    }
}

static void violin_dpu_onl0_isr(void *)
{
    if (!gDpuIrqLock || !gDpuMap || !gDpuMap->getVirtualAddress()) return;
    void *dpuBase = reinterpret_cast<void *>(gDpuMap->getVirtualAddress());
    const uint64_t nowTicks = mach_absolute_time();

    IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gDpuIrqLock);
    const uint32_t ints = violin_dpu_read(dpuBase, VIOLIN_DPU_REG_ONL0_INTS);
    uint32_t clr = 0u;
    bool wakeLatch = false;
    bool maskUnderflow = false;
    bool tripStorm = false;
    violin_dpu_irq_process(&gDpuIrqState, ints, nowTicks, &clr, &wakeLatch, &maskUnderflow, &tripStorm);
    if (tripStorm) {
        violin_dpu_write(dpuBase, VIOLIN_DPU_REG_ONL0_INT_MSK, 0u);
        if (clr != 0u) {
            violin_dpu_write(dpuBase, VIOLIN_DPU_REG_ONL0_INTS, clr);
        }
        (void)violin_dpu_read(dpuBase, VIOLIN_DPU_REG_ONL0_INT_MSK);
        gDpuIrqActive = false;
    } else {
        if (maskUnderflow) {
            /* Mask ONLY BIT 8 (underflow) keeping VSYNC + CFG_RDY active (Android dpu_intr_helper.c) */
            violin_dpu_write(dpuBase, VIOLIN_DPU_REG_ONL0_INT_MSK, VIOLIN_DPU_ONL0_RUN_MASK);
            (void)violin_dpu_read(dpuBase, VIOLIN_DPU_REG_ONL0_INT_MSK);
        }
        if (clr != 0u) {
            violin_dpu_write(dpuBase, VIOLIN_DPU_REG_ONL0_INTS, clr);
            (void)violin_dpu_read(dpuBase, VIOLIN_DPU_REG_ONL0_INTS); /* posting flush */
        }
    }
    uint64_t latchedFenceSeq = 0ULL;
    if (wakeLatch) {
        gDpuLatchSeq++;
        latchedFenceSeq = gDpuFencePendingSeq;
        gDpuFencePendingSeq = 0ULL;
    }
    const uint64_t vCnt = gDpuIrqState.vsync_count;
    const uint64_t lCnt = gDpuIrqState.latch_count;
    const uint64_t uCnt = gDpuIrqState.underflow_count;
    const uint64_t umCnt = gDpuIrqState.underflow_masked_count;
    const uint32_t sCnt = gDpuIrqState.storm_fallbacks;
    IOSimpleLockUnlockEnableInterrupt(gDpuIrqLock, istate);

    __atomic_store_n(&violin_dpu_hw_vsync_count, vCnt, __ATOMIC_RELAXED);
    __atomic_store_n(&violin_dpu_irq_latch_count, lCnt, __ATOMIC_RELAXED);
    __atomic_store_n(&violin_dpu_underflow_count, uCnt, __ATOMIC_RELAXED);
    __atomic_store_n(&violin_dpu_underflow_masked_count, umCnt, __ATOMIC_RELAXED);
    if (tripStorm) {
        __atomic_store_n(&violin_dpu_storm_fallbacks, sCnt, __ATOMIC_RELAXED);
        __atomic_store_n(&violin_dpu_irq_attached, 0u, __ATOMIC_RELAXED);
        (void)armcpu_spi_mask(VIOLIN_DPU_GIC_INTID, true);
    }
    if (latchedFenceSeq != 0ULL && &xring_mali_dpu_on_latch != nullptr) {
        xring_mali_dpu_on_latch(latchedFenceSeq);
    }
    if (wakeLatch) {
        __asm__ volatile("sev" ::: "memory");
        thread_wakeup(static_cast<event_t>(&gDpuLatchEvent));
    }
}

static void violin_dpu_tbu_release_slot(int slot)
{
    if (slot < 0 || slot >= static_cast<int>(VIOLIN_DPU_TBU_SLOTS)) return;
    if (gTbuSlotPrepared[slot] && gTbuSlotMem[slot]) {
        (void)gTbuSlotMem[slot]->complete(kIODirectionOut);
        gTbuSlotPrepared[slot] = false;
    }
    OSSafeReleaseNULL(gTbuSlotMem[slot]);
}

static void violin_dpu_tbu_release_all_slots(void)
{
    for (int i = 0; i < static_cast<int>(VIOLIN_DPU_TBU_SLOTS); ++i) {
        violin_dpu_tbu_release_slot(i);
    }
    violin_dpu_tbu_cache_init(&gTbuCache);
}

static void violin_dpu_tbu_init(uint64_t pa, uint64_t len)
{
    uint32_t zcArg = 1u, irqArg = 1u;
    (void)PE_parse_boot_argn("violin-dpu-zc", &zcArg, sizeof(zcArg));
    (void)PE_parse_boot_argn("violin-dpu-irq", &irqArg, sizeof(irqArg));
    gTbuEnabled = (zcArg != 0u);
    gDpuIrqEnabled = (irqArg != 0u);
    violin_dpu_tbu_cache_init(&gTbuCache);

    uint64_t oneUsTicks = 0ULL;
    nanoseconds_to_absolutetime(1000ULL, &oneUsTicks);
    gDpuTicksPerUs = (oneUsTicks > 0ULL) ? oneUsTicks : 24ULL;
    uint64_t win100msTicks = 0ULL;
    nanoseconds_to_absolutetime(100000000ULL, &win100msTicks);

    gDpuIrqLock = IOSimpleLockAlloc();
    if (gDpuIrqLock) {
        violin_dpu_irq_init(&gDpuIrqState, win100msTicks);
        if (gDpuIrqEnabled && gDpuMap && gDpuMap->getVirtualAddress()) {
            void *dpuBase = reinterpret_cast<void *>(gDpuMap->getVirtualAddress());
            /* Mask ALL ONL0 bits & W1C-clear stale status BEFORE attaching level-high INTID 268 */
            violin_dpu_write(dpuBase, VIOLIN_DPU_REG_ONL0_INT_MSK, 0u);
            violin_dpu_write(dpuBase, VIOLIN_DPU_REG_ONL0_INTS, 0xFFFFFFFFu);
            (void)violin_dpu_read(dpuBase, VIOLIN_DPU_REG_ONL0_INTS);

            uint32_t gicRd = 0u;
            uint64_t gicRtr = 0ULL;
            IOReturn attRc = armcpu_spi_attach(
                VIOLIN_DPU_GIC_INTID, false /* level-high */,
                violin_dpu_onl0_isr, nullptr, &gicRd, &gicRtr);
            if (attRc == kIOReturnSuccess) {
                IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gDpuIrqLock);
                violin_dpu_write(dpuBase, VIOLIN_DPU_REG_ONL0_INT_MSK, VIOLIN_DPU_ONL0_ENABLE_MASK);
                (void)violin_dpu_read(dpuBase, VIOLIN_DPU_REG_ONL0_INT_MSK);
                __atomic_store_n(&gDpuIrqActive, true, __ATOMIC_RELEASE);
                IOSimpleLockUnlockEnableInterrupt(gDpuIrqLock, istate);
                __atomic_store_n(&violin_dpu_irq_attached, 1u, __ATOMIC_RELEASE);
                kprintf("[VIOLIN_DPU_IRQ] INTID %u attached rd=0x%08x rtr=0x%llx msk=0x%x win=%llu\n",
                        VIOLIN_DPU_GIC_INTID, gicRd,
                        static_cast<unsigned long long>(gicRtr),
                        violin_dpu_read(dpuBase, VIOLIN_DPU_REG_ONL0_INT_MSK),
                        static_cast<unsigned long long>(win100msTicks));
            } else {
                kprintf("[VIOLIN_DPU_IRQ] armcpu_spi_attach(%u) rc=0x%x -> poll fallback\n",
                        VIOLIN_DPU_GIC_INTID, static_cast<unsigned>(attRc));
            }
        }
    }

    if (!gTbuEnabled || !gDpuMap || !gDpuMap->getVirtualAddress()) {
        kprintf("[VIOLIN_DPU_TBU] disabled (violin-dpu-zc=%u)\n", gTbuEnabled ? 1u : 0u);
        return;
    }
    if (!violin_dpu_tbu_plan_slack_tables(pa, len, gTbuTablePa)) {
        kprintf("[VIOLIN_DPU_TBU] SKIP: dpu_logo slack planning failed pa=0x%llx len=%llu\n",
                static_cast<unsigned long long>(pa), static_cast<unsigned long long>(len));
        return;
    }
    const size_t totalBytes = static_cast<size_t>(VIOLIN_DPU_TBU_SLOTS) * VIOLIN_DPU_TBU_TABLE_BYTES;
    gTbuTableDesc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(gTbuTablePa[0]),
        static_cast<IOByteCount>(totalBytes), kIODirectionInOut);
    if (!gTbuTableDesc) return;
    gTbuTableMap = gTbuTableDesc->map(kIOMapAnywhere | kIOMapWriteCombineCache);
    if (!gTbuTableMap || !gTbuTableMap->getVirtualAddress() || gTbuTableMap->getLength() < totalBytes) {
        OSSafeReleaseNULL(gTbuTableMap);
        OSSafeReleaseNULL(gTbuTableDesc);
        return;
    }
    gTbuPageScratch = static_cast<uint64_t *>(IOMallocData(VIOLIN_DPU_TBU_MAX_FB_PAGES * sizeof(uint64_t)));
    if (!gTbuPageScratch) {
        OSSafeReleaseNULL(gTbuTableMap);
        OSSafeReleaseNULL(gTbuTableDesc);
        return;
    }
    auto *baseVa = reinterpret_cast<uint8_t *>(gTbuTableMap->getVirtualAddress());
    /* kIOMapWriteCombineCache maps as ARM64 Device-GRE: NEVER use bzero()/memset() (DC ZVA traps ESR 0x96000061)
     * and NEVER call flush_dcache64(..., phys=1) on reserved dpu_logo carveout outside phystokv. */
    volatile uint64_t *zeroPtr = reinterpret_cast<volatile uint64_t *>(baseVa);
    const size_t zeroWords = totalBytes / sizeof(uint64_t);
    for (size_t i = 0u; i < zeroWords; ++i) {
        zeroPtr[i] = 0ULL;
    }
    __asm__ volatile("dsb oshst" ::: "memory");
    (void)zeroPtr[0];
    for (uint32_t i = 0u; i < VIOLIN_DPU_TBU_SLOTS; ++i) {
        gTbuTableVa[i] = reinterpret_cast<uint32_t *>(baseVa + static_cast<size_t>(i) * VIOLIN_DPU_TBU_TABLE_BYTES);
    }

    void *dpuBase = reinterpret_cast<void *>(gDpuMap->getVirtualAddress());
    violin_dpu_write(dpuBase, VIOLIN_DPU_REG_RCH9_DBG_IRQ_STATUS, 0xFFFFFFFFu);
    violin_dpu_write(dpuBase, VIOLIN_DPU_REG_RCH9_TBU_UPDATE_EN, VIOLIN_DPU_TBU_VSYNC_UPDATE_EN_BIT);
    __atomic_store_n(&gTbuReady, true, __ATOMIC_RELEASE);
    __atomic_store_n(&violin_dpu_tbu_ready, 1u, __ATOMIC_RELEASE);
    kprintf("[VIOLIN_DPU_TBU] READY v2 zc=1 qos=0x%x tables=0x%llx..0x%llx tbu_upd=0x%x tbu_en_cfg=0x%x\n",
            VIOLIN_DPU_TBU_QOS,
            static_cast<unsigned long long>(gTbuTablePa[0]),
            static_cast<unsigned long long>(gTbuTablePa[VIOLIN_DPU_TBU_SLOTS - 1u] + VIOLIN_DPU_TBU_TABLE_BYTES),
            violin_dpu_read(dpuBase, VIOLIN_DPU_REG_RCH9_TBU_UPDATE_EN),
            violin_dpu_tbu_encode_en_linear());
}

static bool violin_dpu_wait_latch_hw(uint64_t expectedBase, uint32_t timeoutMs)
{
    ViolinDpuIo io = gDpuFlip.io;
    uint64_t hardDeadline = 0ULL;
    clock_interval_to_deadline(timeoutMs, kMillisecondScale, &hardDeadline);

    while (true) {
        if ((io.read(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_UPDT) & 9u) == 0u &&
            violin_dpu_base(io) == expectedBase) {
            return true;
        }
        uint64_t now = mach_absolute_time();
        if (now >= hardDeadline) {
            return false;
        }
        const bool irqNow = gDpuIrqLock != nullptr && __atomic_load_n(&gDpuIrqActive, __ATOMIC_ACQUIRE);
        uint64_t sliceDeadline = 0ULL;
        if (irqNow) {
            clock_interval_to_deadline(4u, kMillisecondScale, &sliceDeadline);
        } else {
            clock_interval_to_deadline(200u, kMicrosecondScale, &sliceDeadline);
        }
        if (sliceDeadline > hardDeadline) sliceDeadline = hardDeadline;

        (void)assert_wait_deadline(static_cast<event_t>(&gDpuLatchEvent), THREAD_UNINT, sliceDeadline);
        if (irqNow) {
            IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gDpuIrqLock);
            bool already = (gDpuLatchSeq != gDpuArmedLatchSeq) ||
                           ((io.read(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_UPDT) & 9u) == 0u &&
                            violin_dpu_base(io) == expectedBase);
            IOSimpleLockUnlockEnableInterrupt(gDpuIrqLock, istate);
            if (already) {
                clear_wait(current_thread(), THREAD_AWAKENED);
                continue;
            }
        }
        (void)thread_block(THREAD_CONTINUE_NULL);
    }
}

static void violin_dpu_tbu_recover_to_fastfb(uint32_t dbgRaw, bool latched)
{
    __atomic_store_n(&gTbuFaultTripped, true, __ATOMIC_RELEASE);
    __atomic_fetch_add(&violin_dpu_tbu_faults, 1u, __ATOMIC_RELAXED);
    ViolinDpuIo io = gDpuFlip.io;
    kprintf("[VIOLIN_DPU_TBU] FAULT latched=%u dbg=0x%x base=0x%llx -> fallback to 4-buf FastFB\n",
            latched ? 1u : 0u, dbgRaw, static_cast<unsigned long long>(violin_dpu_base(io)));

    const uint64_t safePa = gDpuFlip.pa[0];
    violin_dpu_wait_vsync_guard_band();
    if (gDpuIrqLock) {
        IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gDpuIrqLock);
        gDpuArmedLatchSeq = gDpuLatchSeq;
        violin_dpu_rearm_underflow_locked();
        IOSimpleLockUnlockEnableInterrupt(gDpuIrqLock, istate);
    }
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_TBU_EN, 0u);
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_BASE0_LOW, static_cast<uint32_t>(safePa));
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_BASE0_HIGH, static_cast<uint32_t>(safePa >> 32));
    io.write(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_EN, io.read(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_EN) | 1u);
    io.write(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_UPDT, io.read(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_UPDT) | 1u);
    (void)violin_dpu_wait_latch_hw(safePa, 30u);

    if (gDpuIrqLock) {
        IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gDpuIrqLock);
        gDpuFencePendingSeq = 0ULL;
        IOSimpleLockUnlockEnableInterrupt(gDpuIrqLock, istate);
    } else {
        gDpuFencePendingSeq = 0ULL;
    }
    if (&xring_mali_dpu_clear_pins != nullptr) {
        xring_mali_dpu_clear_pins();
    }
    gDpuFlip.front = 0u;
    gDpuFlip.queued = 0u;
    gDpuFlip.pending = false;
    gDpuHasPending = false;
    gDpuPendingIsTbu = false;
    violin_dpu_tbu_release_all_slots();
}

static bool violin_dpu_drain_pending_v6(void)
{
    if (!gDpuHasPending) return true;
    ViolinDpuIo io = gDpuFlip.io;
    const bool latched = violin_dpu_wait_latch_hw(gDpuPendingBase, 25u);
    const uint32_t dbgRaw = io.read(io.ctx, VIOLIN_DPU_REG_RCH9_DBG_IRQ_RAW);
    if (!latched || (gDpuPendingIsTbu && violin_dpu_rdma_dbg_has_fault(dbgRaw))) {
        if (gDpuPendingIsTbu) {
            violin_dpu_tbu_recover_to_fastfb(dbgRaw, latched);
            return true;
        }
        gDpuFlip.fault = true;
        gDpuHasPending = false;
        return false;
    }
    /* Ensure Mali scanout fence promotes even if poll-fallback ran ahead of ONL0 ISR */
    uint64_t remFenceSeq = 0ULL;
    if (gDpuIrqLock) {
        IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gDpuIrqLock);
        remFenceSeq = gDpuFencePendingSeq;
        gDpuFencePendingSeq = 0ULL;
        IOSimpleLockUnlockEnableInterrupt(gDpuIrqLock, istate);
    } else {
        remFenceSeq = gDpuFencePendingSeq;
        gDpuFencePendingSeq = 0ULL;
    }
    if (remFenceSeq != 0ULL && &xring_mali_dpu_on_latch != nullptr) {
        xring_mali_dpu_on_latch(remFenceSeq);
    }
    int unpinned = -1;
    violin_dpu_tbu_cache_on_latch(&gTbuCache, &unpinned);
    if (!gDpuPendingIsTbu) {
        gDpuFlip.front = gDpuPendingFastFbIdx;
        gDpuFlip.pending = false;
    }
    gDpuHasPending = false;
    return true;
}

static bool violin_dpu_prepare_tbu_slot(IOMemoryDescriptor *mem, uint64_t pa0, uint64_t memLen,
                                        uint64_t maliSeq, int *slotOut)
{
    if (!gTbuReady || gTbuFaultTripped || !mem || !gTbuPageScratch || !slotOut) return false;
    int slot = -1;
    bool hit = false;
    void *evicted = nullptr;
    if (!violin_dpu_tbu_cache_lookup_or_alloc(&gTbuCache, mem, pa0, memLen, &slot, &hit, &evicted)) {
        return false;
    }
    if (hit) {
        violin_dpu_tbu_cache_note_hit_seq(&gTbuCache, slot, maliSeq);
        __atomic_store_n(&violin_dpu_tbu_cache_hits, gTbuCache.hits, __ATOMIC_RELAXED);
        *slotOut = slot;
        return true;
    }
    /* Evict old unpinned slot descriptor safely */
    if (evicted != nullptr || gTbuSlotMem[slot] != nullptr) {
        violin_dpu_tbu_release_slot(slot);
    }
    if (mem->prepare(kIODirectionOut) != kIOReturnSuccess) {
        return false;
    }
    uint32_t pageCount = 0u;
    const uint64_t needBytes = VIOLIN_DPU_PANEL_BYTES;
    bool ok = true;
    for (IOByteCount off = 0u; off < needBytes && ok;) {
        IOByteCount segLen = 0u;
        const addr64_t segPa = mem->getPhysicalSegment(off, &segLen, kIOMemoryMapperNone);
        if (!segPa || (segPa & 0xFFFu) != 0u || segLen == 0u) {
            ok = false;
            break;
        }
        IOByteCount remain = needBytes - off;
        IOByteCount take = (segLen < remain) ? segLen : remain;
        for (IOByteCount at = 0u; at < take; at += 4096u) {
            if (pageCount >= VIOLIN_DPU_TBU_MAX_FB_PAGES) {
                ok = false;
                break;
            }
            gTbuPageScratch[pageCount++] = segPa + at;
        }
        off += take;
    }
    uint32_t written = 0u;
    if (ok) {
        ok = violin_dpu_tbu_fill_pfn_table(
            gTbuTableVa[slot], VIOLIN_DPU_TBU_TABLE_ENTRIES,
            gTbuPageScratch, pageCount, &written);
    }
    if (!ok) {
        (void)mem->complete(kIODirectionOut);
        return false;
    }
    __asm__ volatile("dsb oshst" ::: "memory");
    mem->retain();
    gTbuSlotMem[slot] = mem;
    gTbuSlotPrepared[slot] = true;
    violin_dpu_tbu_cache_commit_fill(&gTbuCache, slot, mem, pa0, memLen, maliSeq);
    __atomic_store_n(&violin_dpu_tbu_cache_misses, gTbuCache.misses, __ATOMIC_RELAXED);
    *slotOut = slot;
    return true;
}

static bool violin_dpu_commit_tbu_v6(int slot)
{
    if (!gDpuFlipActive || gDpuFlip.fault || gTbuFaultTripped ||
        slot < 0 || slot >= static_cast<int>(VIOLIN_DPU_TBU_SLOTS)) {
        return false;
    }
    if (!violin_dpu_drain_pending_v6()) return false;
    if (gTbuFaultTripped) return false;

    /* DPU-4: Avoid straddling a hardware VSYNC shadow-latch boundary across direct-MMIO writes */
    violin_dpu_wait_vsync_guard_band();

    ViolinDpuIo io = gDpuFlip.io;
    const uint32_t slotIova = gTbuCache.slots[slot].iova;
    const uint64_t slotPa0 = gTbuCache.slots[slot].pa0;
    const uint64_t tlbPa = gTbuTablePa[slot];
    if (!__atomic_load_n(&gDpuIrqActive, __ATOMIC_ACQUIRE)) {
        io.write(io.ctx, VIOLIN_DPU_REG_ONL0_INTS, VIOLIN_DPU_ONL0_ENABLE_MASK);
    }
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_TBU_UPDATE_EN, VIOLIN_DPU_TBU_VSYNC_UPDATE_EN_BIT);
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_TBU_BASE0_LOW, static_cast<uint32_t>(tlbPa & 0xFFFFFFFFULL));
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_TBU_BASE0_HIGH, static_cast<uint32_t>((tlbPa >> 32) & 0xFFFULL));
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_TBU_VA0, slotIova >> 12);
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_TBU_SIZE0, VIOLIN_DPU_TBU_SIZE0_MAX);
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_TBU_EN, violin_dpu_tbu_encode_en_linear());
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_BASE0_LOW, slotIova);
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_BASE0_HIGH, 0u);
    io.write(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_EN, io.read(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_EN) | 1u);
    /* Plan C v7: Atomically arm Mali hardware scanout fence + trigger SCENE0_CFG_UPDT under gDpuIrqLock
     * so ONL0 CFG_RDY_CLR ISR can NEVER overtake arm_pending(), enabling zero-stall triple-buffer async return! */
    if (gDpuIrqLock) {
        IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gDpuIrqLock);
        gDpuArmedLatchSeq = gDpuLatchSeq;
        violin_dpu_rearm_underflow_locked();
        const uint64_t armSeq = ++gDpuFenceArmSeq;
        gDpuFencePendingSeq = armSeq;
        if (&xring_mali_dpu_arm_pending != nullptr) {
            xring_mali_dpu_arm_pending(slotPa0, armSeq);
        }
        io.write(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_UPDT, io.read(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_UPDT) | 1u);
        IOSimpleLockUnlockEnableInterrupt(gDpuIrqLock, istate);
    } else {
        const uint64_t armSeq = ++gDpuFenceArmSeq;
        gDpuFencePendingSeq = armSeq;
        if (&xring_mali_dpu_arm_pending != nullptr) {
            xring_mali_dpu_arm_pending(slotPa0, armSeq);
        }
        io.write(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_UPDT, io.read(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_UPDT) | 1u);
    }

    violin_dpu_tbu_cache_set_pending(&gTbuCache, slot);
    gDpuPendingBase = static_cast<uint64_t>(slotIova);
    gDpuPendingIsTbu = true;
    gDpuHasPending = true;
    __atomic_fetch_add(&violin_dpu_tbu_flips, 1ULL, __ATOMIC_RELAXED);

    /* Plan C v7: Return asynchronously! Both shown_pa and pending_pa are hardware-fenced inside
     * XringMaliCsf::beginScanoutWrite() until CFG_RDY_CLR ISR latches, eliminating the 4.5-8.7 ms
     * synchronous stall on triple-buffer swapchains while preserving 0% front-buffer corruption! */
    return true;
}

static uint32_t violin_dpu_safe_write_index(const ViolinDpuFlip *s)
{
    const uint32_t idx = violin_dpu_flip_next_index(s);
    if (!s || s->count < 3u) return idx;
    if (s->pending && (idx == s->front || idx == s->queued)) {
        for (uint32_t step = 0u; step < s->count; ++step) {
            const uint32_t cand = (s->queued + 1u + step) % s->count;
            if (cand != s->front && cand != s->queued) {
                return cand;
            }
        }
    }
    return idx;
}

static bool violin_dpu_commit_fastfb_slot_v6(uint32_t targetIdx, bool isBlank)
{
    if (!gDpuFlipActive || gDpuFlip.fault) return false;
    if (!violin_dpu_drain_pending_v6()) return false;

    violin_dpu_wait_vsync_guard_band();

    ViolinDpuIo io = gDpuFlip.io;
    const uint32_t nextIdx = (targetIdx < gDpuFlip.count) ? targetIdx : violin_dpu_flip_next_index(&gDpuFlip);
    const uint64_t target = gDpuFlip.pa[nextIdx];
    if (!__atomic_load_n(&gDpuIrqActive, __ATOMIC_ACQUIRE)) {
        if (io.read(io.ctx, VIOLIN_DPU_REG_ONL0_INT_RAW) & VIOLIN_DPU_ONL0_UNDERFLOW_BIT) {
            ++gDpuFlip.underflows;
        }
        io.write(io.ctx, VIOLIN_DPU_REG_ONL0_INTS, VIOLIN_DPU_ONL0_ENABLE_MASK);
    }
    /* Disarm TBU atomically at VSYNC when returning to static/FastFB physical buffer */
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_TBU_EN, 0u);
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_BASE0_LOW, static_cast<uint32_t>(target));
    io.write(io.ctx, VIOLIN_DPU_REG_RCH9_BASE0_HIGH, static_cast<uint32_t>(target >> 32));
    io.write(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_EN, io.read(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_EN) | 1u);
    if (gDpuIrqLock) {
        IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gDpuIrqLock);
        gDpuArmedLatchSeq = gDpuLatchSeq;
        violin_dpu_rearm_underflow_locked();
        const uint64_t armSeq = ++gDpuFenceArmSeq;
        gDpuFencePendingSeq = armSeq;
        if (&xring_mali_dpu_arm_pending != nullptr) {
            xring_mali_dpu_arm_pending(0ULL, armSeq);
        }
        io.write(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_UPDT, io.read(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_UPDT) | 1u);
        IOSimpleLockUnlockEnableInterrupt(gDpuIrqLock, istate);
    } else {
        const uint64_t armSeq = ++gDpuFenceArmSeq;
        gDpuFencePendingSeq = armSeq;
        if (&xring_mali_dpu_arm_pending != nullptr) {
            xring_mali_dpu_arm_pending(0ULL, armSeq);
        }
        io.write(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_UPDT, io.read(io.ctx, VIOLIN_DPU_REG_SCENE0_CFG_UPDT) | 1u);
    }

    gDpuFlip.queued = nextIdx;
    gDpuFlip.pending = true;
    violin_dpu_tbu_cache_set_pending_fastfb(&gTbuCache);
    gDpuPendingBase = target;
    gDpuPendingIsTbu = false;
    gDpuPendingFastFbIdx = nextIdx;
    gDpuHasPending = true;

    if (isBlank) {
        /* Synchronously drain blank latch so all retained TBU IOSurfaces are released before sleep */
        if (!violin_dpu_drain_pending_v6()) return false;
        if (&xring_mali_dpu_clear_pins != nullptr) {
            xring_mali_dpu_clear_pins();
        }
        violin_dpu_tbu_release_all_slots();
    }
    return true;
}


static void violin_dpu_flip_init_mapping(uint64_t pa, uint64_t len)
{
    unsigned enabled = 0u, qemu = 0u;
    PE_parse_boot_argn("violin-dpu-flip", &enabled, sizeof(enabled));
    PE_parse_boot_argn("violin_qemu", &qemu, sizeof(qemu));
    if (enabled != 1u || qemu != 0u) return;
#if !defined(VIOLIN_DPU_FLIP_GATE)
    kprintf("[VIOLIN_DPU_FLIP] BLOCKED: build lacks CPU fallback guard\n");
    return;
#endif
    IODeviceMemory *mem = IODeviceMemory::withRange(0xE7000000ULL, 0x19000ULL);
    if (!mem) return;
    gDpuMap = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    if (!gDpuMap || !gDpuMap->getVirtualAddress() || gDpuMap->getLength() < 0x18008ULL) goto fail;
    {
        ViolinDpuIo io = {reinterpret_cast<void *>(gDpuMap->getVirtualAddress()),
                         violin_dpu_read, violin_dpu_write, violin_dpu_delay};
        const uint64_t allocLen = (len + 0x3fffULL) & ~0x3fffULL;
        IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                            static_cast<IOOptionBits>(kIOMapWriteCombineCache);
        gDpuBackDesc[0] = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, opts, allocLen, ((1ULL << 40)-1ULL) & ~0x3fffULL);
        if (!gDpuBackDesc[0] || gDpuBackDesc[0]->prepare() != kIOReturnSuccess) goto fail;
        gDpuBackPrepared[0] = true;
        IOByteCount segLen = 0;
        const uint64_t back1 = gDpuBackDesc[0]->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
        if (segLen < allocLen || !gDpuBackDesc[0]->getBytesNoCopy()) goto fail;
        uint64_t backs[3] = { back1, 0ULL, 0ULL };
        for (unsigned bi = 1u; bi < 3u; ++bi) {
            gDpuBackDesc[bi] = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
                kernel_task, opts, allocLen, ((1ULL << 40)-1ULL) & ~0x3fffULL);
            if (gDpuBackDesc[bi] && gDpuBackDesc[bi]->prepare() == kIOReturnSuccess) {
                gDpuBackPrepared[bi] = true;
                IOByteCount sl = 0;
                uint64_t bpa = gDpuBackDesc[bi]->getPhysicalSegment(0, &sl, kIOMemoryMapperNone);
                if (sl >= allocLen && gDpuBackDesc[bi]->getBytesNoCopy() && bpa != backs[0] && bpa != backs[1]) {
                    backs[bi] = bpa;
                } else {
                    (void)gDpuBackDesc[bi]->complete();
                    gDpuBackPrepared[bi] = false;
                    OSSafeReleaseNULL(gDpuBackDesc[bi]);
                    break;
                }
            } else {
                OSSafeReleaseNULL(gDpuBackDesc[bi]);
                break;
            }
        }
        kprintf("[VIOLIN_DPU_FLIP] preflight ctl=0x%x mode=0x%x cfg=0x%x raw=0x%x base=0x%llx\n",
                io.read(io.ctx, 0x130dc), io.read(io.ctx, 0x13000),
                io.read(io.ctx, 0x308), io.read(io.ctx, 0x748),
                static_cast<unsigned long long>(violin_dpu_base(io)));
        if (!violin_dpu_flip_init_n(&gDpuFlip, io, pa, backs[0], backs[1], backs[2], len,
                                    static_cast<uint32_t>(gViolinGopStride))) goto fail;
        gDpuVa[0] = gViolinWcVa;
        gDpuVa[1] = static_cast<uint8_t *>(gDpuBackDesc[0]->getBytesNoCopy());
        gDpuVa[2] = backs[1] ? static_cast<uint8_t *>(gDpuBackDesc[1]->getBytesNoCopy()) : nullptr;
        gDpuVa[3] = backs[2] ? static_cast<uint8_t *>(gDpuBackDesc[2]->getBytesNoCopy()) : nullptr;
        gDpuFlipActive = true;
        kprintf("[VIOLIN_DPU_FLIP] READY count=%u front=0x%llx b1=0x%llx b2=0x%llx b3=0x%llx bytes=%llu\n",
                gDpuFlip.count, static_cast<unsigned long long>(pa),
                static_cast<unsigned long long>(backs[0]), static_cast<unsigned long long>(backs[1]),
                static_cast<unsigned long long>(backs[2]), static_cast<unsigned long long>(len));
        kprintf("[VIOLIN_DPU_QOS] rch9 b8=0x%x bc=0x%x c0=0x%x c4=0x%x c8=0x%x\n",
                io.read(io.ctx, 0x130b8), io.read(io.ctx, 0x130bc),
                io.read(io.ctx, 0x130c0), io.read(io.ctx, 0x130c4), io.read(io.ctx, 0x130c8));
        violin_dpu_tbu_init(pa, len);
        return;
    }
fail:
    kprintf("[VIOLIN_DPU_FLIP] BLOCKED: scanout preconditions or mapping; no register writes\n");
    for (unsigned bi = 0u; bi < 3u; ++bi) {
        if (gDpuBackPrepared[bi]) {
            (void)gDpuBackDesc[bi]->complete();
            gDpuBackPrepared[bi] = false;
        }
        OSSafeReleaseNULL(gDpuBackDesc[bi]);
    }
    OSSafeReleaseNULL(gDpuMap);
}

static inline uint64_t readCntpct(void)
{
    uint64_t v = 0;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(v));
    return v;
}

void native_legacy_copy_timing_observed(uint64_t ticks, uint64_t bytes);

static void violin_fastfb_worker(void *arg, wait_result_t)
{
    const uint32_t idx = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg));
    uint32_t myGen = 0;

    for (;;) {
        IOLockLock(gFastFbLock);
        if (idx == 0u) {
            while (gFastFbGen0 == myGen) {
                IOLockSleep(gFastFbLock, &gFastFbGen0, THREAD_UNINT);
            }
            myGen = gFastFbGen0;
        } else {
            while (gFastFbGenAux == myGen) {
                IOLockSleep(gFastFbLock, &gFastFbGenAux, THREAD_UNINT);
            }
            myGen = gFastFbGenAux;
        }
        const uint32_t mapToken = gFastFbGen;
        const bool singleWorker = gJobSingleWorker;
        IOMemoryDescriptor *mem = gJobMemory;
        const uint64_t srcStride = gJobSrcStride;
        const uint32_t width = gJobWidth;
        const uint32_t height = gJobHeight;
        uint32_t nworkers = singleWorker ? 1u : gFastFbWorkers;
        uint8_t *dstVa = gJobDstVa;
        const uint32_t dstIdx = gJobDstIdx;
        const bool blank = gJobBlank;
        const bool maliRead = gMaliScanout && !blank;
        IOLockUnlock(gFastFbLock);

        bool failed = false;
        const uint8_t *srcVa = nullptr;

        if (idx == 0u) {
            const bool ready = !maliRead || xring_mali_scanout_read_wait();
            const uint64_t maliSeq = (maliRead && ready && &xring_mali_scanout_last_seq != nullptr)
                ? xring_mali_scanout_last_seq() : 0ULL;
            const bool lastIsBbGpu = (maliRead && ready && &xring_mali_scanout_last_is_backboardd_gpu != nullptr)
                ? xring_mali_scanout_last_is_backboardd_gpu() : false;
            gJobWaitEndTicks = readCntpct();
            uint64_t need = srcStride * static_cast<uint64_t>(height);
            bool directTbu = false;
            int tbuSlot = -1;
            uint64_t pa0 = 0ULL;
            uint64_t memLen = 0ULL;
            if (ready && mem && !blank) {
                IOByteCount seg0 = 0u;
                pa0 = static_cast<uint64_t>(mem->getPhysicalSegment(0, &seg0, kIOMemoryMapperNone));
                memLen = static_cast<uint64_t>(mem->getLength());
            }
            if (ready && mem && !blank && gDpuFlipActive && gTbuReady && !gTbuFaultTripped) {
                const uint64_t prevSeq = violin_dpu_tbu_cache_peek_mali_seq(&gTbuCache, mem, pa0, memLen);
                const uint32_t knobRc = __atomic_load_n(&violin_knob_perf120_tbu_recommit, __ATOMIC_RELAXED);
                const violin_tbu_elig_v21_t elig = (pa0 != 0ULL)
                    ? violin_dpu_tbu_frame_eligible_v21(
                          gTbuEnabled, gTbuFaultTripped, blank, width, height, srcStride, memLen, 1u,
                          maliSeq, prevSeq, lastIsBbGpu, knobRc)
                    : VIOLIN_TBU_ELIG_FALLBACK_GEOM;
                if (violin_tbu_elig_is_direct(elig)) {
                    directTbu = violin_dpu_prepare_tbu_slot(mem, pa0, memLen, maliSeq, &tbuSlot);
                    if (directTbu && elig == VIOLIN_TBU_ELIG_RECOMMIT_GPU_FRAME) {
                        __atomic_fetch_add(&violin_perf120_tbu_recommit_hits, 1ULL, __ATOMIC_RELAXED);
                    }
                } else if (elig == VIOLIN_TBU_ELIG_FALLBACK_MALI_ZERO) {
                    __atomic_fetch_add(&violin_perf120_fastfb_fallbacks_zero, 1ULL, __ATOMIC_RELAXED);
                } else if (elig == VIOLIN_TBU_ELIG_FALLBACK_RECOMMIT_BLOCKED) {
                    __atomic_fetch_add(&violin_perf120_fastfb_fallbacks_blocked, 1ULL, __ATOMIC_RELAXED);
                }
            }
            const bool lastCpuDirtied = (maliRead && ready && &xring_mali_scanout_last_cpu_dirtied != nullptr)
                ? xring_mali_scanout_last_cpu_dirtied() : false;
            ViolinFastFbStaticAction fastfbAction = VIOLIN_FASTFB_COPY_AND_FLIP;
            int32_t fastfbCachedSlot = -1;
            if (!directTbu && ready && mem && !blank && gDpuFlipActive && !gDpuFlip.fault) {
                const uint32_t knobSkip = __atomic_load_n(&violin_knob_perf120_fastfb_skip, __ATOMIC_ACQUIRE);
                fastfbAction = violin_fastfb_static_decide(
                    &gFastFbCache, knobSkip, ready, blank, gDpuFlipActive, gDpuFlip.fault,
                    gDpuFlip.count, mem, pa0, memLen, maliSeq, lastCpuDirtied,
                    width, height, srcStride,
                    gDpuHasPending, gDpuPendingIsTbu, gDpuPendingFastFbIdx,
                    (gTbuCache.shown_slot >= 0), gDpuFlip.front,
                    &fastfbCachedSlot);
                if (fastfbAction == VIOLIN_FASTFB_FLIP_CACHED_ZERO_COPY && gDpuFlip.count < 3u && gDpuHasPending) {
                    fastfbAction = VIOLIN_FASTFB_COPY_AND_FLIP;
                    fastfbCachedSlot = -1;
                }
            }
            const bool noCopyPath = directTbu || violin_fastfb_action_skips_copy(fastfbAction);
            if (!noCopyPath && gDpuFlipActive) {
                violin_fastfb_static_invalidate_slot(&gFastFbCache, dstIdx);
            }
            const bool asyncMirrorOn = gMirrorAsyncReady && (__atomic_load_n(&violin_knob_perf120_mirror_async, __ATOMIC_ACQUIRE) != 0u);
            const bool needSyncMirror = noCopyPath && !asyncMirrorOn && (__atomic_load_n(&gMirrorState, __ATOMIC_ACQUIRE) == 1u);
            IOMemoryMap *smap = nullptr;
            if (ready && mem && (!noCopyPath || needSyncMirror)) {
                smap = violin_fastfb_acquire_src_map(mem, need);
            }
            if (!blank && !noCopyPath && (!smap || !smap->getVirtualAddress() || smap->getLength() < need)) {
                OSSafeReleaseNULL(smap);
                failed = true;
            } else if (smap && smap->getVirtualAddress() && smap->getLength() >= need) {
                srcVa = reinterpret_cast<const uint8_t *>(smap->getVirtualAddress());
            } else {
                OSSafeReleaseNULL(smap);
            }
            bool mirrorActive = false;
            if (!failed && !blank && srcVa != nullptr && (!noCopyPath || !asyncMirrorOn)) {
                uint32_t exp = 1u;
                if (__atomic_compare_exchange_n(&gMirrorState, &exp, 2u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                    uint8_t *mdst = gMirrorDst;
                    uint16_t mw = gMirrorW;
                    uint16_t mh = gMirrorH;
                    bool mbox = gMirrorBox && (width >= static_cast<uint32_t>(mw) * 2u) &&
                                (height >= static_cast<uint32_t>(mh) * 2u);
                    if (mdst != nullptr && mw > 0u && mh > 0u && mw <= XR_GSC2_MAX_WIDTH && mh <= XR_GSC2_MAX_HEIGHT) {
                        xr_gsc_build_col_map(width, mw, mbox, gJobMirrorColX);
                        gJobMirrorDst = mdst;
                        gJobMirrorW = mw;
                        gJobMirrorH = mh;
                        gJobMirrorBox = mbox;
                        mirrorActive = true;
                    } else {
                        __atomic_store_n(&gMirrorState, 0u, __ATOMIC_RELEASE);
                    }
                }
            }
            if (singleWorker && violin_fastfb_should_promote_workers(
                    singleWorker, failed, noCopyPath, mirrorActive, gFastFbWorkers)) {
                IOLockLock(gFastFbLock);
                gJobSrcMap = smap;
                gJobSrcVa = srcVa;
                gJobMapFailed = failed;
                gJobProducerFailed = !ready;
                gJobMirrorActive = mirrorActive;
                gJobDirectTbu = directTbu;
                gJobTbuSlot = tbuSlot;
                gJobFastFbAction = fastfbAction;
                gJobFastFbCachedSlot = fastfbCachedSlot;
                gJobFastFbPa0 = pa0;
                gJobFastFbMemLen = memLen;
                gJobFastFbMaliSeq = maliSeq;
                gJobFastFbCpuDirtied = lastCpuDirtied;
                gJobSingleWorker = false;
                gFastFbRemaining = gFastFbWorkers;
                gJobMapGen = mapToken;
                ++gFastFbGenAux;
                IOLockWakeup(gFastFbLock, &gFastFbGenAux, false);
                IOLockUnlock(gFastFbLock);
                nworkers = gFastFbWorkers;
                __atomic_fetch_add(&violin_perf120_fastfb_dyn_promotes, 1ULL, __ATOMIC_RELAXED);
            } else if (singleWorker) {
                gJobSrcMap = smap;
                gJobSrcVa = srcVa;
                gJobMapFailed = failed;
                gJobProducerFailed = !ready;
                gJobMirrorActive = mirrorActive;
                gJobDirectTbu = directTbu;
                gJobTbuSlot = tbuSlot;
                gJobFastFbAction = fastfbAction;
                gJobFastFbCachedSlot = fastfbCachedSlot;
                gJobFastFbPa0 = pa0;
                gJobFastFbMemLen = memLen;
                gJobFastFbMaliSeq = maliSeq;
                gJobFastFbCpuDirtied = lastCpuDirtied;
            } else {
                IOLockLock(gFastFbLock);
                gJobSrcMap = smap;
                gJobSrcVa = srcVa;
                gJobMapFailed = failed;
                gJobProducerFailed = !ready;
                gJobMirrorActive = mirrorActive;
                gJobDirectTbu = directTbu;
                gJobTbuSlot = tbuSlot;
                gJobFastFbAction = fastfbAction;
                gJobFastFbCachedSlot = fastfbCachedSlot;
                gJobFastFbPa0 = pa0;
                gJobFastFbMemLen = memLen;
                gJobFastFbMaliSeq = maliSeq;
                gJobFastFbCpuDirtied = lastCpuDirtied;
                gJobMapGen = mapToken;
                IOLockWakeup(gFastFbLock, &gJobMapGen, false);
                IOLockUnlock(gFastFbLock);
            }
        } else {
            IOLockLock(gFastFbLock);
            while (gJobMapGen != mapToken) {
                IOLockSleep(gFastFbLock, &gJobMapGen, THREAD_UNINT);
            }
            failed = gJobMapFailed;
            srcVa = gJobSrcVa;
            IOLockUnlock(gFastFbLock);
        }

        const bool isDirectTbu = gJobDirectTbu;
        const int directSlot = gJobTbuSlot;
        const ViolinFastFbStaticAction jobFfAct = gJobFastFbAction;
        const int32_t jobFfSlot = gJobFastFbCachedSlot;
        const bool isSkipCopy = !isDirectTbu && violin_fastfb_action_skips_copy(jobFfAct);
        const bool isSkipNoFlip = !isDirectTbu && violin_fastfb_action_skips_flip(jobFfAct);
        const bool isNoCopy = isDirectTbu || isSkipCopy;
        if (!failed && ((blank || srcVa != nullptr) && (!isNoCopy || gJobMirrorActive)) && gViolinWcVa != nullptr) {
            struct ViolinFbBand bands[VIOLIN_FASTFB_MAX_WORKERS];
            uint32_t nbands = violin_fastfb_split_bands(height, nworkers, bands);
            if (idx < nbands && bands[idx].y_count > 0u) {
                uint64_t bandOff = static_cast<uint64_t>(bands[idx].y_start) * srcStride;
                uint64_t bandLen = static_cast<uint64_t>(bands[idx].y_count) * srcStride;
                if (blank) {
                    violin_dpu_blank_band(dstVa, gViolinGopStride, width,
                                           bands[idx].y_start, bands[idx].y_count);
                } else {
                    if (gFastFbFlush != 0u && bandLen <= 0xFFFFFFFFULL) {
                        violin_fastfb_flush_band_poc(srcVa + bandOff, bandLen);
                    }
                    if (!isNoCopy) {
                        (void)violin_fastfb_copy_band(dstVa, gViolinGopStride,
                                                      srcVa, srcStride,
                                                      width, bands[idx].y_start, bands[idx].y_count);
                    }
                    if (gJobMirrorActive) {
                        const uint32_t y0 = bands[idx].y_start;
                        const uint32_t y1 = y0 + bands[idx].y_count;
                        const uint16_t mw = gJobMirrorW;
                        const uint16_t mh = gJobMirrorH;
                        const bool mbox = gJobMirrorBox;
                        uint8_t *mdst = gJobMirrorDst;
                        for (uint32_t dy = 0u; dy < static_cast<uint32_t>(mh); ++dy) {
                            uint32_t sy = mbox
                                ? static_cast<uint32_t>((static_cast<uint64_t>(dy) * static_cast<uint64_t>(height)) / static_cast<uint64_t>(mh))
                                : static_cast<uint32_t>(((static_cast<uint64_t>(dy) * 2ULL + 1ULL) * static_cast<uint64_t>(height)) / (static_cast<uint64_t>(mh) * 2ULL));
                            if (sy >= height) sy = height - 1u;
                            if (sy < y0 || sy >= y1) continue;
                            const uint32_t *r0 = reinterpret_cast<const uint32_t *>(srcVa + static_cast<size_t>(sy) * static_cast<size_t>(srcStride));
                            const uint32_t *r1 = nullptr;
                            if (mbox) {
                                uint32_t sy1 = (sy + 1u < height) ? (sy + 1u) : sy;
                                r1 = reinterpret_cast<const uint32_t *>(srcVa + static_cast<size_t>(sy1) * static_cast<size_t>(srcStride));
                            }
                            xr_gsc_downsample_row_bgra_to_rgb565(
                                r0, r1, mw, gJobMirrorColX, mbox,
                                mdst + static_cast<size_t>(dy) * static_cast<size_t>(mw) * 2u);
                        }
                    }
                }
                __asm__ volatile("dsb oshst" ::: "memory");
            }
        }

        if (__atomic_sub_fetch(&gFastFbRemaining, 1u, __ATOMIC_ACQ_REL) == 0u) {
            if (maliRead && !isDirectTbu) xring_mali_scanout_read_end();
            uint64_t endTicks = readCntpct();
            uint64_t flipStartTicks = endTicks;
            if (gDpuFlipActive && !gJobMapFailed) {
                bool committed = true;
                if (isDirectTbu) {
                    committed = violin_dpu_commit_tbu_v6(directSlot);
                } else if (isSkipNoFlip) {
                    __atomic_fetch_add(&violin_perf120_fastfb_static_skips, 1ULL, __ATOMIC_RELAXED);
                } else if (jobFfAct == VIOLIN_FASTFB_FLIP_CACHED_ZERO_COPY && jobFfSlot >= 0) {
                    committed = violin_dpu_commit_fastfb_slot_v6(static_cast<uint32_t>(jobFfSlot), false);
                    if (committed) {
                        __atomic_fetch_add(&violin_perf120_fastfb_cached_flips, 1ULL, __ATOMIC_RELAXED);
                    }
                } else {
                    committed = violin_dpu_commit_fastfb_slot_v6(dstIdx, blank);
                    if (committed) {
                        __atomic_fetch_add(&violin_perf120_fastfb_copies, 1ULL, __ATOMIC_RELAXED);
                        if (blank) {
                            violin_fastfb_static_invalidate_all(&gFastFbCache);
                        } else {
                            violin_fastfb_static_record(
                                &gFastFbCache, dstIdx, gJobMemory, gJobFastFbPa0, gJobFastFbMemLen,
                                gJobFastFbCpuDirtied ? 0ULL : gJobFastFbMaliSeq,
                                width, height, srcStride);
                        }
                    }
                }
                if (!committed) {
                    violin_fastfb_static_invalidate_all(&gFastFbCache);
                    gJobMapFailed = true;
                    kprintf("[VIOLIN_DPU_FLIP] FAULT: acknowledgement failed; buffers quarantined\n");
                } else if (!isSkipNoFlip) {
                    ++gDpuFlips;
                    if (blank)
                        kprintf("[VIOLIN_DPU_FLIP] BLANK_ACK #%u\n", gDpuFlips);
                    if (gDpuFlips <= 5u || (gDpuFlips % 240u) == 0u)
                        kprintf("[VIOLIN_DPU_FLIP] ACK #%u mode=%s base=0x%llx raw=0x%x rdma_irq=0x%x zc=%llu vsync=%llu uf=%llu ufm=%llu gw=%llu\n",
                                gDpuFlips, isDirectTbu ? "TBU_ZC" : "FASTFB",
                                static_cast<unsigned long long>(gDpuHasPending ? gDpuPendingBase : violin_dpu_base(gDpuFlip.io)),
                                gDpuFlip.io.read(gDpuFlip.io.ctx, 0x748),
                                gDpuFlip.io.read(gDpuFlip.io.ctx, 0x130cc),
                                static_cast<unsigned long long>(violin_dpu_tbu_flips),
                                static_cast<unsigned long long>(violin_dpu_hw_vsync_count),
                                static_cast<unsigned long long>(violin_dpu_underflow_count + gDpuFlip.underflows),
                                static_cast<unsigned long long>(violin_dpu_underflow_masked_count),
                                static_cast<unsigned long long>(violin_dpu_vsync_guard_waits));
                }
            }
            if (maliRead && isDirectTbu) xring_mali_scanout_read_end();
            uint64_t flipEndTicks = readCntpct();
            if (gJobMirrorActive) {
                gJobMirrorActive = false;
                gMirrorDoneGen = gDpuFlips;
                __atomic_store_n(&gMirrorState, 3u, __ATOMIC_RELEASE);
            }
            void *disp = nullptr;
            IOMemoryDescriptor *relMem = nullptr;
            IOMemoryMap *relMap = nullptr;
            uint64_t startTicks = 0;
            bool jobFail = false;
            bool producerFailed = false;

            bool wasPreArmed = false;
            const uint32_t committedFlips = gDpuFlips;
            IOLockLock(gFastFbLock);
            disp = gJobDisplay;
            relMem = gJobMemory;
            relMap = gJobSrcMap;
            startTicks = gJobStartTicks;
            jobFail = gJobMapFailed;
            producerFailed = gJobProducerFailed;
            wasPreArmed = gJobPreArmed;
            gJobPreArmed = false;
            gJobDisplay = nullptr;
            gJobMemory = nullptr;
            gJobSrcMap = nullptr;
            gJobSrcVa = nullptr;
            gFastFbBusy = false;
            IOLockUnlock(gFastFbLock);

            if (wasPreArmed && (jobFail || producerFailed || !gDpuFlipActive || isSkipNoFlip) &&
                &xring_mali_dpu_cancel_pre_arm != nullptr) {
                xring_mali_dpu_cancel_pre_arm();
            }
            OSSafeReleaseNULL(relMap);

            if (!jobFail) {
                uint64_t fq = 0; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(fq)); if (!fq) fq = 38400000ULL;
                uint64_t wTicks = (gJobWaitEndTicks >= startTicks) ? (gJobWaitEndTicks - startTicks) : 0ULL;
                uint64_t cTicks = (endTicks >= gJobWaitEndTicks) ? (endTicks - gJobWaitEndTicks) : 0ULL;
                uint64_t fTicks = (flipEndTicks >= flipStartTicks) ? (flipEndTicks - flipStartTicks) : 0ULL;
                gJobLastWaitUs = (wTicks * 1000000ULL) / fq;
                {
                    const uint32_t v2WaitUs = violin_v2_ticks_to_us(wTicks, fq);
                    violin_v2_publish_wait_max(&violin_perf120_gpu_wait_max_us, v2WaitUs);
                    const uint32_t v2Lvl = violin_v2_deadline_level(v2WaitUs);
                    if (v2Lvl >= 1u) {
                        __atomic_fetch_add(&violin_perf120_gpu_late_frames, 1ULL, __ATOMIC_RELAXED);
                    }
                    if (v2Lvl >= 2u) {
                        __atomic_fetch_add(&violin_perf120_gpu_miss_frames, 1ULL, __ATOMIC_RELAXED);
                    }
                }
                gJobLastCopyUs = (cTicks * 1000000ULL) / fq;
                gJobLastFlipUs = (fTicks * 1000000ULL) / fq;
                __atomic_add_fetch(&violin_fastfb_frames, 1u, __ATOMIC_RELAXED);
                native_legacy_copy_timing_observed(endTicks - startTicks,
                                                   static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4ULL);
            } else if (!producerFailed) {
                __atomic_add_fetch(&violin_fastfb_fallbacks, 1u, __ATOMIC_RELAXED);
            }
            const int status = producerFailed ? static_cast<int>(kIOReturnAborted) : (jobFail ? -1 : 0);
            native_legacy_gpu_complete(disp, status);
            if (!jobFail && !producerFailed && !blank && isNoCopy && relMem != nullptr) {
                violin_mirror_try_dispatch_async(relMem, width, height, srcStride, committedFlips);
            }
            OSSafeReleaseNULL(relMem);
            if (!jobFail && gDpuFlipActive) {
                const uint32_t wantBlank = blank ? 1u : 0u;
                if (__atomic_load_n(&gDisplayBlanked, __ATOMIC_RELAXED) != wantBlank) {
                    if (__atomic_exchange_n(&gDisplayBlanked, wantBlank, __ATOMIC_ACQ_REL) != wantBlank) {
                        violin_backlight_note_blank(wantBlank != 0u);
                    }
                }
            }
        }
    }
}

static void violin_fastfb_init(uint64_t pa, uint64_t len, uint32_t width, uint32_t height)
{
    /* A client reconnect must keep the acknowledged front and worker ownership. */
    if (gDpuFlipActive) return;
    unsigned en = 1u;
    PE_parse_boot_argn("violin-fast-fb", &en, sizeof(en));
    if (en == 0u) {
        kprintf("[VIOLIN_FASTFB] disabled by boot-arg violin-fast-fb=0\n");
        return;
    }
    unsigned nthr = 4u;
    PE_parse_boot_argn("violin-fast-fb-threads", &nthr, sizeof(nthr));
    if (nthr < 1u) nthr = 1u;
    if (nthr > VIOLIN_FASTFB_MAX_WORKERS) nthr = VIOLIN_FASTFB_MAX_WORKERS;
    /* Source IOSurface is CPU-coherent copyback DRAM; WC stnp + dsb oshst needs no src cache eviction */
    unsigned fl = 0u;
    PE_parse_boot_argn("violin-fast-fb-flush", &fl, sizeof(fl));
    gFastFbFlush = fl;

    if (height == 0u || width == 0u || len < static_cast<uint64_t>(width) * height * 4ULL) {
        return;
    }
    gViolinGopStride = len / static_cast<uint64_t>(height);
    if (gViolinGopStride < static_cast<uint64_t>(width) * 4ULL) {
        return;
    }

    gViolinWcDesc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(pa), static_cast<IOByteCount>(len), kIODirectionOutIn);
    if (!gViolinWcDesc) {
        kprintf("[VIOLIN_FASTFB] FAIL: withPhysicalAddress(0x%llx, 0x%llx) failed\n",
                static_cast<unsigned long long>(pa), static_cast<unsigned long long>(len));
        return;
    }
    gViolinWcMap = gViolinWcDesc->map(kIOMapAnywhere | kIOMapWriteCombineCache);
    if (!gViolinWcMap || !gViolinWcMap->getVirtualAddress() || gViolinWcMap->getLength() < len) {
        kprintf("[VIOLIN_FASTFB] FAIL: WC map failed map=%p\n", gViolinWcMap);
        OSSafeReleaseNULL(gViolinWcMap);
        OSSafeReleaseNULL(gViolinWcDesc);
        return;
    }
    gViolinWcVa = reinterpret_cast<uint8_t *>(gViolinWcMap->getVirtualAddress());
    gViolinWcBytes = gViolinWcMap->getLength();

    gFastFbLock = IOLockAlloc();
    if (!gFastFbLock) {
        OSSafeReleaseNULL(gViolinWcMap);
        OSSafeReleaseNULL(gViolinWcDesc);
        gViolinWcVa = nullptr;
        return;
    }

    uint32_t started = 0u;
    for (uint32_t i = 0u; i < nthr; ++i) {
        thread_t thr = nullptr;
        if (kernel_thread_start(violin_fastfb_worker,
                                reinterpret_cast<void *>(static_cast<uintptr_t>(i)),
                                &thr) == KERN_SUCCESS) {
            thread_deallocate(thr);
            ++started;
        } else {
            break;
        }
    }
    if (started == 0u) {
        kprintf("[VIOLIN_FASTFB] FAIL: could not start worker threads\n");
        return;
    }
    gFastFbWorkers = started;
    gSrcMapLock = IOLockAlloc();
    violin_perf120_mirror_pacer_init(&gMirrorPacer);
    violin_fastfb_static_cache_init(&gFastFbCache);
    gMirrorAsyncLock = IOLockAlloc();
    if (gMirrorAsyncLock != nullptr) {
        thread_t mthr = nullptr;
        if (kernel_thread_start(violin_mirror_async_worker, nullptr, &mthr) == KERN_SUCCESS) {
            thread_deallocate(mthr);
            gMirrorAsyncReady = true;
        }
    }
    gMaliScanout = &xring_mali_scanout_init && &xring_mali_scanout_read_begin &&
                   &xring_mali_scanout_read_wait && &xring_mali_scanout_read_end &&
                   xring_mali_scanout_init();
    violin_dpu_flip_init_mapping(pa, len);
    __atomic_store_n(&violin_fastfb_active, 1u, __ATOMIC_RELEASE);
    kprintf("[VIOLIN_FASTFB] PASS: WC pa=0x%llx va=%p bytes=0x%llx stride=%llu workers=%u flush=%u\n",
            static_cast<unsigned long long>(pa), gViolinWcVa,
            static_cast<unsigned long long>(gViolinWcBytes),
            static_cast<unsigned long long>(gViolinGopStride),
            started, gFastFbFlush);
}

static void violin_probe_dsi_tmg_readonly(void)
{
    unsigned isQemu = 0u;
    PE_parse_boot_argn("violin_qemu", &isQemu, sizeof(isQemu));
    if (isQemu != 0u) {
        return;
    }
    IODeviceMemory *mem = IODeviceMemory::withRange(0xE7051200ULL, 0x200ULL);
    if (!mem) {
        return;
    }
    IOMemoryMap *map = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    if (!map || !map->getVirtualAddress()) {
        OSSafeReleaseNULL(map);
        return;
    }
    volatile const uint32_t *r = reinterpret_cast<volatile const uint32_t *>(map->getVirtualAddress());
    for (unsigned i = 0u; i < 8u; ++i) {
        violin_dsi_tmg_regs[i] = r[i];
    }
    kprintf("[VIOLIN_DSI_TMG] base=0xE7051200 r00=0x%08x r04=0x%08x r08=0x%08x r0c=0x%08x\n",
            violin_dsi_tmg_regs[0], violin_dsi_tmg_regs[1],
            violin_dsi_tmg_regs[2], violin_dsi_tmg_regs[3]);
    kprintf("[VIOLIN_DSI_TMG2] r10=0x%08x r14=0x%08x r18=0x%08x r1c=0x%08x\n",
            violin_dsi_tmg_regs[4], violin_dsi_tmg_regs[5],
            violin_dsi_tmg_regs[6], violin_dsi_tmg_regs[7]);
    map->release();
}

void native_legacy_default_surface_observed(bool ok, OSObject *surface, uint32_t width, uint32_t height,
                                            uint64_t stride, uint64_t alloc, uint64_t descLen)
{
    __atomic_store_n(&violin_legacy_default_surface_ok, ok ? 1u : 0u, __ATOMIC_RELEASE);
    kprintf("[VIOLIN_LEGACY] default_surface ok=%u surf=%p mode=%ux%u stride=%llu alloc=%llu desc=%llu\n",
            ok ? 1u : 0u, surface, width, height,
            static_cast<unsigned long long>(stride),
            static_cast<unsigned long long>(alloc),
            static_cast<unsigned long long>(descLen));
}

__attribute__((noreturn)) void native_legacy_backend_guard(unsigned slot, void *self, void *caller)
{
    kprintf("[VIOLIN_LEGACY] GUARD_TRAP slot=%u self=%p caller=%p\n", slot, self, caller);
    panic("violin: NativeLegacyDisplay unclassified backend leaf slot=%u caller=%p", slot, caller);
}

bool native_legacy_gop_mapping_observed(IOService *display, IOMemoryMap *map, uint32_t width, uint32_t height)
{
    uint64_t pa = map ? static_cast<uint64_t>(map->getPhysicalAddress()) : 0ULL;
    uint64_t va = map ? static_cast<uint64_t>(map->getVirtualAddress()) : 0ULL;
    uint64_t len = map ? static_cast<uint64_t>(map->getLength()) : 0ULL;
    violin_legacy_stage = 5;
    if (va != 0ULL && len != 0ULL && width > 0u && height > 0u) {
        gViolinGopFb = reinterpret_cast<volatile uint32_t *>(va);
        gViolinGopWidth = width;
        gViolinGopHeight = height;
        gViolinGopBytes = len;
        violin_fastfb_init(pa, len, width, height);
        violin_probe_dsi_tmg_readonly();
    }
    kprintf("[VIOLIN_LEGACY] gop_mapping display=%p pa=0x%llx va=0x%llx bytes=0x%llx mode=%ux%u\n",
            display,
            static_cast<unsigned long long>(pa),
            static_cast<unsigned long long>(va),
            static_cast<unsigned long long>(len),
            width, height);
    return map != nullptr && va != 0ULL && pa != 0ULL && len != 0ULL;
}

void native_legacy_registration_observed(IOService *display)
{
    violin_legacy_stage = 8;
    kprintf("[VIOLIN_LEGACY] registerService ok display=%p\n", display);
}

void native_legacy_pm_observed(unsigned stage, IOReturn status, unsigned long ordinal)
{
    if (stage == 4u && status == kIOReturnSuccess) {
        if (ordinal == 1ul) {
            __atomic_store_n(&violin_legacy_pm_ready, 1u, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&gDisplayBlanked, (ordinal == 0ul) ? 1u : 0u, __ATOMIC_RELEASE);
        violin_backlight_set_display_power(ordinal != 0ul);
    }
    kprintf("[VIOLIN_LEGACY] pm stage=%u status=0x%x ordinal=%lu\n",
            stage, static_cast<unsigned>(status), ordinal);
}

void native_legacy_client_enter(task_t task, uint32_t type)
{
    uint32_t c = __atomic_add_fetch(&violin_legacy_clients, 1u, __ATOMIC_RELAXED);
    kprintf("[VIOLIN_LEGACY] client_enter #%u task=%p type=%u\n", c, task, type);
}

void native_legacy_client_observed(IOReturn status, IOUserClient *client)
{
    violin_legacy_stage = 10;
    kprintf("[VIOLIN_LEGACY] client_observed status=0x%x client=%p class=%s\n",
            static_cast<unsigned>(status),
            client,
            (client && client->getMetaClass()) ? client->getMetaClass()->getClassName() : "<null>");
}

void native_legacy_swap_stage(unsigned stage)
{
    (void)stage;
}

void native_legacy_swap_validation_observed(bool accepted, unsigned reason, const void *req, const void *surf)
{
    uint32_t n = __atomic_add_fetch(&violin_legacy_validations, 1u, __ATOMIC_RELAXED);
    if (!accepted) {
        __atomic_add_fetch(&violin_legacy_rejected, 1u, __ATOMIC_RELAXED);
    }
    if (n <= 12u || (!accepted && violin_legacy_rejected <= 16u)) {
        kprintf("[VIOLIN_LEGACY] validate #%u ok=%u reason=%u req=%p surf=%p\n",
                n, accepted ? 1u : 0u, reason, req, surf);
    }
}

void native_legacy_surface_rejected(uint64_t w, uint64_t h, uint32_t fmt, uint32_t planes,
                                    uint64_t stride, uint64_t alloc, uint64_t len)
{
    kprintf("[VIOLIN_LEGACY] surface_rejected %llux%llu fmt=0x%x planes=%u stride=%llu alloc=%llu len=%llu\n",
            static_cast<unsigned long long>(w), static_cast<unsigned long long>(h),
            fmt, planes,
            static_cast<unsigned long long>(stride),
            static_cast<unsigned long long>(alloc),
            static_cast<unsigned long long>(len));
}

bool native_legacy_prepare_scanout(void)
{
    return true;
}

void native_legacy_transfer_observed(IOReturn status, const void *req, uint64_t bytes)
{
    uint32_t n = __atomic_add_fetch(&violin_legacy_transfers, 1u, __ATOMIC_RELAXED);
    if (n <= 12u || status != kIOReturnSuccess) {
        kprintf("[VIOLIN_LEGACY] transfer #%u status=0x%x req=%p bytes=%llu\n",
                n, static_cast<unsigned>(status), req, static_cast<unsigned long long>(bytes));
    }
}

void native_legacy_copy_timing_observed(uint64_t ticks, uint64_t bytes)
{
    uint64_t freq = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    if (freq == 0ULL) {
        freq = 38400000ULL;
    }
    uint64_t us = (ticks * 1000000ULL) / freq;
    violin_legacy_last_copy_us = us;
    uint32_t cnt = __atomic_add_fetch(&violin_legacy_copy_count, 1u, __ATOMIC_RELAXED);
    if (us < violin_legacy_copy_min_us) violin_legacy_copy_min_us = us;
    if (us > violin_legacy_copy_max_us) violin_legacy_copy_max_us = us;
    violin_legacy_copy_sum_us += us;
    if (cnt <= 12u || (cnt % 60u) == 0u || us > 80000ULL) {
        uint64_t avg = violin_legacy_copy_sum_us / cnt;
        kprintf("[VIOLIN_LEGACY] copy_timing #%u us=%llu avg=%llu min=%llu max=%llu (w=%llu c=%llu f=%llu mh=%u/%u) fast=%u\n",
                cnt,
                static_cast<unsigned long long>(us),
                static_cast<unsigned long long>(avg),
                static_cast<unsigned long long>(violin_legacy_copy_min_us),
                static_cast<unsigned long long>(violin_legacy_copy_max_us),
                static_cast<unsigned long long>(gJobLastWaitUs),
                static_cast<unsigned long long>(gJobLastCopyUs),
                static_cast<unsigned long long>(gJobLastFlipUs),
                gSrcMapHits, gSrcMapMisses,
                violin_fastfb_active);
    }
}

void native_legacy_retirement_observed(IOService *display)
{
    uint32_t n = __atomic_add_fetch(&violin_legacy_retirements, 1u, __ATOMIC_RELAXED);
    violin_backlight_note_frame(n);
    if (n <= 12u || n == 20u || n == 40u || (n % 120u) == 0u) {
        uint32_t p0 = 0, p1 = 0, p2 = 0, p3 = 0;
        if (gViolinGopFb != nullptr && gViolinGopWidth > 0u && gViolinGopHeight > 0u) {
            uint64_t rowPx = gViolinGopBytes / (4ULL * gViolinGopHeight);
            if (rowPx >= gViolinGopWidth) {
                p0 = gViolinGopFb[(gViolinGopHeight / 4u) * rowPx + (gViolinGopWidth / 4u)];
                p1 = gViolinGopFb[(gViolinGopHeight / 2u) * rowPx + (gViolinGopWidth / 2u)];
                p2 = gViolinGopFb[(gViolinGopHeight * 3u / 4u) * rowPx + (gViolinGopWidth * 3u / 4u)];
                p3 = gViolinGopFb[(gViolinGopHeight - 16u) * rowPx + (gViolinGopWidth / 2u)];
            }
        }
        kprintf("[VIOLIN_LEGACY] retire #%u display=%p stats(val=%u,kick=%u,copy=%u,ret=%u) px=(0x%08x,0x%08x,0x%08x,0x%08x)\n",
                n, display,
                native_legacy_swapstat[0], native_legacy_swapstat[1],
                native_legacy_swapstat[7], native_legacy_swapstat[11],
                p0, p1, p2, p3);
    }
}

void native_legacy_frame_observed(unsigned kind, uint64_t count, uint64_t minx, uint64_t miny,
                                  uint64_t maxx, uint64_t maxy)
{
    (void)kind; (void)count; (void)minx; (void)miny; (void)maxx; (void)maxy;
}

void native_legacy_frame_colors_observed(const uint32_t *colors, const uint64_t *counts, uint64_t other)
{
    (void)colors; (void)counts; (void)other;
}

static bool violin_fastfb_offer(void *display, IOMemoryDescriptor *memory, uint64_t stride,
                                 uint32_t width, uint32_t height, uint32_t format, bool blank)
{
    /* NGP_BGRX8888 == 1 (NativeGOPWire.h). Fall back cleanly for half-float or inactive WC. */
    if (__atomic_load_n(&violin_fastfb_active, __ATOMIC_ACQUIRE) == 0u ||
        format != 1u || display == nullptr || (!blank && memory == nullptr) || gViolinWcVa == nullptr) {
        return false;
    }
    if (blank && !gDpuFlipActive) return false;
    if (!blank && !violin_fastfb_validate(width, height, stride, memory->getLength(),
                                gViolinGopStride, gViolinWcBytes)) {
        return false;
    }
    if (memory) memory->retain();
    IOLockLock(gFastFbLock);
    if (gFastFbBusy || gFastFbWorkers == 0u) {
        IOLockUnlock(gFastFbLock);
        if (memory) memory->release();
        return false;
    }
    if (gDpuFlipActive && (gDpuFlip.fault || width != gViolinGopWidth || height != gViolinGopHeight)) {
        IOLockUnlock(gFastFbLock);
        if (memory) memory->release();
        return false;
    }
    gJobDisplay = display;
    gJobMemory = memory;
    gJobSrcStride = stride;
    gJobWidth = width;
    gJobHeight = height;
    gJobStartTicks = readCntpct();
    gJobSrcMap = nullptr;
    gJobSrcVa = nullptr;
    gJobMapFailed = false;
    gJobBlank = blank;
    const bool tbuAct = violin_dpu_tbu_is_active();
    const bool asyncMirOn = gMirrorAsyncReady && (__atomic_load_n(&violin_knob_perf120_mirror_async, __ATOMIC_ACQUIRE) != 0u);
    const bool useSingle = violin_perf120_use_single_worker(tbuAct, blank, asyncMirOn);
    const uint32_t offerDstIdx = gDpuFlipActive ? violin_dpu_safe_write_index(&gDpuFlip) : 0u;
    gJobDstIdx = offerDstIdx;
    gJobDstVa = gDpuFlipActive ? gDpuVa[offerDstIdx] : gViolinWcVa;
    gJobSingleWorker = useSingle;
    gJobPreArmed = false;
    gFastFbRemaining = useSingle ? 1u : gFastFbWorkers;
    gFastFbBusy = true;
    if (!blank && memory != nullptr && tbuAct && &xring_mali_dpu_pre_arm != nullptr) {
        IOByteCount paSeg = 0u;
        const uint64_t offerPa0 = static_cast<uint64_t>(memory->getPhysicalSegment(0, &paSeg, kIOMemoryMapperNone));
        if (offerPa0 != 0ULL) {
            xring_mali_dpu_pre_arm(offerPa0);
            gJobPreArmed = true;
        }
    }
    if (gMaliScanout && !blank) xring_mali_scanout_read_begin(memory);
    ++gFastFbGen;
    ++gFastFbGen0;
    IOLockWakeup(gFastFbLock, &gFastFbGen0, true);
    if (!useSingle) {
        ++gFastFbGenAux;
        IOLockWakeup(gFastFbLock, &gFastFbGenAux, false);
    } else {
        __atomic_fetch_add(&violin_perf120_single_worker_flips, 1ULL, __ATOMIC_RELAXED);
    }
    IOLockUnlock(gFastFbLock);
    return true;
}

bool native_legacy_gpu_offer(void *display, IOMemoryDescriptor *memory, uint64_t stride,
                             uint32_t width, uint32_t height, uint32_t format)
{
    return violin_fastfb_offer(display, memory, stride, width, height, format, false);
}

bool native_legacy_dpu_blank_offer(void *display, uint32_t width, uint32_t height)
{
    return violin_fastfb_offer(display, nullptr, gViolinGopStride, width, height, 1u, true);
}

void native_legacy_gpu_fallback_observed(int status)
{
    __atomic_add_fetch(&violin_fastfb_fallbacks, 1u, __ATOMIC_RELAXED);
    kprintf("[VIOLIN_LEGACY] gpu_fallback status=%d\n", status);
}

void native_legacy_vsync_observed(unsigned event, unsigned hz)
{
    if (event == 1u) {
        uint32_t n = __atomic_add_fetch(&violin_legacy_vsync_ticks, 1u, __ATOMIC_RELAXED);
        if (n <= 5u || (n % 240u) == 0u) {
            kprintf("[VIOLIN_LEGACY] vsync tick #%u hz=%u\n", n, hz);
        }
    } else if (event == 0u || event == 4u || event == 5u) {
        kprintf("[VIOLIN_LEGACY] vsync event=%u hz=%u\n", event, hz);
    }
}

void violin_legacy_display_init(IOService *nub)
{
    if (gViolinLegacyDisplay != nullptr || nub == nullptr) {
        return;
    }

    unsigned int enabled = 0;
    if (!PE_parse_boot_argn("offline-legacy-gop", &enabled, sizeof(enabled)) || enabled != 1u) {
        return;
    }

    {
        uint32_t tbuPass = 0u;
        int tbuRc = violin_dpu_tbu_selftest(&tbuPass);
        kprintf("[VIOLIN_DPU_TBU] selftest=%s(%u/%u,rc=%d) qos=0x%x\n",
                (tbuRc == 0 && tbuPass == VIOLIN_DPU_TBU_SELFTEST_COUNT) ? "PASS" : "FAIL",
                tbuPass, VIOLIN_DPU_TBU_SELFTEST_COUNT, tbuRc, VIOLIN_DPU_TBU_QOS);
    }
    violin_legacy_stage = 1;
    OSReturn surfRc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
    OSReturn gfxRc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOMobileGraphicsFamily");
    kprintf("[VIOLIN_LEGACY] kext_load IOSurface=0x%x IOMobileGraphicsFamily=0x%x\n",
            static_cast<unsigned>(surfRc), static_cast<unsigned>(gfxRc));
    if (gfxRc != kOSReturnSuccess) {
        kprintf("[VIOLIN_LEGACY] FAIL: IOMobileGraphicsFamily load failed rc=0x%x\n",
                static_cast<unsigned>(gfxRc));
        return;
    }

    /* Ensure IOSurfaceRoot has matched IOBSD before IOMobileFramebufferLegacy::start queries it. */
    IOService *surfRoot = nullptr;
    OSDictionary *matchDict = IOService::serviceMatching("IOSurfaceRoot");
    if (matchDict != nullptr) {
        surfRoot = IOService::waitForMatchingService(matchDict, 3000000000ULL);
        matchDict->release();
    }
    kprintf("[VIOLIN_LEGACY] IOSurfaceRoot=%p\n", surfRoot);
    if (surfRoot != nullptr) {
        surfRoot->release();
    }

    violin_legacy_stage = 2;
    void *loadHandle = OSMetaClass::preModLoad("com.apple.iokit.IOMobileGraphicsFamily");
    if (loadHandle == nullptr) {
        kprintf("[VIOLIN_LEGACY] FAIL: OSMetaClass::preModLoad returned NULL\n");
        return;
    }
    native_legacy_display_static_init();
    OSReturn postRc = OSMetaClass::postModLoad(loadHandle);
    kprintf("[VIOLIN_LEGACY] metaclass postModLoad rc=0x%x\n", static_cast<unsigned>(postRc));
    if (postRc != kOSReturnSuccess) {
        kprintf("[VIOLIN_LEGACY] FAIL: OSMetaClass::postModLoad failed\n");
        return;
    }

    violin_legacy_stage = 3;
    IOService *disp = native_legacy_display_allocate();
    if (disp == nullptr) {
        kprintf("[VIOLIN_LEGACY] FAIL: native_legacy_display_allocate returned NULL\n");
        return;
    }
    const OSMetaClass *mc = disp->getMetaClass();
    const OSMetaClass *superMc = mc ? mc->getSuperClass() : nullptr;
    kprintf("[VIOLIN_LEGACY] alloc disp=%p class=%s size=%u super=%s\n",
            disp,
            mc ? mc->getClassName() : "<null>",
            mc ? mc->getClassSize() : 0u,
            superMc ? superMc->getClassName() : "<null>");

    if (!disp->init()) {
        kprintf("[VIOLIN_LEGACY] FAIL: NativeLegacyDisplay::init() returned false\n");
        disp->release();
        return;
    }
    violin_legacy_stage = 4;
    if (!disp->attach(nub)) {
        kprintf("[VIOLIN_LEGACY] FAIL: NativeLegacyDisplay::attach(nub) returned false\n");
        disp->release();
        return;
    }
    bool started = disp->start(nub);
    kprintf("[VIOLIN_LEGACY] start=%u stage=%u\n", started ? 1u : 0u, violin_legacy_stage);
    if (!started) {
        disp->detach(nub);
        disp->release();
        return;
    }

    IOPMrootDomain *rootPm = IOService::getPMRootDomain();
    IOPlatformExpert *pe = IOService::getPlatform();
    const uint8_t *rawDisp = reinterpret_cast<const uint8_t *>(disp);
    bool addedRoot = false;
    for (unsigned waitMs = 0; waitMs < 500u; waitMs += 10u) {
        if (__atomic_load_n(&violin_legacy_pm_ready, __ATOMIC_ACQUIRE) != 0u) {
            break;
        }
        if (waitMs == 50u && !addedRoot && rootPm != nullptr && !disp->inPlane(gIOPowerPlane)) {
            IOReturn addRc = rootPm->addPowerChild(disp);
            kprintf("[VIOLIN_LEGACY] pm_attach_root rootPm=%p pe=%s addRc=0x%x\n",
                    rootPm,
                    (pe && pe->getMetaClass()) ? pe->getMetaClass()->getClassName() : "<null>",
                    static_cast<unsigned>(addRc));
            addedRoot = true;
        }
        IOSleep(10);
    }
    uint32_t stateEn = 0, statePwr = 0;
    memcpy(&stateEn, rawDisp + 7180u, sizeof(stateEn));
    memcpy(&statePwr, rawDisp + 7184u, sizeof(statePwr));
    kprintf("[VIOLIN_LEGACY] pm_settled ready=%u inPlane=%u state=(en=%u,pwr=%u) pe=%s\n",
            __atomic_load_n(&violin_legacy_pm_ready, __ATOMIC_ACQUIRE),
            disp->inPlane(gIOPowerPlane) ? 1u : 0u,
            stateEn, statePwr,
            (pe && pe->getMetaClass()) ? pe->getMetaClass()->getClassName() : "<null>");

    gViolinLegacyDisplay = disp;
    kprintf("[VIOLIN_LEGACY] PASS: NativeLegacyDisplay active on display-subsystem (%p)\n", disp);
}

bool violin_display_get_front_fb(const uint8_t **outVa, uint32_t *outW, uint32_t *outH, uint32_t *outStride)
{
    uint32_t w = gViolinGopWidth;
    uint32_t h = gViolinGopHeight;
    uint64_t stride = gViolinGopStride;
    const uint8_t *va = nullptr;
    if (gDpuFlipActive) {
        const int shownTbu = gTbuCache.shown_slot;
        if (shownTbu >= 0 && shownTbu < static_cast<int>(VIOLIN_DPU_TBU_SLOTS) && gTbuSlotMem[shownTbu] != nullptr) {
            IOMemoryMap *fmap = violin_fastfb_acquire_src_map(gTbuSlotMem[shownTbu], VIOLIN_DPU_PANEL_BYTES);
            if (fmap) {
                if (fmap->getVirtualAddress() && fmap->getLength() >= VIOLIN_DPU_PANEL_BYTES) {
                    va = reinterpret_cast<const uint8_t *>(fmap->getVirtualAddress());
                }
                fmap->release();
            }
        }
        if (!va) {
            bool pend = __atomic_load_n(&gDpuFlip.pending, __ATOMIC_ACQUIRE);
            uint32_t idx = __atomic_load_n(pend ? &gDpuFlip.queued : &gDpuFlip.front, __ATOMIC_ACQUIRE);
            if (idx < 4u) va = gDpuVa[idx];
        }
    }
    if (!va) va = gViolinWcVa;
    if (!va) va = reinterpret_cast<const uint8_t *>(const_cast<const uint32_t *>(gViolinGopFb));
    if (!va || w == 0u || h == 0u) return false;
    if (stride < static_cast<uint64_t>(w) * 4ULL) stride = static_cast<uint64_t>(w) * 4ULL;
    if (outVa) *outVa = va;
    if (outW) *outW = w;
    if (outH) *outH = h;
    if (outStride) *outStride = static_cast<uint32_t>(stride);
    return true;
}

uint32_t violin_display_get_front_gen(void)
{
    return __atomic_load_n(&gDpuFlips, __ATOMIC_ACQUIRE);
}

bool violin_display_mirror_request(uint8_t *dstRgb565, uint16_t dstW, uint16_t dstH, bool boxFilter)
{
    if (!dstRgb565 || dstW == 0u || dstH == 0u || dstW > XR_GSC2_MAX_WIDTH || dstH > XR_GSC2_MAX_HEIGHT) return false;
    if (__atomic_load_n(&gMirrorState, __ATOMIC_ACQUIRE) != 0u) return false;
    gMirrorDst = dstRgb565;
    gMirrorW = dstW;
    gMirrorH = dstH;
    gMirrorBox = boxFilter;
    __atomic_store_n(&gMirrorState, 1u, __ATOMIC_RELEASE);
    return true;
}

int violin_display_mirror_poll(uint32_t *outGen)
{
    uint32_t st = __atomic_load_n(&gMirrorState, __ATOMIC_ACQUIRE);
    if (st == 3u) {
        if (outGen) *outGen = gMirrorDoneGen;
        __atomic_store_n(&gMirrorState, 0u, __ATOMIC_RELEASE);
        return 2;
    }
    return (st != 0u) ? 1 : 0;
}

bool violin_display_mirror_cancel(uint32_t *outReadyGen)
{
    if (outReadyGen) *outReadyGen = 0u;
    for (uint32_t tries = 0u; tries < 90u; ++tries) {
        uint32_t st = __atomic_load_n(&gMirrorState, __ATOMIC_ACQUIRE);
        if (st == 0u) return false;
        if (st == 3u) {
            if (outReadyGen) *outReadyGen = gMirrorDoneGen;
            __atomic_store_n(&gMirrorState, 0u, __ATOMIC_RELEASE);
            return true;
        }
        if (st == 1u) {
            uint32_t exp = 1u;
            if (__atomic_compare_exchange_n(&gMirrorState, &exp, 0u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                return false;
            }
        } else if (tries < 50u) {
            IODelay(20u);
        } else {
            IOSleep(1u);
        }
    }
    return false;
}
}
