// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * ViolinAudioService.cpp (v1.6) — Real Hardware + Drift-Free 38.4 MHz CoreAudio IOKit Service
 *                                 & UserClient for Xiaomi Pad 7S Pro (violin / O81A / iPadOS 27.0.1).
 *
 * Preserves 100% binary/ABI/PAC parity with Plan E Track E2 (`audio-v2`) and v1.5-diag:
 *   - Zero new OSMetaClass subclasses (only ViolinAudioService & ViolinAudioUserClient,
 *     preserving the __DATA_CONST <= 97 16 KiB page budget).
 *   - 0 Hz idle wakeup thread parking (`assert_wait` + `thread_block`).
 *   - Exact 38.4 MHz Bresenham deadline pacer (`clock_delay_until`) + 9/9 DSC clock patch (`mask=0x1ff`).
 *   - Deferred post-GPIO/PMIC runtime bring-up gated by `violin_knob_audio_hw` (default 0u).
 *   - Preserves all v1.5-diag COM4 printers (diag.audio.{hal,halio,props,trace}).
 *   - v1.6 Layer-1: permanently locks transport to 'thun' (keeps audio.transport ABI-compatible,
 *     clamped to 0 = 'thun' so audiomxd routing cannot be poisoned by 'bltn').
 */

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <libkern/libkern.h>
#include <stdint.h>
#include <string.h>

#include "XringGpio.h"
#include "ViolinAudioAbi.h"
#include "XringCoreAudioClockCore.h"
#include "XringAudioPacerCore.h"
#include "XringAudioHwBringupCore.h"
#include "ViolinAudioHalStatsCore.h"

extern kmod_info_t g_kernel_kmod_info;

extern "C" {
void kprintf(const char *fmt, ...);
vm_offset_t phystokv(uint64_t pa);
uint64_t pmap_find_pa(void *pmap, uint64_t va);
void violin_audio_svc_static_init(void) __asm__("__GLOBAL__sub_I_ViolinAudioService.cpp");

extern volatile uint32_t xring_pmic_ready;

int  xring_audio_ro_probe_run(uint32_t enableRoProbe, uint32_t probeLms, uint32_t isQemu);
int  xring_audio_engine_init(uint32_t hwEnable, uint32_t isQemu);
int  xring_audio_engine_try_bringup_runtime(uint32_t isQemu);
void xring_audio_engine_shutdown_runtime(void);
int  xring_audio_engine_start_output(void);
void xring_audio_engine_stop_output(void);
uint32_t xring_audio_engine_blocks_needed(void);
int  xring_audio_engine_pump_period(const int16_t *stereo48k, uint32_t frames);
int  xring_audio_hw_selftest(uint32_t *passed_out);

extern volatile uint32_t xring_audio_ro_probe_state;
extern volatile uint32_t xring_audio_ro_selftest_mask;
extern volatile uint32_t xring_audio_hw_state;
extern volatile uint32_t xring_audio_hw_amps_ok;
extern volatile uint32_t xring_audio_hw_adsp_on;
extern volatile uint32_t xring_audio_hw_ipc_sent;
extern volatile uint32_t xring_audio_hw_dma_drops;
extern volatile uint32_t xring_audio_hw_stage;
extern volatile int32_t  xring_audio_hw_err;
extern volatile uint32_t xring_audio_hw_ipc_rx;
extern volatile uint32_t xring_audio_hw_pll_mask;
extern volatile uint32_t xring_audio_hw_mldo8_ok;

/* Preserved Wave 3 telemetry & service symbols */
volatile int32_t  violin_audio_svc_state = 0; /* 1=published, <0=err */
volatile uint32_t violin_audio_svc_opens = 0u;
volatile uint32_t violin_audio_svc_closes = 0u;
volatile uint32_t violin_audio_svc_maps = 0u;
volatile uint32_t violin_audio_svc_reqs = 0u;
volatile uint32_t violin_audio_svc_clock_patches = 0u;
volatile uint64_t violin_audio_clock_diag[4] = {};

/* Preserved Track E2 (audio-v2) exported cross-track symbols */
volatile uint32_t violin_knob_audio_hw = 0u;
volatile uint32_t violin_audio_v2_selftest_ok = 0u;
volatile uint64_t violin_audio_idle_sleeps = 0ULL;
volatile uint64_t violin_audio_pacer_periods = 0ULL;

int32_t violin_audio_boot_init(void);
size_t  violin_audio_format_hb_line(char *out, size_t cap);
int     violin_audio_v2_selftest(uint32_t *passed_out);
size_t  violin_audio_format_diag(char *out, size_t cap);
size_t  violin_audio_format_mic_diag(char *out, size_t cap);
void    violin_audio_wake_pump(void);

/* Preserved v1.5/v1.6 HAL diag + locked 'thun' transport knob exports */
volatile uint32_t violin_knob_audio_transport = 0u; /* Locked to 0 ('thun') in v1.6 */
int     violin_audio_apply_transport_knob(void);
size_t  violin_audio_format_hal_diag(char *out, size_t cap);
size_t  violin_audio_format_halio_diag(char *out, size_t cap);
size_t  violin_audio_format_props_diag(char *out, size_t cap);
size_t  violin_audio_format_trace_diag(char *out, size_t cap);
}

namespace {

static constexpr size_t kOutRingBytes =
    static_cast<size_t>(VIOLIN_AUDIO_RING_FRAMES) * VIOLIN_AUDIO_OUT_CHANNELS * sizeof(int16_t);
static constexpr size_t kInRingBytes =
    static_cast<size_t>(VIOLIN_AUDIO_RING_FRAMES) * VIOLIN_AUDIO_IN_CHANNELS * sizeof(int16_t);

static IOLock *gAudioLock = nullptr;
static IOBufferMemoryDescriptor *gMemControl = nullptr;
static IOBufferMemoryDescriptor *gMemOut = nullptr;
static IOBufferMemoryDescriptor *gMemIn = nullptr;
static ViolinAudioControl *gCtrl = nullptr;
static int16_t *gOutRing = nullptr;
static int16_t *gInRing = nullptr;
static ViolinAudioUsers gUsers = {{ 0u, 0u }};
static bool gPatchSecondaryPools = true;
static uint32_t gClockPatchMask = 0u;
static uint32_t gClockPatchLoggedMask = 0xFFFFFFFFu;
static uint32_t gSecProbeLoggedCnt = 0u;
static bool gPumpRunning = false;
static uint32_t gIsQemu = 0u;
static uint32_t gRoProbeArg = 0u;
static uint32_t gHwArg = 0u;
static uint64_t gHwFreqHz = XRING_O1_CNTFRQ_HZ;
static uint64_t gTicksPerFrameQ32 = XRING_O1_TICKS_PER_FRAME_Q32_48K;
static uint32_t gPumpTicks = 0u;

static uint32_t gPumpWakeEvent = 0u;
static volatile uint64_t gPacerReanchorHost = 0ULL;
static volatile uint32_t gPacerNeedReanchor = 1u;
static xring_audio_pacer_t gPacer = {};
static xring_audio_hw_gate_t gHwGate = {};

/* Independent microphone capture telemetry (for diag.audio.mic, sheng#162 pattern) */
static volatile uint64_t gMicPeriods = 0ULL;
static volatile uint64_t gMicNonZero = 0ULL;
static volatile uint64_t gMicStartPos = 0ULL;
static volatile uint32_t gMicPeak = 0u;
static volatile uint32_t gMicSource = 0u; /* 0=idle, 1=loopback, 2=virt_silence, 3=tdm9_hw */
static volatile uint64_t gOutNonZeroPeriods = 0ULL;
static volatile uint64_t gOutNonZeroFrames = 0ULL;

/* v1.5/v1.6: diag.audio.trace page cursor (auto-advancing) */
static volatile uint32_t gTracePageCursor = 0u;

static ViolinAudioHalStats *halStats()
{
    return gCtrl ? vah_stats_from_page(gCtrl) : nullptr;
}

static uint32_t publishTransportKnob()
{
    /* v1.6: always locked to 0 ('thun') regardless of knob input */
    const uint32_t req = vah_transport_clamp(__atomic_load_n(&violin_knob_audio_transport, __ATOMIC_ACQUIRE));
    __atomic_store_n(&violin_knob_audio_transport, req, __ATOMIC_RELEASE);
    (void)vah_kernel_set_transport(halStats(), req);
    return req;
}

static inline void wakePumpThreadIfNeeded()
{
    if (!__atomic_load_n(&gPumpRunning, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint32_t st = gCtrl ? __atomic_load_n(&gCtrl->state, __ATOMIC_ACQUIRE) : 0u;
    bool outRun = (st & ViolinAudioOutputRunning) != 0u;
    bool inRun  = (st & ViolinAudioInputRunning) != 0u;
    uint32_t knob = __atomic_load_n(&violin_knob_audio_hw, __ATOMIC_ACQUIRE);
    if (xring_audio_hw_gate_needs_wake(&gHwGate, outRun, inRun, knob)) {
        thread_wakeup(reinterpret_cast<event_t>(&gPumpWakeEvent));
    }
}

static void syncControlHwModeFlag(bool hwActive)
{
    if (!gCtrl) {
        return;
    }
    if (hwActive) {
        __atomic_and_fetch(&gCtrl->state, ~static_cast<uint32_t>(ViolinAudioLoopbackMode), __ATOMIC_ACQ_REL);
        __atomic_or_fetch(&gCtrl->state, ViolinAudioHwActive, __ATOMIC_ACQ_REL);
    } else {
        __atomic_and_fetch(&gCtrl->state, ~static_cast<uint32_t>(ViolinAudioHwActive), __ATOMIC_ACQ_REL);
        __atomic_or_fetch(&gCtrl->state, ViolinAudioLoopbackMode, __ATOMIC_ACQ_REL);
    }
}

static void computeHostClockRate()
{
    mach_timebase_info_data_t tb = { 0u, 0u };
    clock_timebase_info(&tb);
    if (tb.numer != 0u && tb.denom != 0u) {
        uint64_t hz = (1000000000ULL * static_cast<uint64_t>(tb.denom)) / static_cast<uint64_t>(tb.numer);
        if (hz >= 1000000ULL && hz <= 1000000000ULL) {
            gHwFreqHz = hz;
        }
    }
    uint64_t q32 = 0ULL;
    bool exact = false;
    if (xring_clk_ticks_per_frame_q32(gHwFreqHz, VIOLIN_AUDIO_RATE, &q32, &exact) == XRING_CLK_OK && q32 != 0ULL) {
        gTicksPerFrameQ32 = q32;
    }
}

static IOReturn patchClockSlot(task_t task, uint64_t address, bool isReciprocal, bool writeAllowed, uint64_t *outSeen)
{
    if (outSeen) *outSeen = 0ULL;
    if (!task) return kIOReturnBadArgument;
    if ((address & 7ULL) != 0ULL || address < XRING_DYLD_SHARED_VA_MIN || address >= XRING_DYLD_SHARED_VA_MAX) {
        return kIOReturnBadArgument;
    }
    IOMemoryDescriptor *memory = IOMemoryDescriptor::withAddressRange(address, 8u, kIODirectionOut, task);
    if (!memory) {
        return kIOReturnNoMemory;
    }
    IOReturn r = memory->prepare();
    if (r != kIOReturnSuccess) {
        memory->release();
        return r;
    }
    uint64_t seen = 0ULL;
    if (copyin(static_cast<user_addr_t>(address), &seen, sizeof(seen)) != 0) {
        memory->complete();
        memory->release();
        return kIOReturnNotReadable;
    }
    if (outSeen) *outSeen = seen;

    const uint64_t pa = pmap_find_pa(get_task_pmap(task), address);
    if (pa == 0ULL) {
        memory->complete();
        memory->release();
        return kIOReturnNoResources;
    }
    volatile uint64_t *slot = reinterpret_cast<volatile uint64_t *>(phystokv(pa));
    if (!writeAllowed) {
        memory->complete();
        memory->release();
        return kIOReturnSuccess;
    }

    uint64_t targetBits = 0ULL;
    xring_clk_status_t vst = xring_audio_validate_clock_slot(address, seen, gHwFreqHz, isReciprocal, &targetBits);
    if (vst != XRING_CLK_OK || *slot != seen) {
        memory->complete();
        memory->release();
        return kIOReturnUnsupported;
    }
    if (*slot != targetBits) {
        *slot = targetBits;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    if (outSeen) *outSeen = targetBits;
    memory->complete();
    memory->release();
    return kIOReturnSuccess;
}

static IOReturn setHostClock(task_t task, uint64_t address)
{
    violin_audio_clock_diag[0] = 1ULL;
    violin_audio_clock_diag[1] = address;
    uint64_t bits = 0ULL;
    IOReturn r = patchClockSlot(task, address, false, true, &bits);
    violin_audio_clock_diag[2] = static_cast<uint64_t>(r);
    violin_audio_clock_diag[3] = bits;
    if (r == kIOReturnSuccess) {
        violin_audio_clock_diag[0] = 0ULL;
        __atomic_add_fetch(&violin_audio_svc_clock_patches, 1u, __ATOMIC_RELAXED);
        uint32_t mask = 1u;
        uint32_t patchedCnt = 1u;
        if (gPatchSecondaryPools) {
            /* Patch paired 24e6 + 1/24e6 DSC __const slots across CoreAudio/AudioToolbox/AudioToolboxCore/AVFAudio/libAudioDSP */
            for (uint32_t i = 1u; i < XRING_24A446_CLOCK_SLOT_COUNT; ++i) {
                uint64_t slotVa = 0ULL;
                bool isRecip = false;
                if (xring_audio_derive_24a446_clock_slot_va(address, i, &slotVa, &isRecip) != XRING_CLK_OK) {
                    continue;
                }
                uint64_t sBits = 0ULL;
                if (patchClockSlot(task, slotVa, isRecip, true, &sBits) == kIOReturnSuccess) {
                    mask |= (1u << i);
                    patchedCnt++;
                }
            }
        }
        __atomic_store_n(&gClockPatchMask, mask, __ATOMIC_RELEASE);
        if (gClockPatchLoggedMask != mask) {
            gClockPatchLoggedMask = mask;
            kprintf("[VIOLIN_AUDIO_CLK] patched %u/%u mask=0x%x va=0x%llx -> 0x%016llx (%llu Hz, sec=%u)\n",
                    patchedCnt,
                    static_cast<unsigned>(XRING_24A446_CLOCK_SLOT_COUNT),
                    mask,
                    static_cast<unsigned long long>(address),
                    static_cast<unsigned long long>(bits),
                    static_cast<unsigned long long>(gHwFreqHz),
                    gPatchSecondaryPools ? 1u : 0u);
        }
    }
    return r;
}

static IOReturn probeSecondaryClockPools(task_t task, uint64_t atVa, uint64_t atcVa, uint64_t outBits[2])
{
    uint64_t b0 = 0ULL, b1 = 0ULL;
    IOReturn r0 = patchClockSlot(task, atVa, false, gPatchSecondaryPools, &b0);
    IOReturn r1 = patchClockSlot(task, atcVa, false, gPatchSecondaryPools, &b1);
    outBits[0] = b0;
    outBits[1] = b1;
    if (gSecProbeLoggedCnt < 3u) {
        gSecProbeLoggedCnt++;
        kprintf("[VIOLIN_AUDIO_CLK] secondary pools patch=%u mask=0x%x AT=(0x%llx,rc=%d) ATC=(0x%llx,rc=%d)\n",
                gPatchSecondaryPools ? 1u : 0u,
                __atomic_load_n(&gClockPatchMask, __ATOMIC_RELAXED),
                static_cast<unsigned long long>(b0), static_cast<int>(r0),
                static_cast<unsigned long long>(b1), static_cast<int>(r1));
    }
    return (r0 == kIOReturnSuccess || r1 == kIOReturnSuccess) ? kIOReturnSuccess : r0;
}

static int engineRequestLocked(uint32_t selector)
{
    if (!gCtrl) return -1;
    const uint32_t prevState = __atomic_load_n(&gCtrl->state, __ATOMIC_ACQUIRE);

    if (selector == ViolinAudioStartOutput) {
        /* Wave 2.6i: bring up ADSP + 4-block prefill + CS35L42 PLL BEFORE anchoring
         * out_anchor_host so CoreAudio mCurrentTime and out_frames start aligned (<1 ms). */
        if (xring_audio_engine_start_output() < 0) {
            xring_audio_hw_gate_on_bringup_result(&gHwGate, false);
            syncControlHwModeFlag(false);
        }
        if (gOutRing) {
            memset(gOutRing, 0, kOutRingBytes);
        }
        const uint64_t anchor = mach_absolute_time();
        gCtrl->out_seq += 1u;
        __asm__ volatile("dmb ishst" ::: "memory");
        gCtrl->out_anchor_host = anchor;
        gCtrl->out_frames = 0ULL;
        gCtrl->out_written = 0ULL;
        __asm__ volatile("dmb ishst" ::: "memory");
        gCtrl->out_seq += 1u;

        __atomic_store_n(&gPacerReanchorHost, anchor, __ATOMIC_RELEASE);
        __atomic_store_n(&gPacerNeedReanchor, 1u, __ATOMIC_RELEASE);
        __atomic_or_fetch(&gCtrl->state, ViolinAudioOutputRunning | ViolinAudioOutputReady, __ATOMIC_ACQ_REL);
        thread_wakeup(reinterpret_cast<event_t>(&gPumpWakeEvent));
        return 0;
    }
    if (selector == ViolinAudioStopOutput) {
        __atomic_and_fetch(&gCtrl->state, ~static_cast<uint32_t>(ViolinAudioOutputRunning), __ATOMIC_ACQ_REL);
        xring_audio_engine_stop_output();
        return 0;
    }
    if (selector == ViolinAudioStartInput) {
        if (gInRing) {
            memset(gInRing, 0, kInRingBytes);
        }
        const uint64_t anchor = mach_absolute_time();
        const bool outRun = (prevState & ViolinAudioOutputRunning) != 0u;
        const uint64_t startPos = xring_audio_mic_start_frame(
            outRun, anchor, gCtrl->out_anchor_host, gTicksPerFrameQ32);

        gCtrl->in_seq += 1u;
        __asm__ volatile("dmb ishst" ::: "memory");
        gCtrl->in_anchor_host = anchor;
        gCtrl->in_frames = startPos;
        gCtrl->in_written = startPos;
        __asm__ volatile("dmb ishst" ::: "memory");
        gCtrl->in_seq += 1u;

        if (!outRun) {
            /* Input-only capture: also anchor GetZeroTimeStamp()'s out_anchor_host so sampleTime starts at 0 */
            gCtrl->out_seq += 1u;
            __asm__ volatile("dmb ishst" ::: "memory");
            gCtrl->out_anchor_host = anchor;
            __asm__ volatile("dmb ishst" ::: "memory");
            gCtrl->out_seq += 1u;
            __atomic_store_n(&gPacerReanchorHost, anchor, __ATOMIC_RELEASE);
            __atomic_store_n(&gPacerNeedReanchor, 1u, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&gMicStartPos, startPos, __ATOMIC_RELAXED);
        __atomic_store_n(&gMicPeak, 0u, __ATOMIC_RELAXED);
        __atomic_or_fetch(&gCtrl->state, ViolinAudioInputRunning | ViolinAudioInputReady, __ATOMIC_ACQ_REL);
        thread_wakeup(reinterpret_cast<event_t>(&gPumpWakeEvent));
        return 0;
    }
    if (selector == ViolinAudioStopInput) {
        __atomic_and_fetch(&gCtrl->state, ~static_cast<uint32_t>(ViolinAudioInputRunning), __ATOMIC_ACQ_REL);
        __atomic_store_n(&gMicSource, 0u, __ATOMIC_RELAXED);
        return 0;
    }
    return -1;
}

static void audioPumpThread(void *, wait_result_t)
{
    int16_t periodBuf[VIOLIN_AUDIO_PERIOD_FRAMES * VIOLIN_AUDIO_OUT_CHANNELS];

    while (__atomic_load_n(&gPumpRunning, __ATOMIC_ACQUIRE)) {
        if (!gCtrl || !gOutRing || !gInRing) {
            IOSleep(10u);
            continue;
        }

        uint32_t st = __atomic_load_n(&gCtrl->state, __ATOMIC_ACQUIRE);
        bool outRun = (st & ViolinAudioOutputRunning) != 0u;
        bool inRun  = (st & ViolinAudioInputRunning) != 0u;
        uint32_t knobHw = __atomic_load_n(&violin_knob_audio_hw, __ATOMIC_ACQUIRE);

        bool gpioReady = (xring_gpio_banks_ready != 0u);
        if (!gpioReady && knobHw != 0u && gIsQemu == 0u) {
            gpioReady = (xring_gpio_probe_all() != 0u);
        }
        bool pmicReady = (__atomic_load_n(&xring_pmic_ready, __ATOMIC_ACQUIRE) != 0u);

        xring_audio_hw_gate_input_t gateIn = {
            outRun,
            inRun,
            knobHw,
            (gIsQemu != 0u),
            gpioReady,
            pmicReady
        };
        xring_audio_hw_gate_decision_t dec = {};
        (void)xring_audio_hw_gate_evaluate(&gHwGate, &gateIn, &dec);

        if (dec.need_hw_shutdown) {
            xring_audio_engine_shutdown_runtime();
            syncControlHwModeFlag(false);
        }

        if (dec.need_hw_bringup) {
            int hwRc = xring_audio_engine_try_bringup_runtime(gIsQemu);
            bool hwOk = (hwRc == 0) && (__atomic_load_n(&xring_audio_hw_state, __ATOMIC_ACQUIRE) != 0u);
            xring_audio_hw_gate_on_bringup_result(&gHwGate, hwOk);
            syncControlHwModeFlag(hwOk);
            if (hwOk && outRun) {
                if (xring_audio_engine_start_output() < 0) {
                    xring_audio_hw_gate_on_bringup_result(&gHwGate, false);
                    syncControlHwModeFlag(false);
                } else {
                    /* Wave 2.6j: mid-stream audio.hw=0->1 switch re-anchors pacer & trims
                     * stale ring lag without ever advancing out_frames past out_written. */
                    const uint64_t nowH = mach_absolute_time();
                    __atomic_store_n(&gPacerReanchorHost, nowH, __ATOMIC_RELEASE);
                    __atomic_store_n(&gPacerNeedReanchor, 1u, __ATOMIC_RELEASE);
                    const uint64_t wrLim = __atomic_load_n(&gCtrl->out_written, __ATOMIC_ACQUIRE);
                    const uint64_t lead = static_cast<uint64_t>(VIOLIN_AUDIO_DEFAULT_LEAD_FRAMES);
                    if (wrLim > lead) {
                        const uint64_t targetRd = wrLim - lead;
                        if (targetRd > gCtrl->out_frames) {
                            gCtrl->out_frames = targetRd;
                        }
                    }
                }
            }
            if (!outRun && !inRun) {
                continue;
            }
        }

        if (dec.action == XRING_AUDIO_GATE_DEFER_WAIT) {
            IOSleep(dec.defer_sleep_ms);
            continue;
        }

        if (dec.should_park) {
            assert_wait(reinterpret_cast<event_t>(&gPumpWakeEvent), THREAD_UNINT);
            uint32_t stCheck = __atomic_load_n(&gCtrl->state, __ATOMIC_ACQUIRE);
            bool outCheck = (stCheck & ViolinAudioOutputRunning) != 0u;
            bool inCheck  = (stCheck & ViolinAudioInputRunning) != 0u;
            uint32_t knobCheck = __atomic_load_n(&violin_knob_audio_hw, __ATOMIC_ACQUIRE);
            if (__atomic_load_n(&gPumpRunning, __ATOMIC_ACQUIRE) &&
                !xring_audio_hw_gate_needs_wake(&gHwGate, outCheck, inCheck, knobCheck)) {
                __atomic_add_fetch(&violin_audio_idle_sleeps, 1ULL, __ATOMIC_RELAXED);
                (void)thread_block(THREAD_CONTINUE_NULL);
            } else {
                clear_wait(current_thread(), THREAD_AWAKENED);
            }
            __atomic_store_n(&gPacerNeedReanchor, 1u, __ATOMIC_RELEASE);
            continue;
        }

        if (__atomic_exchange_n(&gPacerNeedReanchor, 0u, __ATOMIC_ACQ_REL) != 0u) {
            uint64_t anchor = __atomic_load_n(&gPacerReanchorHost, __ATOMIC_ACQUIRE);
            if (anchor == 0ULL) {
                anchor = outRun ? gCtrl->out_anchor_host : (inRun ? gCtrl->in_anchor_host : mach_absolute_time());
            }
            if (anchor == 0ULL) {
                anchor = mach_absolute_time();
            }
            (void)xring_audio_pacer_reanchor(&gPacer, anchor);
        }

        xring_audio_pacer_step_t pStep = {};
        (void)xring_audio_pacer_step(&gPacer, mach_absolute_time(), &pStep);
        if (pStep.should_sleep) {
            clock_delay_until(pStep.deadline_host);
        }

        st = __atomic_load_n(&gCtrl->state, __ATOMIC_ACQUIRE);
        outRun = (st & ViolinAudioOutputRunning) != 0u;
        inRun  = (st & ViolinAudioInputRunning) != 0u;
        if (!outRun && !inRun) {
            continue;
        }

        if (pStep.did_catchup_reset && pStep.skipped_periods > 0ULL) {
            const uint64_t skipFrames = pStep.skipped_periods * static_cast<uint64_t>(VIOLIN_AUDIO_PERIOD_FRAMES);
            if (outRun) {
                gCtrl->out_late += 1u;
                uint64_t clearCnt = (skipFrames >= VIOLIN_AUDIO_RING_FRAMES)
                                  ? static_cast<uint64_t>(VIOLIN_AUDIO_RING_FRAMES)
                                  : skipFrames;
                uint64_t rd0 = gCtrl->out_frames;
                for (uint64_t k = 0ULL; k < clearCnt; ++k) {
                    uint32_t idx = static_cast<uint32_t>((rd0 + k) % VIOLIN_AUDIO_RING_FRAMES);
                    gOutRing[2u * idx + 0u] = 0;
                    gOutRing[2u * idx + 1u] = 0;
                }
                gCtrl->out_frames = rd0 + skipFrames;
            }
            if (inRun) {
                gCtrl->in_late += 1u;
                gCtrl->in_written += skipFrames;
                gCtrl->in_frames = gCtrl->in_written;
            }
        }

        gPumpTicks++;
        __atomic_add_fetch(&violin_audio_pacer_periods, 1ULL, __ATOMIC_RELAXED);

        if (outRun) {
            const bool hwStreaming = (__atomic_load_n(&xring_audio_hw_state, __ATOMIC_ACQUIRE) == 2u);
            const uint32_t needBlks = hwStreaming ? xring_audio_engine_blocks_needed() : 1u;
            bool consumedPrimary = false;

            for (uint32_t b = 0u; b < needBlks; ++b) {
                uint64_t rd = gCtrl->out_frames;
                uint64_t wrLim = __atomic_load_n(&gCtrl->out_written, __ATOMIC_ACQUIRE);
                /* Only consume from gOutRing when valid frames exist (or steady-state 1st block
                 * before first HAL write); never advance out_frames past out_written on catch-up! */
                bool canConsume = (!hwStreaming) ||
                                  (wrLim == 0ULL && b == 0u) ||
                                  (rd + VIOLIN_AUDIO_PERIOD_FRAMES <= wrLim);
                const int16_t *pcmPtr = nullptr;
                if (canConsume) {
                    for (uint32_t i = 0u; i < VIOLIN_AUDIO_PERIOD_FRAMES; ++i) {
                        uint32_t idx = static_cast<uint32_t>((rd + i) % VIOLIN_AUDIO_RING_FRAMES);
                        periodBuf[2u * i + 0u] = gOutRing[2u * idx + 0u];
                        periodBuf[2u * i + 1u] = gOutRing[2u * idx + 1u];
                        gOutRing[2u * idx + 0u] = 0;
                        gOutRing[2u * idx + 1u] = 0;
                    }
                    gCtrl->out_frames = rd + VIOLIN_AUDIO_PERIOD_FRAMES;
                    pcmPtr = periodBuf;
                    consumedPrimary = true;
                    uint32_t nzBlk = 0u;
                    for (uint32_t i = 0u; i < VIOLIN_AUDIO_PERIOD_FRAMES; ++i) {
                        if ((periodBuf[2u * i + 0u] | periodBuf[2u * i + 1u]) != 0) {
                            nzBlk++;
                        }
                    }
                    if (nzBlk != 0u) {
                        __atomic_add_fetch(&gOutNonZeroPeriods, 1ULL, __ATOMIC_RELAXED);
                        __atomic_add_fetch(&gOutNonZeroFrames, static_cast<uint64_t>(nzBlk), __ATOMIC_RELAXED);
                    }
                }
                if (hwStreaming) {
                    if (xring_audio_engine_pump_period(pcmPtr, VIOLIN_AUDIO_PERIOD_FRAMES) < 0) {
                        xring_audio_hw_gate_on_bringup_result(&gHwGate, false);
                        syncControlHwModeFlag(false);
                        break;
                    }
                }
            }
            if (!consumedPrimary) {
                memset(periodBuf, 0, sizeof(periodBuf));
            }
            if (inRun) {
                uint64_t wr = gCtrl->in_written;
                uint32_t pk = 0u;
                uint64_t nz = 0ULL;
                for (uint32_t i = 0u; i < VIOLIN_AUDIO_PERIOD_FRAMES; ++i) {
                    int32_t mono = (static_cast<int32_t>(periodBuf[2u * i]) + static_cast<int32_t>(periodBuf[2u * i + 1u])) >> 1;
                    gInRing[(wr + i) % VIOLIN_AUDIO_RING_FRAMES] = static_cast<int16_t>(mono);
                    uint32_t mag = (mono < 0) ? static_cast<uint32_t>(-mono) : static_cast<uint32_t>(mono);
                    if (mag > pk) pk = mag;
                    if (mag != 0u) nz++;
                }
                gCtrl->in_written = wr + VIOLIN_AUDIO_PERIOD_FRAMES;
                gCtrl->in_frames = gCtrl->in_written;
                __atomic_add_fetch(&gMicPeriods, 1ULL, __ATOMIC_RELAXED);
                __atomic_add_fetch(&gMicNonZero, nz, __ATOMIC_RELAXED);
                if (pk > __atomic_load_n(&gMicPeak, __ATOMIC_RELAXED)) {
                    __atomic_store_n(&gMicPeak, pk, __ATOMIC_RELAXED);
                }
                __atomic_store_n(&gMicSource, 1u, __ATOMIC_RELAXED);
            }
        } else if (inRun) {
            uint64_t wr = gCtrl->in_written;
            for (uint32_t i = 0u; i < VIOLIN_AUDIO_PERIOD_FRAMES; ++i) {
                gInRing[(wr + i) % VIOLIN_AUDIO_RING_FRAMES] = 0;
            }
            gCtrl->in_written = wr + VIOLIN_AUDIO_PERIOD_FRAMES;
            gCtrl->in_frames = gCtrl->in_written;
            __atomic_add_fetch(&gMicPeriods, 1ULL, __ATOMIC_RELAXED);
            __atomic_store_n(&gMicSource, 2u, __ATOMIC_RELAXED);
        }
    }
    thread_terminate(current_thread());
}

} // namespace

class ViolinAudioService : public IOService {
    OSDeclareDefaultStructors(ViolinAudioService)
public:
    bool publishAudio()
    {
        setProperty("NativeSandboxGrantProcess", "audiomxd,mediaserverd");
        setProperty("IOUserClientClass", VIOLIN_AUDIO_UC_CLASS);
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(ViolinAudioService, IOService)

class ViolinAudioUserClient : public IOUserClient {
    OSDeclareDefaultStructors(ViolinAudioUserClient)
    task_t owner_ = nullptr;
    ViolinAudioClient client_ = { 0u, 0u };

public:
    bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override
    {
        if (!IOUserClient::initWithTask(task, security, type, properties)) {
            return false;
        }
        owner_ = task;
        client_.directions = 0u;
        client_.closed = 0u;
        return true;
    }

    bool start(IOService *provider) override
    {
        if (!OSDynamicCast(ViolinAudioService, provider) || !IOUserClient::start(provider)) {
            return false;
        }
        setProperty("NativeSandboxGrant", kOSBooleanTrue);
        setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
        __atomic_add_fetch(&violin_audio_svc_opens, 1u, __ATOMIC_RELAXED);
        return true;
    }

    IOReturn clientClose() override
    {
        if (gAudioLock) {
            IOLockLock(gAudioLock);
            violin_audio_client_close(&gUsers, &client_, engineRequestLocked);
            IOLockUnlock(gAudioLock);
        }
        __atomic_add_fetch(&violin_audio_svc_closes, 1u, __ATOMIC_RELAXED);
        terminate();
        return kIOReturnSuccess;
    }

    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override
    {
        if (!options || !memory) return kIOReturnBadArgument;
        IOBufferMemoryDescriptor *m = nullptr;
        if (type == ViolinAudioMemoryControl)     m = gMemControl;
        else if (type == ViolinAudioMemoryOutput) m = gMemOut;
        else if (type == ViolinAudioMemoryInput)  m = gMemIn;
        if (!m) return kIOReturnBadArgument;
        m->retain();
        *options = 0u;
        *memory = m;
        __atomic_add_fetch(&violin_audio_svc_maps, 1u, __ATOMIC_RELAXED);
        return kIOReturnSuccess;
    }

    IOReturn externalMethod(uint32_t selector,
                            IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *,
                            OSObject *,
                            void *) override
    {
        if (!args) return kIOReturnBadArgument;
        __atomic_add_fetch(&violin_audio_svc_reqs, 1u, __ATOMIC_RELAXED);

        if (selector == ViolinAudioSetHostClock) {
            if (args->scalarInputCount != 1u || args->structureInputSize != 0u) {
                return kIOReturnBadArgument;
            }
            return setHostClock(owner_, args->scalarInput[0]);
        }
        if (selector == ViolinAudioProbeClockPools) {
            if (args->scalarInputCount != 2u || args->structureInputSize != 0u ||
                !args->scalarOutput || args->scalarOutputCount < 2u) {
                return kIOReturnBadArgument;
            }
            uint64_t outBits[2] = { 0ULL, 0ULL };
            IOReturn r = probeSecondaryClockPools(owner_, args->scalarInput[0], args->scalarInput[1], outBits);
            args->scalarOutput[0] = outBits[0];
            args->scalarOutput[1] = outBits[1];
            args->scalarOutputCount = 2u;
            return r;
        }
        if (selector > ViolinAudioStopInput || args->scalarInputCount != 0u || args->structureInputSize != 0u) {
            return kIOReturnBadArgument;
        }
        if (!gAudioLock) return kIOReturnNotReady;
        IOLockLock(gAudioLock);
        int rc = violin_audio_client_request(&gUsers, &client_, selector, engineRequestLocked);
        IOLockUnlock(gAudioLock);
        return (rc == 0) ? kIOReturnSuccess : kIOReturnNotReady;
    }
};
OSDefineMetaClassAndStructors(ViolinAudioUserClient, IOUserClient)

extern "C" int violin_audio_v2_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;
    int rc = xring_audio_pacer_run_selftest(&passed);
    if (passed_out != nullptr) {
        *passed_out = passed;
    }
    __atomic_store_n(&violin_audio_v2_selftest_ok, (rc == 0 && passed == 10u) ? 1u : 0u, __ATOMIC_RELEASE);
    return rc;
}

extern "C" int32_t violin_audio_boot_init(void)
{
    if (violin_audio_svc_state != 0) {
        return violin_audio_svc_state;
    }

    uint32_t audioEn = 1u;
    (void)PE_parse_boot_argn("violin_audio", &audioEn, sizeof(audioEn));
    if (audioEn == 0u) {
        kprintf("[VIOLIN_AUDIO_SVC] disabled via violin_audio=0\n");
        return 0;
    }

    uint32_t v2Pass = 0u;
    int v2Rc = violin_audio_v2_selftest(&v2Pass);
    kprintf("[VIOLIN_AUDIO_V2] selftest=%s(%u/10,rc=%d)\n",
            (v2Rc == 0 && v2Pass == 10u) ? "PASS" : "FAIL", v2Pass, v2Rc);

    uint32_t hwStPass = 0u;
    int hwStRc = xring_audio_hw_selftest(&hwStPass);
    kprintf("[XRING_AUDIO_HW] selftest=%s(%u/8,rc=%d)\n",
            (hwStRc == 0 && hwStPass == 8u) ? "PASS" : "FAIL", hwStPass, hwStRc);

    uint32_t roProbe = 0u, roLms = 0u, hwEn = 0u, patchAt = 1u, isQemu = 0u;
    (void)PE_parse_boot_argn("violin_audio_ro_probe", &roProbe, sizeof(roProbe));
    (void)PE_parse_boot_argn("violin_audio_ro_lms", &roLms, sizeof(roLms));
    bool hasHwArg = PE_parse_boot_argn("violin_audio_hw", &hwEn, sizeof(hwEn));
    if (!hasHwArg) {
        hasHwArg = PE_parse_boot_argn("audio.hw", &hwEn, sizeof(hwEn));
    }
    (void)PE_parse_boot_argn("violin_audio_patch_at", &patchAt, sizeof(patchAt));
    (void)PE_parse_boot_argn("violin_qemu", &isQemu, sizeof(isQemu));
    if (!hasHwArg) {
        /* Wave 2.6k: auto-enable real hardware audio on real silicon (QEMU stays 0u) */
        hwEn = (isQemu == 0u) ? 1u : 0u;
    }
    uint32_t transportArg = 0u;
    if (PE_parse_boot_argn("violin_audio_transport", &transportArg, sizeof(transportArg))) {
        __atomic_store_n(&violin_knob_audio_transport, vah_transport_clamp(transportArg), __ATOMIC_RELEASE);
    }
    gIsQemu = isQemu;
    gRoProbeArg = roProbe;
    gHwArg = hwEn;
    gPatchSecondaryPools = (patchAt != 0u);
    __atomic_store_n(&violin_knob_audio_hw, (hwEn != 0u) ? 1u : 0u, __ATOMIC_RELEASE);

    computeHostClockRate();

    const uint64_t bootNow = mach_absolute_time();
    (void)xring_audio_pacer_init(&gPacer, gHwFreqHz, VIOLIN_AUDIO_RATE,
                                 VIOLIN_AUDIO_PERIOD_FRAMES, XRING_APACER_DEFAULT_MAX_CATCHUP,
                                 bootNow);
    xring_audio_hw_gate_init(&gHwGate, XRING_AUDIO_GATE_DEFAULT_DEFER_POLLS);
    __atomic_store_n(&gPacerReanchorHost, bootNow, __ATOMIC_RELEASE);
    __atomic_store_n(&gPacerNeedReanchor, 1u, __ATOMIC_RELEASE);

    (void)xring_audio_ro_probe_run(roProbe, roLms, isQemu);
    (void)xring_audio_engine_init(0u, isQemu);

    gAudioLock = IOLockAlloc();
    if (!gAudioLock) {
        violin_audio_svc_state = -2;
        return -2;
    }

    const IOOptionBits memOpts = static_cast<IOOptionBits>(kIODirectionInOut) |
                                 static_cast<IOOptionBits>(kIOMemoryKernelUserShared);
    gMemControl = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, memOpts, 4096u, 4096u);
    gMemOut     = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, memOpts, kOutRingBytes, 4096u);
    gMemIn      = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, memOpts, kInRingBytes, 4096u);
    if (!gMemControl || !gMemOut || !gMemIn) {
        violin_audio_svc_state = -3;
        kprintf("[VIOLIN_AUDIO_SVC] FAIL: ring memory alloc\n");
        return -3;
    }

    memset(gMemControl->getBytesNoCopy(), 0, 4096u);
    memset(gMemOut->getBytesNoCopy(), 0, kOutRingBytes);
    memset(gMemIn->getBytesNoCopy(), 0, kInRingBytes);
    gCtrl = static_cast<ViolinAudioControl *>(gMemControl->getBytesNoCopy());
    gOutRing = static_cast<int16_t *>(gMemOut->getBytesNoCopy());
    gInRing  = static_cast<int16_t *>(gMemIn->getBytesNoCopy());

    gCtrl->magic = VIOLIN_AUDIO_MAGIC;
    gCtrl->version = VIOLIN_AUDIO_VERSION;
    gCtrl->rate = VIOLIN_AUDIO_RATE;
    gCtrl->out_channels = VIOLIN_AUDIO_OUT_CHANNELS;
    gCtrl->in_channels = VIOLIN_AUDIO_IN_CHANNELS;
    gCtrl->period_frames = VIOLIN_AUDIO_PERIOD_FRAMES;
    gCtrl->ring_frames = VIOLIN_AUDIO_RING_FRAMES;
    gCtrl->lead_frames = VIOLIN_AUDIO_DEFAULT_LEAD_FRAMES;
    gCtrl->volume_gain_q24 = 16777216u;
    gCtrl->ticks_per_frame_q32 = gTicksPerFrameQ32;
    gCtrl->state = ViolinAudioOutputReady | ViolinAudioInputReady |
                   ((xring_audio_hw_state != 0u) ? ViolinAudioHwActive : ViolinAudioLoopbackMode);
    {
        const uint32_t treq = publishTransportKnob();
        kprintf("[VIOLIN_AUDIO_HAL] v1.6 halstats abi=%u off=%u size=%u transport=%u(thun,locked)\n",
                static_cast<unsigned>(VAH_STATS_ABI),
                static_cast<unsigned>(VAH_STATS_OFFSET),
                static_cast<unsigned>(sizeof(ViolinAudioHalStats)),
                treq);
    }

    static const char *const kClasses[2] = { VIOLIN_AUDIO_SERVICE_CLASS, VIOLIN_AUDIO_UC_CLASS };
    for (uint32_t i = 0u; i < 2u; ++i) {
        const OSSymbol *sym = OSSymbol::withCString(kClasses[i]);
        const bool taken = (sym != nullptr) && (OSMetaClass::getMetaClassWithName(sym) != nullptr);
        OSSafeReleaseNULL(sym);
        if (taken) {
            violin_audio_svc_state = -12;
            kprintf("[VIOLIN_AUDIO_SVC] FAIL: class %s already exists\n", kClasses[i]);
            return -12;
        }
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        violin_audio_svc_state = -10;
        return -10;
    }
    violin_audio_svc_static_init();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) {
        violin_audio_svc_state = -11;
        return -11;
    }

    IOPlatformExpert *platform = IOService::getPlatform();
    if (!platform) {
        violin_audio_svc_state = -4;
        return -4;
    }
    ViolinAudioService *svc = OSTypeAlloc(ViolinAudioService);
    if (!svc || !svc->init() || !svc->attach(platform)) {
        OSSafeReleaseNULL(svc);
        violin_audio_svc_state = -5;
        return -5;
    }
    if (!svc->start(platform) || !svc->publishAudio()) {
        svc->detach(platform);
        svc->release();
        violin_audio_svc_state = -6;
        return -6;
    }
    svc->release();

    __atomic_store_n(&gPumpRunning, true, __ATOMIC_RELEASE);
    thread_t thr = THREAD_NULL;
    if (kernel_thread_start(audioPumpThread, nullptr, &thr) == KERN_SUCCESS) {
        thread_deallocate(thr);
    }

    __atomic_store_n(&violin_audio_svc_state, 1, __ATOMIC_RELEASE);
    kprintf("[VIOLIN_AUDIO_SVC] PASS: ViolinAudioService published grant=audiomxd,mediaserverd hz=%llu q32=0x%llx ro=%u hw=%u\n",
            static_cast<unsigned long long>(gHwFreqHz),
            static_cast<unsigned long long>(gTicksPerFrameQ32),
            gRoProbeArg, gHwArg);
    return 1;
}

extern "C" void violin_audio_wake_pump(void)
{
    wakePumpThreadIfNeeded();
}

extern "C" size_t violin_audio_format_hb_line(char *out, size_t cap)
{
    wakePumpThreadIfNeeded();
    if (!out || cap < 64u) return 0u;
    int n = snprintf(out, cap,
                     "[VIOLIN_AUDIO] svc=%d ro=%u st=0x%x hw=%u amps=%u adsp=%u opens=%u clk=%u ticks=%u",
                     static_cast<int>(violin_audio_svc_state),
                     xring_audio_ro_probe_state,
                     xring_audio_ro_selftest_mask,
                     xring_audio_hw_state,
                     xring_audio_hw_amps_ok,
                     xring_audio_hw_adsp_on,
                     violin_audio_svc_opens,
                     violin_audio_svc_clock_patches,
                     gPumpTicks);
    return (n > 0 && static_cast<size_t>(n) < cap) ? static_cast<size_t>(n) : 0u;
}

extern "C" size_t violin_audio_format_diag(char *out, size_t cap)
{
    wakePumpThreadIfNeeded();
    if (!out || cap < 64u) {
        if (out && cap > 0u) out[0] = '\0';
        return 0u;
    }

    const uint32_t st = gCtrl ? __atomic_load_n(&gCtrl->state, __ATOMIC_ACQUIRE) : 0u;
    const uint64_t outF = gCtrl ? gCtrl->out_frames : 0ULL;
    const uint64_t inF  = gCtrl ? gCtrl->in_frames : 0ULL;
    const uint64_t maxLateUs = (gHwFreqHz >= 1000000ULL)
                             ? ((gPacer.max_wake_lateness_ticks * 1000000ULL) / gHwFreqHz)
                             : 0ULL;
    const char *modeStr = gHwGate.hw_active
                        ? "hw"
                        : (gHwGate.hw_fallback ? "virt_fb" : "virt");

    size_t pos = 0u;
    int n = snprintf(out + pos, cap - pos,
                     "audio_v2 svc=%d st_ok=%u mode=%s knob_hw=%u hw=%u stage=%u err=%d mldo8=%u adsp=%u",
                     static_cast<int>(__atomic_load_n(&violin_audio_svc_state, __ATOMIC_RELAXED)),
                     __atomic_load_n(&violin_audio_v2_selftest_ok, __ATOMIC_RELAXED),
                     modeStr,
                     __atomic_load_n(&violin_knob_audio_hw, __ATOMIC_RELAXED),
                     __atomic_load_n(&xring_audio_hw_state, __ATOMIC_RELAXED),
                     __atomic_load_n(&xring_audio_hw_stage, __ATOMIC_RELAXED),
                     static_cast<int>(__atomic_load_n(&xring_audio_hw_err, __ATOMIC_RELAXED)),
                     __atomic_load_n(&xring_audio_hw_mldo8_ok, __ATOMIC_RELAXED),
                     __atomic_load_n(&xring_audio_hw_adsp_on, __ATOMIC_RELAXED));
    if (n <= 0) {
        out[0] = '\0';
        return 0u;
    }
    pos += (static_cast<size_t>(n) < (cap - pos)) ? static_cast<size_t>(n) : (cap - pos - 1u);

    if (pos + 16u < cap) {
        n = snprintf(out + pos, cap - pos,
                     " amps=%u pll=0x%x ipc=%u rx=%u drops=%u gpio=%u pmic=%u defer=%u/%u fb=%u",
                     __atomic_load_n(&xring_audio_hw_amps_ok, __ATOMIC_RELAXED),
                     __atomic_load_n(&xring_audio_hw_pll_mask, __ATOMIC_RELAXED),
                     __atomic_load_n(&xring_audio_hw_ipc_sent, __ATOMIC_RELAXED),
                     __atomic_load_n(&xring_audio_hw_ipc_rx, __ATOMIC_RELAXED),
                     __atomic_load_n(&xring_audio_hw_dma_drops, __ATOMIC_RELAXED),
                     (xring_gpio_banks_ready != 0u) ? 1u : 0u,
                     (__atomic_load_n(&xring_pmic_ready, __ATOMIC_RELAXED) != 0u) ? 1u : 0u,
                     gHwGate.defer_wait_polls,
                     gHwGate.max_defer_polls,
                     gHwGate.fallback_count);
        if (n > 0) {
            pos += (static_cast<size_t>(n) < (cap - pos)) ? static_cast<size_t>(n) : (cap - pos - 1u);
        }
    }

    if (pos + 16u < cap) {
        n = snprintf(out + pos, cap - pos,
                     " idle_sleeps=%llu periods=%llu late=%llu resets=%llu max_late_us=%llu",
                     static_cast<unsigned long long>(__atomic_load_n(&violin_audio_idle_sleeps, __ATOMIC_RELAXED)),
                     static_cast<unsigned long long>(__atomic_load_n(&violin_audio_pacer_periods, __ATOMIC_RELAXED)),
                     static_cast<unsigned long long>(gPacer.late_wakeups),
                     static_cast<unsigned long long>(gPacer.catchup_resets),
                     static_cast<unsigned long long>(maxLateUs));
        if (n > 0) {
            pos += (static_cast<size_t>(n) < (cap - pos)) ? static_cast<size_t>(n) : (cap - pos - 1u);
        }
    }

    if (pos + 16u < cap) {
        const ViolinAudioDiag *hdiag = gCtrl
            ? reinterpret_cast<const ViolinAudioDiag *>(
                reinterpret_cast<const uint8_t *>(gCtrl) + VIOLIN_AUDIO_DIAG_OFFSET)
            : nullptr;
        n = snprintf(out + pos, cap - pos,
                     " opens=%u clk=%u(m=0x%x) hz=%llu state=0x%x out_f=%llu in_f=%llu hal_w=%u pk=%u gap=%u ovl=%u hclk=%u sk=(%d,%d) ah=(%d,%d) out_nz=%llu/%llu",
                     __atomic_load_n(&violin_audio_svc_opens, __ATOMIC_RELAXED),
                     __atomic_load_n(&violin_audio_svc_clock_patches, __ATOMIC_RELAXED),
                     __atomic_load_n(&gClockPatchMask, __ATOMIC_RELAXED),
                     static_cast<unsigned long long>(gHwFreqHz),
                     st,
                     static_cast<unsigned long long>(outF),
                     static_cast<unsigned long long>(inF),
                     hdiag ? hdiag->writes : 0u,
                     hdiag ? hdiag->mix_peak : 0u,
                     hdiag ? hdiag->gaps : 0u,
                     hdiag ? hdiag->overlaps : 0u,
                     hdiag ? hdiag->host_clock : 0u,
                     hdiag ? hdiag->skew_min : 0,
                     hdiag ? hdiag->skew_max : 0,
                     hdiag ? hdiag->ahead_min : 0,
                     hdiag ? hdiag->ahead_max : 0,
                     static_cast<unsigned long long>(__atomic_load_n(&gOutNonZeroPeriods, __ATOMIC_RELAXED)),
                     static_cast<unsigned long long>(__atomic_load_n(&gOutNonZeroFrames, __ATOMIC_RELAXED)));
        if (n > 0) {
            pos += (static_cast<size_t>(n) < (cap - pos)) ? static_cast<size_t>(n) : (cap - pos - 1u);
        }
    }

    while (pos > 0u && (out[pos - 1u] == '\n' || out[pos - 1u] == '\r')) {
        out[--pos] = '\0';
    }
    return pos;
}

extern "C" size_t violin_audio_format_mic_diag(char *out, size_t cap)
{
    wakePumpThreadIfNeeded();
    if (!out || cap < 64u) {
        if (out && cap > 0u) out[0] = '\0';
        return 0u;
    }
    const uint32_t st = gCtrl ? __atomic_load_n(&gCtrl->state, __ATOMIC_ACQUIRE) : 0u;
    const uint64_t inW = gCtrl ? gCtrl->in_written : 0ULL;
    const uint64_t inF = gCtrl ? gCtrl->in_frames : 0ULL;
    const uint32_t inLate = gCtrl ? gCtrl->in_late : 0u;
    uint32_t inMisses = 0u;
    if (gCtrl) {
        const ViolinAudioDiag *diag = reinterpret_cast<const ViolinAudioDiag *>(
            reinterpret_cast<const uint8_t *>(gCtrl) + VIOLIN_AUDIO_DIAG_OFFSET);
        inMisses = diag->in_misses;
    }
    const uint32_t srcCode = __atomic_load_n(&gMicSource, __ATOMIC_RELAXED);
    const char *srcStr = (srcCode == 3u) ? "tdm9_hw"
                       : (srcCode == 1u) ? "loopback"
                       : (srcCode == 2u) ? "virt_zero"
                       : "idle";
    int n = snprintf(out, cap,
                     "audio_mic ready=%u run=%u src=%s in_w=%llu in_f=%llu start_pos=%llu periods=%llu peak=%u nz=%llu late=%u misses=%u hw_tdm9=0 cs47_id=0x0",
                     ((st & ViolinAudioInputReady) != 0u) ? 1u : 0u,
                     ((st & ViolinAudioInputRunning) != 0u) ? 1u : 0u,
                     srcStr,
                     static_cast<unsigned long long>(inW),
                     static_cast<unsigned long long>(inF),
                     static_cast<unsigned long long>(__atomic_load_n(&gMicStartPos, __ATOMIC_RELAXED)),
                     static_cast<unsigned long long>(__atomic_load_n(&gMicPeriods, __ATOMIC_RELAXED)),
                     __atomic_load_n(&gMicPeak, __ATOMIC_RELAXED),
                     static_cast<unsigned long long>(__atomic_load_n(&gMicNonZero, __ATOMIC_RELAXED)),
                     inLate,
                     inMisses);
    if (n <= 0) {
        out[0] = '\0';
        return 0u;
    }
    size_t len = (static_cast<size_t>(n) < cap) ? static_cast<size_t>(n) : (cap - 1u);
    while (len > 0u && (out[len - 1u] == '\n' || out[len - 1u] == '\r')) {
        out[--len] = '\0';
    }
    return len;
}

/* ------------------------------------------------------------------ v1.6 HAL diag */

extern "C" int violin_audio_apply_transport_knob(void)
{
    const uint32_t req = publishTransportKnob();
    kprintf("[VIOLIN_AUDIO_HAL] audio.transport=%u (thun,locked) ctrl=%u\n",
            req, gCtrl ? 1u : 0u);
    return 0;
}

extern "C" size_t violin_audio_format_hal_diag(char *out, size_t cap)
{
    if (!out || cap == 0u) return 0u;
    return vah_format_hal(halStats(), __atomic_load_n(&violin_knob_audio_transport, __ATOMIC_RELAXED), out, cap);
}

extern "C" size_t violin_audio_format_halio_diag(char *out, size_t cap)
{
    if (!out || cap == 0u) return 0u;
    return vah_format_halio(halStats(), out, cap);
}

extern "C" size_t violin_audio_format_props_diag(char *out, size_t cap)
{
    if (!out || cap == 0u) return 0u;
    const ViolinAudioDiag *d = gCtrl
        ? reinterpret_cast<const ViolinAudioDiag *>(reinterpret_cast<const uint8_t *>(gCtrl) + VIOLIN_AUDIO_DIAG_OFFSET)
        : nullptr;
    return vah_format_props(d, out, cap);
}

extern "C" size_t violin_audio_format_trace_diag(char *out, size_t cap)
{
    if (!out || cap == 0u) return 0u;
    const ViolinAudioTrace *t = gCtrl
        ? reinterpret_cast<const ViolinAudioTrace *>(reinterpret_cast<const uint8_t *>(gCtrl) + VIOLIN_AUDIO_TRACE_OFFSET)
        : nullptr;
    const uint32_t page = __atomic_fetch_add(&gTracePageCursor, 1u, __ATOMIC_RELAXED);
    return vah_format_trace_page(t, t ? (page % vah_trace_pages(t)) : 0u, out, cap);
}
