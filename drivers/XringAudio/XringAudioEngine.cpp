// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringAudioEngine.cpp (v1.6) — Real Hardware NS-EL1 Audio Bring-Up Engine for Xiaomi Pad 7S Pro
 *                               (violin / O81A / XRING O1: HiFi5 ADSP + 6x Cirrus CS35L42 A1 on TDM7).
 *
 * Layer-2 Upgrades over v1.4/v1.5 (grounded in cs35l42-audit.md / #206 / #207):
 *   1. Accurate CS35L42 A1 (0x00035A42 rev 0xA1) identification & DEVID/REVID verification across
 *      all 6 amps (I2C0 0x40..42, I2C1 0x40..42; Cirrus cs35l43-compatible 32-bit BE register map).
 *   2. HARD TWEETER SAFETY GATE in DSP-bypass mode (DACPCM1_INPUT = 0x08):
 *        - active_play_mask = ready_mask & XRING_O81A_WOOFER_MASK (0x2B = BRL/BLL/TRL/TLL ONLY).
 *        - Direct-coupled Goertek tweeters BLH (idx 2, I2C0 0x42) & TLH (idx 4, I2C1 0x41) stay
 *          HARD-MUTED & POWERED DOWN (DACPCM1=0, AMP_EN=0, GLOBAL_EN=0) — ZERO low-frequency energy
 *          or 11 V boost reaches tweeters without Halo DSP crossover!
 *   3. Fault mask fix: XRING_CS35L42_EINT1_ERRORS = 0x1C700000u (adds BST_OVP bit 20 + BST_DCM_UVP bit 21).
 *   4. W1C clear IRQ1_EINT_1/2/3 (0x10010/14/18 = 0xFFFFFFFF) at end of init AND immediately before
 *      powerUpAmpsAndVerifyPll() so stale PLL_UNLOCK from a prior stop_output() never breaks stream #2+.
 *   5. AMP_CTRL (0x6000) AMP_HPF_PCM_EN (0x8000) DC blocker + ALIVE_DCIN_WD (0x7424) WD_MODE=3 (0xC00).
 *   6. Amp-0 POR readback of AMP_CTRL (0x6000) and BLOCK_ENABLES (0x2018) exposed in diag.audio.hw
 *      alongside play_mask=0x%x.
 *
 * Strictly zero new OSMetaClass subclasses; compiled with -mgeneral-regs-only -mstrict-align
 * -fno-sanitize=all -fno-sanitize=undefined; strictly fail-closed on QEMU or any hardware error.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSSharedPtr.h>
#include <libkern/libkern.h>
#include <stdint.h>
#include <string.h>

#include "XringGpio.h"
#include "XringAudioI2cBe32Core.h"
#include "XringAudioPinctrlCore.h"
#include "ViolinAudioAbi.h"
#include "XringCs35l42V16Core.h"

extern "C" {
void kprintf(const char *fmt, ...);
int xring_pmic_ro_read_ns(uint16_t addr, uint8_t *out, size_t len);
__attribute__((weak)) int xring_pmic_audio_enable_mldo8(void)
{
    return -1;
}
void violin_audio_wake_pump(void);

/* Existing audio-v2 contract symbols (100% preserved) */
volatile uint32_t xring_audio_hw_state = 0u; /* 0=virtual, 1=hw_ready, 2=hw_streaming */
volatile uint32_t xring_audio_hw_amps_ok = 0u;
volatile uint32_t xring_audio_hw_adsp_on = 0u;
volatile uint32_t xring_audio_hw_ipc_sent = 0u;
volatile uint32_t xring_audio_hw_dma_drops = 0u;

/* Hardware bring-up telemetry & Phase 2 plugin symbols */
volatile uint32_t xring_audio_hw_stage = XRING_AUD_STAGE_IDLE;
volatile int32_t  xring_audio_hw_err = XRING_AUD_OK;
volatile uint32_t xring_audio_hw_ipc_rx = 0u;
volatile uint32_t xring_audio_hw_pll_mask = 0u;
volatile uint32_t xring_audio_hw_mldo8_ok = 0u;
volatile uint32_t xring_audio_hw_selftest_ok = 0u;

int    xring_audio_engine_init(uint32_t hwEnable, uint32_t isQemu);
int    xring_audio_engine_try_bringup_runtime(uint32_t isQemu);
void   xring_audio_engine_shutdown_runtime(void);
int    xring_audio_engine_start_output(void);
void   xring_audio_engine_stop_output(void);
int    xring_audio_engine_pump_period(const int16_t *stereo48k, uint32_t frames);
int    xring_audio_hw_selftest(uint32_t *passed_out);
size_t xring_audio_hw_format_diag(char *out, size_t cap);
}

namespace {

static constexpr uint64_t kCmaBasePa         = XRING_FK_CMA_BASE; /* 0x5F800000 (RED-4 Bank-0) */
static constexpr uint32_t kCmaPeriodFrames   = VIOLIN_AUDIO_PERIOD_FRAMES; /* 480 frames = 10.0 ms */
static constexpr uint16_t kCmaPeriodCount    = 8u;
static constexpr uint32_t kCmaMapBytes       = 0x00010000u; /* 64 KiB >= 32 + 480*16*8 (61472 B) */
static constexpr uint32_t kO81aTdm7BclkHz    = 6144000u; /* 48000 * 4ch * 32-bit */
static constexpr uint32_t kAdspVoteMaxMs     = 1000u;
static constexpr uint32_t kAdspBootMaxMs     = 1000u;
static constexpr uint32_t kIpcReplyMaxMs     = 300u;
static constexpr uint32_t kCs35ProbeMaxMs    = 200u;

struct RwWindow {
    IOMemoryMap *map = nullptr;
    uintptr_t base = 0u;
    uint64_t size = 0u;

    bool mapDevice(uint64_t pa, uint64_t sz)
    {
        if (map != nullptr) return base != 0u;
        OSSharedPtr<IOMemoryDescriptor> desc(
            IOMemoryDescriptor::withPhysicalAddress(pa, sz, kIODirectionInOut), OSNoRetain);
        if (!desc) return false;
        map = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
        if (!map) return false;
        base = static_cast<uintptr_t>(map->getVirtualAddress());
        size = sz;
        return base != 0u;
    }

    bool mapWc(uint64_t pa, uint64_t sz, bool readOnly = false)
    {
        if (map != nullptr) return base != 0u;
        IODirection dir = readOnly ? kIODirectionIn : kIODirectionInOut;
        OSSharedPtr<IOMemoryDescriptor> desc(
            IOMemoryDescriptor::withPhysicalAddress(pa, sz, dir), OSNoRetain);
        if (!desc) return false;
        IOOptionBits baseOpts = kIOMapAnywhere | (readOnly ? kIOMapReadOnly : 0u);
        map = desc->map(baseOpts | kIOMapWriteCombineCache);
        if (!map) {
            map = desc->map(baseOpts | kIOMapInhibitCache);
        }
        if (!map) return false;
        base = static_cast<uintptr_t>(map->getVirtualAddress());
        size = sz;
        return base != 0u;
    }

    void unmap()
    {
        if (map != nullptr) {
            map->release();
            map = nullptr;
        }
        base = 0u;
        size = 0u;
    }

    uint32_t rd32(uint32_t off) const
    {
        if (base == 0u || static_cast<uint64_t>(off) + 4ULL > size) return 0u;
        uint32_t v = *reinterpret_cast<const volatile uint32_t *>(base + off);
        __asm__ volatile("dsb ld" ::: "memory");
        return v;
    }

    void wr32(uint32_t off, uint32_t val) const
    {
        if (base == 0u || static_cast<uint64_t>(off) + 4ULL > size) return;
        __asm__ volatile("dsb st" ::: "memory");
        *reinterpret_cast<volatile uint32_t *>(base + off) = val;
        __asm__ volatile("dsb sy" ::: "memory");
    }
};

static uint32_t rwRd32(void *ctx, uint32_t off) { return static_cast<const RwWindow *>(ctx)->rd32(off); }
static void rwWr32(void *ctx, uint32_t off, uint32_t v) { static_cast<const RwWindow *>(ctx)->wr32(off, v); }
static void delayUsCb(void *, uint32_t us) { IODelay((us > 1000u) ? 1000u : us); }
static void adaptiveDelayUsCb(void *, uint32_t us)
{
    if (us >= 1000u) {
        IOSleep(us / 1000u);
    } else if (us > 0u) {
        IODelay(us);
    }
}
static void yieldMsCb(void *, uint32_t ms) { IOSleep((ms == 0u) ? 1u : ms); }

/* Wave 2.6L: ARMv9.2 (XRING O1) explicit Clean-to-PoC for CMA 0x5F800000 (MAIR_WRITECOMB=0x40
 * has reserved Inner=0b0000 on ARMv9.2). Uses dc cvac ONLY (NEVER dc ivac!) + dsb sy. */
static void cmaCleanPocCb(const volatile void *addr, size_t len)
{
    if (!addr || len == 0u) return;
    uintptr_t start = reinterpret_cast<uintptr_t>(addr) & ~static_cast<uintptr_t>(63u);
    uintptr_t end   = reinterpret_cast<uintptr_t>(addr) + len;
    __asm__ volatile("dsb ishst" ::: "memory");
    for (uintptr_t p = start; p < end; p += 64u) {
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

struct NsPinTileCtx {
    RwWindow tiles[XRING_PIN_TILE_COUNT];

    void unmapAll()
    {
        for (uint32_t i = 0u; i < XRING_PIN_TILE_COUNT; ++i) {
            tiles[i].unmap();
        }
    }
};

static uint32_t pinNsRd32(void *ctx, uint8_t tile, uint16_t off)
{
    if (tile >= XRING_PIN_TILE_COUNT || off >= XRING_PIN_NS_SIZE_LIMIT) {
        return 0u;
    }
    auto *pt = static_cast<NsPinTileCtx *>(ctx);
    if (pt->tiles[tile].base == 0u) {
        uint64_t pa = xring_audio_pin_tile_phys(tile);
        if (pa == 0ULL || !pt->tiles[tile].mapDevice(pa, 0x1000ULL)) {
            return 0u;
        }
    }
    return pt->tiles[tile].rd32(off);
}

static void pinNsWr32(void *ctx, uint8_t tile, uint16_t off, uint32_t val)
{
    if (tile >= XRING_PIN_TILE_COUNT || off >= XRING_PIN_NS_SIZE_LIMIT) {
        return;
    }
    auto *pt = static_cast<NsPinTileCtx *>(ctx);
    if (pt->tiles[tile].base == 0u) {
        uint64_t pa = xring_audio_pin_tile_phys(tile);
        if (pa == 0ULL || !pt->tiles[tile].mapDevice(pa, 0x1000ULL)) {
            return;
        }
    }
    pt->tiles[tile].wr32(off, val);
}

struct EngineState {
    IOLock *lock = nullptr;
    bool bootStandbyLogged = false;
    bool hwReady = false;
    bool adspPowered = false;
    RwWindow wCrg;
    RwWindow wI2c[2];
    RwWindow wLpis;
    RwWindow wVote;
    RwWindow wIpc1;
    RwWindow wMbx;
    RwWindow wCma;
    xring_ai2c_bus_t i2cBus[2];
    xring_adsp_boot_state_t adspBoot;
    xring_audio_adsp_diag_t adspDiag;
    xring_audio_stream_state_t strm;
    uint32_t relBlksBase;
    uint32_t relBlks;
    xring_audio_ipc_rx_stats_t rxStats;
    uint32_t ipc1Id = 0u;
    uint32_t cs35DetMask = 0u;
    uint32_t cs35L42Mask = 0u;
    uint32_t cs35Devid[XRING_O81A_CS35_AMPS] = {};
    uint32_t cs35Revid[XRING_O81A_CS35_AMPS] = {};
    uint32_t cs35FirstDevid = 0u;
    uint32_t cs35FirstRevid = 0u;
    uint32_t porAmpCtrl = 0u;
    uint32_t porBlockEnables = 0u;
    uint32_t i2cCrgRo[4] = {};
    uint32_t i2cAbort[2] = {};
    uint32_t ampReadyMask = 0u;
    uint32_t activePlayMask = 0u;
    uint32_t ampPllMask = 0u;
    uint8_t  mldo8Reg = 0u;
    bool     adspImgCopied = false;
    xring_audio_first_fault_t firstFault = {};
    uint32_t streamPeriods = 0u;
    uint32_t healthFaults = 0u;
};

static EngineState gEng;

struct ScopedEngLock {
    IOLock *l;
    explicit ScopedEngLock(IOLock *lk) : l(lk)
    {
        if (l != nullptr) {
            IOLockLock(l);
        }
    }
    ~ScopedEngLock()
    {
        if (l != nullptr) {
            IOLockUnlock(l);
        }
    }
};

static void ensureEngLock()
{
    if (__atomic_load_n(&gEng.lock, __ATOMIC_ACQUIRE) == nullptr) {
        IOLock *lk = IOLockAlloc();
        if (lk != nullptr) {
            IOLock *expected = nullptr;
            if (!__atomic_compare_exchange_n(&gEng.lock, &expected, lk, false,
                                             __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                IOLockFree(lk);
            }
        }
    }
}

static void setStageErr(xring_audio_hw_stage_t st, xring_audio_hw_err_t err)
{
    __atomic_store_n(&xring_audio_hw_stage, static_cast<uint32_t>(st), __ATOMIC_RELEASE);
    __atomic_store_n(&xring_audio_hw_err, static_cast<int32_t>(err), __ATOMIC_RELEASE);
}

static void recordFirstFault(xring_audio_hw_stage_t st, uint32_t sub, xring_audio_hw_err_t err,
                             uint32_t ampIdx, uint32_t reg, uint32_t val, int32_t auxRc)
{
    (void)xring_audio_first_fault_record(
        &gEng.firstFault, static_cast<uint32_t>(st), sub, static_cast<int32_t>(err),
        ampIdx, reg, val, auxRc);
}

static int cs35I2cXfer(void *ctx, uint8_t busId, uint8_t addr7,
                       const uint8_t *tx, size_t txLen, uint8_t *rx, size_t rxLen)
{
    auto *e = static_cast<EngineState *>(ctx);
    if (busId >= 2u || !e->i2cBus[busId].ready) {
        return -1;
    }
    return (xring_ai2c_xfer_raw(&e->i2cBus[busId], addr7, tx, txLen, rx, rxLen) == XRING_AI2C_OK) ? 0 : -1;
}

static uint32_t ipcTrackedRd32(void *ctx, uint32_t off)
{
    return static_cast<const EngineState *>(ctx)->wIpc1.rd32(off);
}

static void ipcTrackedWr32(void *ctx, uint32_t off, uint32_t val)
{
    auto *e = static_cast<EngineState *>(ctx);
    e->wIpc1.wr32(off, val);
    if (off == XRING_PL320_IPCMxSEND(XRING_AUDIO_IPC_TX_MBOX) && val == XRING_PL320_SEND_MSG2DST) {
        __atomic_add_fetch(&xring_audio_hw_ipc_sent, 1u, __ATOMIC_RELAXED);
    }
}

/* Stage 1: RED-2 allowlisted mldo8 (VA 1.8V, 0x0A1C bit 0) enable + verify */
static xring_audio_hw_err_t enableMldo8Rail()
{
    setStageErr(XRING_AUD_STAGE_MLDO8, XRING_AUD_OK);

    uint8_t cur = 0u;
    if (xring_pmic_ro_read_ns(XRING_AUD_MLDO8_REG_ADDR, &cur, 1u) == 0 &&
        (cur & (XRING_AUD_MLDO8_VR_EN_BIT | XRING_AUD_MLDO8_SW_EN_BIT)) ==
        (XRING_AUD_MLDO8_VR_EN_BIT | XRING_AUD_MLDO8_SW_EN_BIT)) {
        gEng.mldo8Reg = cur;
        __atomic_store_n(&xring_audio_hw_mldo8_ok, 1u, __ATOMIC_RELEASE);
        return XRING_AUD_OK;
    }

    if (xring_pmic_audio_enable_mldo8() == 0) {
        uint8_t chk = 0u;
        if (xring_pmic_ro_read_ns(XRING_AUD_MLDO8_REG_ADDR, &chk, 1u) == 0 &&
            (chk & (XRING_AUD_MLDO8_VR_EN_BIT | XRING_AUD_MLDO8_SW_EN_BIT)) ==
            (XRING_AUD_MLDO8_VR_EN_BIT | XRING_AUD_MLDO8_SW_EN_BIT)) {
            gEng.mldo8Reg = chk;
            __atomic_store_n(&xring_audio_hw_mldo8_ok, 1u, __ATOMIC_RELEASE);
            return XRING_AUD_OK;
        }
    }

    RwWindow wSpmi;
    if (!wSpmi.mapDevice(XRING_AUD_SPMI_PHYS, XRING_AUD_SPMI_SIZE)) {
        return XRING_AUD_ERR_MLDO8;
    }
    uint8_t after = 0u;
    xring_audio_hw_err_t st = xring_audio_spmi_ch1_enable_mldo8(
        rwRd32, rwWr32, delayUsCb, &wSpmi, &after);
    wSpmi.unmap();

    if (st == XRING_AUD_OK) {
        uint8_t chk = 0u;
        if (xring_pmic_ro_read_ns(XRING_AUD_MLDO8_REG_ADDR, &chk, 1u) == 0) {
            after = chk;
        }
        gEng.mldo8Reg = after;
        if ((after & (XRING_AUD_MLDO8_VR_EN_BIT | XRING_AUD_MLDO8_SW_EN_BIT)) ==
            (XRING_AUD_MLDO8_VR_EN_BIT | XRING_AUD_MLDO8_SW_EN_BIT)) {
            __atomic_store_n(&xring_audio_hw_mldo8_ok, 1u, __ATOMIC_RELEASE);
            return XRING_AUD_OK;
        }
    }
    __atomic_store_n(&xring_audio_hw_mldo8_ok, 0u, __ATOMIC_RELEASE);
    return XRING_AUD_ERR_MLDO8;
}

/* Stage 2: NS Audio Pinmux (<0x800 ONLY, RED-1) + gpio_len_enable + PA_RESET pulse */
static xring_audio_hw_err_t configureAudioPinsAndReset()
{
    setStageErr(XRING_AUD_STAGE_PINMUX_GPIO, XRING_AUD_OK);

    NsPinTileCtx pt;
    xring_audio_pinctrl_t pc;
    xring_apinctrl_init(&pc, pinNsRd32, pinNsWr32, &pt, nullptr, false);

    static const xring_audio_pin_group_t kNsGroups[5] = {
        XRING_APIN_GRP_I2C0,
        XRING_APIN_GRP_I2C1,
        XRING_APIN_GRP_I2S7,
        XRING_APIN_GRP_PA_ENABLE,
        XRING_APIN_GRP_PA_RESET
    };
    for (uint32_t i = 0u; i < 5u; ++i) {
        uint32_t applied = 0u;
        if (xring_apinctrl_apply_group(&pc, kNsGroups[i], &applied) != XRING_APIN_OK) {
            pt.unmapAll();
            return XRING_AUD_ERR_FENCE;
        }
    }
    pt.unmapAll();

    if (xring_gpio_banks_ready == 0u && xring_gpio_probe_all() == 0u) {
        return XRING_AUD_ERR_STATE;
    }

    (void)xring_gpio_set_output(124u, true);
    (void)xring_gpio_set_output(125u, true);
    (void)xring_gpio_set_output(137u, true);

    /* Shared CS35L42 reset pulse (PAD_GPIO_155 -> XringGpio 170): LOW >= 2 ms -> HIGH */
    (void)xring_gpio_set_output(170u, false);
    IOSleep(3u);
    (void)xring_gpio_set_output(170u, true);
    IOSleep(5u);
    return XRING_AUD_OK;
}

/* Stage 3: Validate & copy 10 MiB ADSP image (0x41680000 -> 0x47D80000) */
static xring_audio_hw_err_t copyAdspFirmwareImage()
{
    setStageErr(XRING_AUD_STAGE_ADSP_IMG, XRING_AUD_OK);
    if (gEng.adspImgCopied) {
        return XRING_AUD_OK;
    }

    RwWindow wSrc, wDst;
    if (!wSrc.mapWc(XRING_ADSP_IMG_PHYS, XRING_ADSP_IMG_SIZE, true) ||
        !wDst.mapWc(XRING_ADSP_RUN_PHYS, XRING_ADSP_IMG_SIZE, false)) {
        wSrc.unmap();
        wDst.unmap();
        return XRING_AUD_ERR_DMA_BOUNDS;
    }

    const volatile uint32_t *src = reinterpret_cast<const volatile uint32_t *>(wSrc.base);
    volatile uint32_t *dst = reinterpret_cast<volatile uint32_t *>(wDst.base);
    uint32_t w0 = src[0];
    xring_audio_hw_err_t vst = xring_audio_hw_validate_adsp_image(
        w0, XRING_ADSP_IMG_PHYS, XRING_ADSP_RUN_PHYS, XRING_ADSP_IMG_SIZE);
    if (vst != XRING_AUD_OK) {
        wSrc.unmap();
        wDst.unmap();
        return vst;
    }

    const volatile uint64_t *src64 = reinterpret_cast<const volatile uint64_t *>(wSrc.base);
    volatile uint64_t *dst64 = reinterpret_cast<volatile uint64_t *>(wDst.base);
    for (uint32_t off = 0u; off < XRING_ADSP_IMG_SIZE; off += XRING_ADSP_COPY_CHUNK_BYTES) {
        xring_audio_hw_copy_u64_volatile(dst64 + (off >> 3), src64 + (off >> 3), XRING_ADSP_COPY_CHUNK_BYTES);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    if (dst[0] != XRING_ADSP_IMG_MAGIC) {
        wSrc.unmap();
        wDst.unmap();
        return XRING_AUD_ERR_IMG_MAGIC;
    }

    wSrc.unmap();
    wDst.unmap();
    gEng.adspImgCopied = true;
    return XRING_AUD_OK;
}

/* Stage 4: Map & initialize MBX_MEM (0x49280000) & Bank-0 CMA (0x5F800000) */
static xring_audio_hw_err_t initMbxAndCma()
{
    setStageErr(XRING_AUD_STAGE_MBX_INIT, XRING_AUD_OK);

    if (!gEng.wMbx.mapWc(XRING_MBX_MEM_BASE, XRING_MBX_MEM_SIZE, false) ||
        !gEng.wCma.mapWc(kCmaBasePa, kCmaMapBytes, false)) {
        return XRING_AUD_ERR_DMA_BOUNDS;
    }

    volatile uint8_t *mbxVa = reinterpret_cast<volatile uint8_t *>(gEng.wMbx.base);
    if (xring_mbx_init_shared_mem(mbxVa) != XRING_IPC_OK) {
        return XRING_AUD_ERR_DMA_BOUNDS;
    }

    xring_audio_stream_init(&gEng.strm, kCmaBasePa, kCmaPeriodFrames, kCmaPeriodCount);
    volatile uint8_t *cmaVa = reinterpret_cast<volatile uint8_t *>(gEng.wCma.base);
    xring_audio_smem_head_init(cmaVa, gEng.strm.blk_bytes);
    __asm__ volatile("dsb sy" ::: "memory");
    return XRING_AUD_OK;
}

/* Stage 5: Vote ASP power-on via vote_mng@0xE0106000 Mode-1 ch2 & yield-poll LPIS_ACTRL */
static xring_audio_hw_err_t powerOnAdspAndIpc()
{
    setStageErr(XRING_AUD_STAGE_ADSP_POWER, XRING_AUD_OK);
    xring_audio_adsp_diag_reset(&gEng.adspDiag);
    gEng.ipc1Id = 0u;

    if (!gEng.wVote.mapDevice(XRING_VOTE_MNG_LPCTRL_BASE, XRING_VOTE_MNG_LPCTRL_SIZE) ||
        !gEng.wLpis.mapDevice(XRING_LPIS_ACTRL_BASE, XRING_LPIS_ACTRL_SIZE) ||
        !gEng.wIpc1.mapDevice(XRING_PERI_IPC1_NS_BASE, XRING_PERI_IPC1_NS_SIZE)) {
        gEng.adspDiag.substage = XRING_AUD_ADSP_SUB_ARG;
        gEng.adspDiag.adsp_rc = XRING_ADSP_ERR_ARG;
        return XRING_AUD_ERR_ADSP_VOTE;
    }

    uint32_t periphId = 0u;
    if (xring_pl320_probe_id(rwRd32, &gEng.wIpc1, &periphId) != XRING_IPC_OK) {
        gEng.ipc1Id = periphId;
        gEng.adspDiag.substage = XRING_AUD_ADSP_SUB_IPC1_ID;
        gEng.adspDiag.adsp_rc = XRING_ADSP_ERR_STATE;
        return XRING_AUD_ERR_IPC_TX;
    }
    gEng.ipc1Id = periphId;

    xring_adsp_boot_ops_t ops;
    if (xring_audio_make_adsp_boot_ops(&ops,
                                       rwRd32, rwWr32, &gEng.wVote,
                                       rwRd32, rwWr32, &gEng.wLpis,
                                       delayUsCb, nullptr,
                                       kAdspVoteMaxMs, kAdspBootMaxMs) != XRING_AUD_OK) {
        gEng.adspDiag.substage = XRING_AUD_ADSP_SUB_ARG;
        gEng.adspDiag.adsp_rc = XRING_ADSP_ERR_ARG;
        return XRING_AUD_ERR_ADSP_VOTE;
    }

    xring_audio_hw_err_t err = xring_audio_adsp_power_on(
        &ops, &gEng.adspBoot, yieldMsCb, nullptr,
        kAdspVoteMaxMs, kAdspBootMaxMs, &gEng.adspDiag);
    if (err != XRING_AUD_OK) {
        return err;
    }

    gEng.adspPowered = true;
    __atomic_store_n(&xring_audio_hw_adsp_on, 1u, __ATOMIC_RELEASE);

    volatile uint8_t *mbxVa = reinterpret_cast<volatile uint8_t *>(gEng.wMbx.base);
    (void)xring_audio_ipc_drain_rx(mbxVa, ipcTrackedRd32, ipcTrackedWr32, &gEng, 8u, &gEng.rxStats);
    __atomic_store_n(&xring_audio_hw_ipc_rx, gEng.rxStats.rx_msgs_total, __ATOMIC_RELEASE);
    return XRING_AUD_OK;
}

static void softMuteAndPowerDownAmps()
{
    const uint32_t activeMask = gEng.activePlayMask;
    if (activeMask == 0u) {
        gEng.ampPllMask = 0u;
        __atomic_store_n(&xring_audio_hw_pll_mask, 0u, __ATOMIC_RELEASE);
        return;
    }
    xring_cs35_step_t muteSteps[4];
    uint32_t muteCnt = xring_cs35_o81a_mute_only_program(muteSteps);

    xring_cs35_step_t dnSteps[XRING_CS35_MAX_STEPS];
    uint32_t dnCnt = xring_cs35_soft_mute_power_down_program(dnSteps);
    const xring_o81a_amp_desc_t *amps = xring_o81a_amp_table();

    /* Pass 1: group-mute active woofers first (zero staggered stop pop) */
    for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
        if ((activeMask & (1u << i)) == 0u) continue;
        (void)xring_cs35_exec_program(cs35I2cXfer, yieldMsCb, &gEng,
                                      amps[i].i2c_bus, amps[i].i2c_addr,
                                      muteSteps, muteCnt, false, nullptr, 0u, nullptr);
    }

    /* Pass 2: per-woofer pdn_patch + 2 ms settle + GLOBAL_EN=0 + ASP_ENABLES1=0 */
    for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
        if ((activeMask & (1u << i)) == 0u) continue;
        (void)xring_cs35_exec_program(cs35I2cXfer, yieldMsCb, &gEng,
                                      amps[i].i2c_bus, amps[i].i2c_addr,
                                      dnSteps, dnCnt, false, nullptr, 0u, nullptr);
    }
    gEng.ampPllMask = 0u;
    __atomic_store_n(&xring_audio_hw_pll_mask, 0u, __ATOMIC_RELEASE);
}

/* Stage 6: RED-3 CRG check + I2C0/1 init + 6x CS35L42 A1 probe + POR readback + DSP-bypass init */
static xring_audio_hw_err_t init6xCs35l42Amps()
{
    setStageErr(XRING_AUD_STAGE_CS35_INIT, XRING_AUD_OK);
    gEng.cs35DetMask = 0u;
    gEng.cs35L42Mask = 0u;
    gEng.cs35FirstDevid = 0u;
    gEng.cs35FirstRevid = 0u;
    gEng.porAmpCtrl = 0u;
    gEng.porBlockEnables = 0u;
    gEng.activePlayMask = 0u;
    gEng.i2cAbort[0] = 0u;
    gEng.i2cAbort[1] = 0u;
    for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
        gEng.cs35Devid[i] = 0u;
        gEng.cs35Revid[i] = 0u;
    }

    if (!gEng.wCrg.mapDevice(XRING_AI2C_PERI_CRG_PHYS_BASE, 0x1000ULL)) {
        return XRING_AUD_ERR_CRG_GATED;
    }
    gEng.i2cCrgRo[0] = gEng.wCrg.rd32(XRING_AI2C_CRG_CLKGT1_RO);
    gEng.i2cCrgRo[1] = gEng.wCrg.rd32(XRING_AI2C_CRG_CLKGT2_RO);
    gEng.i2cCrgRo[2] = gEng.wCrg.rd32(XRING_AI2C_CRG_RST1_RO);
    gEng.i2cCrgRo[3] = gEng.wCrg.rd32(XRING_AI2C_CRG_RST2_RO);

    const xring_ai2c_bus_desc_t *bt = xring_ai2c_bus_table();
    uint32_t busesReady = 0u;
    for (uint8_t b = 0u; b < 2u; ++b) {
        if (gEng.wI2c[b].mapDevice(bt[b].phys_base, XRING_AI2C_MMIO_SIZE) &&
            xring_ai2c_init(&gEng.i2cBus[b], b, rwRd32, &gEng.wCrg,
                            rwRd32, rwWr32, delayUsCb, &gEng.wI2c[b], false) == XRING_AI2C_OK) {
            busesReady++;
        }
    }
    if (busesReady == 0u) {
        return XRING_AUD_ERR_CRG_GATED;
    }

    /* Poll DEVID across all 6 CS35L42 amps up to 200 ms after reset release */
    const xring_o81a_amp_desc_t *amps = xring_o81a_amp_table();
    uint32_t detectedMask = 0u;
    uint32_t l42Mask = 0u;
    for (uint32_t waited = 0u; waited < kCs35ProbeMaxMs; waited += 10u) {
        for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
            if ((detectedMask & (1u << i)) != 0u) continue;
            if (!gEng.i2cBus[amps[i].i2c_bus].ready) continue;
            uint32_t devid = 0u;
            xring_ai2c_status_t ist = xring_ai2c_read32_be(
                &gEng.i2cBus[amps[i].i2c_bus], amps[i].i2c_addr, XRING_CS35_DEVID, &devid);
            if (ist == XRING_AI2C_OK) {
                gEng.cs35Devid[i] = devid;
                if (gEng.cs35FirstDevid == 0u && devid != 0u) {
                    gEng.cs35FirstDevid = devid;
                }
                if (xring_audio_cs35_devid_is_valid(devid)) {
                    detectedMask |= (1u << i);
                    if (xring_cs35l42_devid_is_l42(devid)) {
                        l42Mask |= (1u << i);
                    }
                }
            } else if (gEng.i2cBus[amps[i].i2c_bus].last_abort_src != 0u) {
                gEng.i2cAbort[amps[i].i2c_bus] = gEng.i2cBus[amps[i].i2c_bus].last_abort_src;
            }
        }
        if (detectedMask == XRING_O81A_ALL_AMPS_MASK) {
            break;
        }
        IOSleep(10u);
    }
    gEng.cs35DetMask = detectedMask;
    gEng.cs35L42Mask = l42Mask;

    if (detectedMask == 0u) {
        return XRING_AUD_ERR_CS35_PROBE;
    }

    /* Read back amp-0 POR AMP_CTRL (0x6000) & BLOCK_ENABLES (0x2018) BEFORE first write */
    if ((detectedMask & 1u) != 0u && gEng.i2cBus[amps[0].i2c_bus].ready) {
        (void)xring_ai2c_read32_be(&gEng.i2cBus[amps[0].i2c_bus], amps[0].i2c_addr,
                                   XRING_CS35_AMP_CTRL, &gEng.porAmpCtrl);
        (void)xring_ai2c_read32_be(&gEng.i2cBus[amps[0].i2c_bus], amps[0].i2c_addr,
                                   XRING_CS35_BLOCK_ENABLES, &gEng.porBlockEnables);
    }

    /*
     * Run v1.6 CS35L42 init on all detected amps (keeps ALL 6 strictly muted & powered down:
     * AMP_EN=0, GLOBAL_EN=0, DACPCM1=0, ASP_ENABLES1=0, AMP_HPF_PCM_EN=1, WD_MODE=3, W1C EINT).
     * Tweeters BLH (idx 2) & TLH (idx 4) stay permanently muted & powered down in DSP-bypass.
     */
    uint32_t okMask = 0u;
    for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
        if ((detectedMask & (1u << i)) == 0u) continue;
        xring_cs35_init_cfg_t cfg = xring_o81a_amp_default_cfg(i);
        cfg.word_bits = 32u;
        cfg.slot_bits = 32u;
        cfg.gain_db = 0u;

        xring_cs35_step_t steps[XRING_CS35L42_V16_INIT_MAX_STEPS];
        uint32_t scnt = 0u;
        if (xring_cs35l42_o81a_full_hw_init_program(
                steps, XRING_CS35L42_V16_INIT_MAX_STEPS, &cfg, kO81aTdm7BclkHz, &scnt) != XRING_AUD_OK) {
            continue;
        }
        uint32_t rbuf[4] = {};
        uint32_t rcnt = 0u;
        xring_cs35_status_t xst = xring_cs35_exec_program(
            cs35I2cXfer, yieldMsCb, &gEng,
            amps[i].i2c_bus, amps[i].i2c_addr,
            steps, scnt, false, rbuf, 4u, &rcnt);
        if (xst == XRING_CS35_OK) {
            if (rcnt >= 1u) gEng.cs35Devid[i] = rbuf[0];
            if (rcnt >= 2u) {
                gEng.cs35Revid[i] = rbuf[1];
                if (gEng.cs35FirstRevid == 0u) {
                    gEng.cs35FirstRevid = rbuf[1];
                }
            }
            okMask |= (1u << i);
        } else {
            recordFirstFault(XRING_AUD_STAGE_CS35_INIT, 2u, XRING_AUD_ERR_CS35_PROBE,
                             i, XRING_CS35_DEVID, gEng.cs35Devid[i], static_cast<int32_t>(xst));
        }
    }

    gEng.ampReadyMask = okMask;
    gEng.activePlayMask = xring_cs35l42_bypass_play_mask(okMask); /* Hard-gated <= 0x2B (4 woofers ONLY) */
    __atomic_store_n(&xring_audio_hw_amps_ok, static_cast<uint32_t>(__builtin_popcount(okMask)), __ATOMIC_RELEASE);
    return (gEng.activePlayMask != 0u) ? XRING_AUD_OK : XRING_AUD_ERR_CS35_PROBE;
}

static void powerUpAmpsAndVerifyPll()
{
    const uint32_t playMask = xring_cs35l42_bypass_play_mask(gEng.ampReadyMask);
    gEng.activePlayMask = playMask;
    if (playMask == 0u) {
        return;
    }

    const xring_o81a_amp_desc_t *amps = xring_o81a_amp_table();

    /*
     * Power up ONLY active woofers in playMask (0x2B = BRL/BLL/TRL/TLL).
     * Each woofer first W1C-clears IRQ1_EINT_1/2/3 (0xFFFFFFFF) before pup_patch/GLOBAL_EN/AMP_EN.
     * Direct-coupled tweeters BLH (idx 2) & TLH (idx 4) are hard-rejected by bypass_power_up_program().
     */
    for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
        if ((playMask & (1u << i)) == 0u) continue;
        xring_cs35_step_t upSteps[XRING_CS35_MAX_STEPS + XRING_CS35L42_W1C_STEPS];
        uint32_t upCnt = 0u;
        if (xring_cs35l42_bypass_power_up_program(
                i, upSteps, XRING_CS35_MAX_STEPS + XRING_CS35L42_W1C_STEPS, &upCnt) != XRING_AUD_OK) {
            continue;
        }
        (void)xring_cs35_exec_program(cs35I2cXfer, yieldMsCb, &gEng,
                                      amps[i].i2c_bus, amps[i].i2c_addr,
                                      upSteps, upCnt, false, nullptr, 0u, nullptr);
    }

    /* Poll PLL_LOCK up to 50 ms (10 x 5 ms) on active woofers only, then unmute locked woofers */
    uint32_t pllMask = 0u;
    uint32_t lastSts2[XRING_O81A_CS35_AMPS] = {};
    uint32_t lastEint2[XRING_O81A_CS35_AMPS] = {};
    for (uint32_t attempt = 0u; attempt < 10u; ++attempt) {
        IOSleep(5u);
        for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
            if ((playMask & (1u << i)) == 0u || (pllMask & (1u << i)) != 0u) continue;
            uint32_t sts2 = 0u, eint2 = 0u;
            (void)xring_ai2c_read32_be(&gEng.i2cBus[amps[i].i2c_bus], amps[i].i2c_addr, XRING_CS35_IRQ1_STS_2, &sts2);
            (void)xring_ai2c_read32_be(&gEng.i2cBus[amps[i].i2c_bus], amps[i].i2c_addr, XRING_CS35_IRQ1_EINT_2, &eint2);
            lastSts2[i] = sts2;
            lastEint2[i] = eint2;
            if (xring_cs35_check_pll_locked(sts2, eint2)) {
                pllMask |= (1u << i);
            }
        }
        if (pllMask == playMask) {
            break;
        }
    }
    for (uint32_t i = 0u; i < XRING_O81A_CS35_AMPS; ++i) {
        if ((playMask & (1u << i)) == 0u) continue;
        if ((pllMask & (1u << i)) != 0u) {
            xring_cs35_step_t unmuteSteps[4];
            uint32_t unmuteCnt = 0u;
            if (xring_cs35l42_bypass_unmute_program(i, XRING_CS35L42_V16_LOW_HISS_PLAY_DB, unmuteSteps, &unmuteCnt) == XRING_AUD_OK) {
                (void)xring_cs35_exec_program(cs35I2cXfer, yieldMsCb, &gEng,
                                              amps[i].i2c_bus, amps[i].i2c_addr,
                                              unmuteSteps, unmuteCnt, false, nullptr, 0u, nullptr);
            }
        } else {
            recordFirstFault(XRING_AUD_STAGE_STREAMING, 1u, XRING_AUD_ERR_CS35_PLL,
                             i, XRING_CS35_IRQ1_STS_2, lastSts2[i], static_cast<int32_t>(lastEint2[i]));
        }
    }
    gEng.ampPllMask = pllMask;
    __atomic_store_n(&xring_audio_hw_pll_mask, pllMask, __ATOMIC_RELEASE);
}

/* Periodic non-blocking round-robin CS35L42 fault monitor (active woofers only, 0x1C700000 EINT1) */
static bool checkOneAmpHealthLocked(uint32_t ampIdx)
{
    if (ampIdx >= XRING_O81A_CS35_AMPS ||
        (gEng.activePlayMask & (1u << ampIdx)) == 0u ||
        (gEng.ampPllMask & (1u << ampIdx)) == 0u) {
        return true;
    }
    const xring_o81a_amp_desc_t *amps = xring_o81a_amp_table();
    const uint8_t bus = amps[ampIdx].i2c_bus;
    const uint8_t addr = amps[ampIdx].i2c_addr;
    if (bus >= 2u || !gEng.i2cBus[bus].ready) {
        return true;
    }
    uint32_t eint1 = 0u, eint2 = 0u, sts2 = 0u, eint3 = 0u;
    if (xring_ai2c_read32_be(&gEng.i2cBus[bus], addr, XRING_CS35_IRQ1_EINT_1, &eint1) != XRING_AI2C_OK ||
        xring_ai2c_read32_be(&gEng.i2cBus[bus], addr, XRING_CS35_IRQ1_EINT_2, &eint2) != XRING_AI2C_OK ||
        xring_ai2c_read32_be(&gEng.i2cBus[bus], addr, XRING_CS35_IRQ1_STS_2,  &sts2)  != XRING_AI2C_OK ||
        xring_ai2c_read32_be(&gEng.i2cBus[bus], addr, XRING_CS35_IRQ1_EINT_3, &eint3) != XRING_AI2C_OK) {
        return true;
    }
    uint32_t fbits = 0u;
    if (!xring_cs35l42_check_health_regs(eint1, eint2, sts2, eint3, &fbits)) {
        gEng.healthFaults++;
        uint32_t faultReg = (fbits & XRING_CS35_HEALTH_FAULT_EINT1) ? XRING_CS35_IRQ1_EINT_1
                          : (fbits & XRING_CS35_HEALTH_FAULT_EINT3) ? XRING_CS35_IRQ1_EINT_3
                          : XRING_CS35_IRQ1_EINT_2;
        uint32_t faultVal = (fbits & XRING_CS35_HEALTH_FAULT_EINT1) ? eint1
                          : (fbits & XRING_CS35_HEALTH_FAULT_EINT3) ? eint3
                          : eint2;
        recordFirstFault(XRING_AUD_STAGE_FAULT, fbits, XRING_AUD_ERR_CS35_FAULT,
                         ampIdx, faultReg, faultVal, static_cast<int32_t>(sts2));
        kprintf("[VIOLIN_AUDIO_HW] CS35L42 FAULT amp=%u fbits=0x%x e1=0x%x e2=0x%x s2=0x%x e3=0x%x -> group muted & virtual fallback\n",
                ampIdx, fbits, eint1, eint2, sts2, eint3);
        return false;
    }
    return true;
}

static void powerOffAdspClean()
{
    if (!gEng.adspPowered || gEng.wVote.base == 0u || gEng.wLpis.base == 0u) {
        return;
    }
    xring_adsp_boot_ops_t ops;
    if (xring_audio_make_adsp_boot_ops(&ops,
                                       rwRd32, rwWr32, &gEng.wVote,
                                       rwRd32, rwWr32, &gEng.wLpis,
                                       delayUsCb, nullptr,
                                       200u, 1u) == XRING_AUD_OK) {
        (void)xring_audio_adsp_power_off(&ops, &gEng.adspBoot, yieldMsCb, nullptr, 200u);
    }
    gEng.adspPowered = false;
    __atomic_store_n(&xring_audio_hw_adsp_on, 0u, __ATOMIC_RELEASE);
}

static void stopOutputLocked()
{
    if (!gEng.strm.streaming) {
        return;
    }

    softMuteAndPowerDownAmps();

    if (gEng.wMbx.base != 0u && gEng.wIpc1.base != 0u) {
        volatile uint8_t *mbxVa = reinterpret_cast<volatile uint8_t *>(gEng.wMbx.base);
        (void)xring_audio_stream_stop_seq_timed(
            &gEng.strm, mbxVa,
            ipcTrackedRd32, ipcTrackedWr32, adaptiveDelayUsCb, yieldMsCb, &gEng,
            kIpcReplyMaxMs, &gEng.rxStats);
        __atomic_store_n(&xring_audio_hw_ipc_rx, gEng.rxStats.rx_msgs_total, __ATOMIC_RELEASE);
    } else {
        gEng.strm.streaming = false;
    }

    if (gEng.hwReady) {
        __atomic_store_n(&xring_audio_hw_state, 1u, __ATOMIC_RELEASE);
        setStageErr(XRING_AUD_STAGE_READY, XRING_AUD_OK);
    }
}

} // namespace

extern "C" int xring_audio_hw_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;
    int rc = xring_audio_hw_v16_run_selftest(&passed);
    if (passed_out != nullptr) {
        *passed_out = passed;
    }
    __atomic_store_n(&xring_audio_hw_selftest_ok,
                     (rc == 0 && passed == XRING_AUD_HW_SELFTEST_TOTAL) ? 1u : 0u,
                     __ATOMIC_RELEASE);
    return rc;
}

extern "C" int xring_audio_engine_init(uint32_t hwEnable, uint32_t isQemu)
{
    ensureEngLock();
    if (isQemu != 0u || hwEnable == 0u) {
        __atomic_store_n(&xring_audio_hw_state, 0u, __ATOMIC_RELEASE);
        setStageErr(XRING_AUD_STAGE_IDLE, XRING_AUD_OK);
        if (!gEng.bootStandbyLogged) {
            gEng.bootStandbyLogged = true;
            kprintf("[VIOLIN_AUDIO_HW] v1.6 standby (hw=%u qemu=%u; CS35L42 4W play_mask=0x%x; virtual 38.4MHz active)\n",
                    hwEnable, isQemu, static_cast<unsigned>(XRING_O81A_WOOFER_MASK));
        }
        return 0;
    }
    return xring_audio_engine_try_bringup_runtime(isQemu);
}

extern "C" int xring_audio_engine_try_bringup_runtime(uint32_t isQemu)
{
    if (isQemu != 0u) {
        __atomic_store_n(&xring_audio_hw_state, 0u, __ATOMIC_RELEASE);
        setStageErr(XRING_AUD_STAGE_IDLE, XRING_AUD_OK);
        return -1;
    }
    ensureEngLock();
    ScopedEngLock guard(gEng.lock);

    if (gEng.hwReady && __atomic_load_n(&xring_audio_hw_state, __ATOMIC_ACQUIRE) != 0u) {
        return 0;
    }

    xring_audio_first_fault_reset(&gEng.firstFault);

    xring_audio_hw_err_t err = enableMldo8Rail();
    if (err != XRING_AUD_OK) {
        setStageErr(XRING_AUD_STAGE_MLDO8, err);
        recordFirstFault(XRING_AUD_STAGE_MLDO8, 0u, err, 0xFFFFFFFFu, XRING_AUD_MLDO8_REG_ADDR, gEng.mldo8Reg, 0);
        kprintf("[VIOLIN_AUDIO_HW] FAIL stage=mldo8 err=%d -> virtual fallback\n", static_cast<int>(err));
        return -1;
    }

    err = configureAudioPinsAndReset();
    if (err != XRING_AUD_OK) {
        setStageErr(XRING_AUD_STAGE_PINMUX_GPIO, err);
        recordFirstFault(XRING_AUD_STAGE_PINMUX_GPIO, 0u, err, 0xFFFFFFFFu, 0u, xring_gpio_banks_ready, 0);
        kprintf("[VIOLIN_AUDIO_HW] FAIL stage=pinmux_gpio err=%d -> virtual fallback\n", static_cast<int>(err));
        return -1;
    }

    err = copyAdspFirmwareImage();
    if (err != XRING_AUD_OK) {
        setStageErr(XRING_AUD_STAGE_ADSP_IMG, err);
        recordFirstFault(XRING_AUD_STAGE_ADSP_IMG, 0u, err, 0xFFFFFFFFu, 0u, 0u, 0);
        kprintf("[VIOLIN_AUDIO_HW] FAIL stage=adsp_img err=%d -> virtual fallback\n", static_cast<int>(err));
        return -1;
    }

    err = initMbxAndCma();
    if (err != XRING_AUD_OK) {
        setStageErr(XRING_AUD_STAGE_MBX_INIT, err);
        recordFirstFault(XRING_AUD_STAGE_MBX_INIT, 0u, err, 0xFFFFFFFFu, 0u, 0u, 0);
        kprintf("[VIOLIN_AUDIO_HW] FAIL stage=mbx_cma err=%d -> virtual fallback\n", static_cast<int>(err));
        return -1;
    }

    err = powerOnAdspAndIpc();
    if (err != XRING_AUD_OK) {
        setStageErr(XRING_AUD_STAGE_ADSP_POWER, err);
        recordFirstFault(XRING_AUD_STAGE_ADSP_POWER, gEng.adspDiag.substage, err, 0xFFFFFFFFu,
                         XRING_LPIS_AUDSYS_PWR_STATE_OFF, gEng.adspDiag.lpis_pwr_after, gEng.adspDiag.adsp_rc);
        kprintf("[VIOLIN_AUDIO_HW] FAIL stage=adsp_power err=%d sub=%u rc=%d vch=%u vack=0x%x->0x%x vrep=(0x%x,0x%x,0x%x,0x%x) lpis=(%u/%u->%u/%u) ipc1=0x%x -> virtual fallback\n",
                static_cast<int>(err),
                gEng.adspDiag.substage,
                static_cast<int>(gEng.adspDiag.adsp_rc),
                gEng.adspDiag.vote_ch,
                gEng.adspDiag.vote_ack_before,
                gEng.adspDiag.vote_ack_after,
                gEng.adspDiag.vote_reply[0],
                gEng.adspDiag.vote_reply[1],
                gEng.adspDiag.vote_reply[2],
                gEng.adspDiag.vote_reply[3],
                gEng.adspDiag.lpis_pwr_before,
                gEng.adspDiag.lpis_flow_before,
                gEng.adspDiag.lpis_pwr_after,
                gEng.adspDiag.lpis_flow_after,
                gEng.ipc1Id);
        return -1;
    }

    err = init6xCs35l42Amps();
    if (err != XRING_AUD_OK) {
        setStageErr(XRING_AUD_STAGE_CS35_INIT, err);
        recordFirstFault(XRING_AUD_STAGE_CS35_INIT, gEng.cs35DetMask, err, 0xFFFFFFFFu,
                         XRING_CS35_DEVID, gEng.cs35FirstDevid, static_cast<int32_t>(gEng.i2cAbort[0] | gEng.i2cAbort[1]));
        powerOffAdspClean();
        kprintf("[VIOLIN_AUDIO_HW] FAIL stage=cs35l42_init err=%d det=0x%x dev0=0x%x crg=(0x%x,0x%x,0x%x,0x%x) abr=(0x%x,0x%x) -> virtual fallback\n",
                static_cast<int>(err),
                gEng.cs35DetMask,
                gEng.cs35FirstDevid,
                gEng.i2cCrgRo[0], gEng.i2cCrgRo[1], gEng.i2cCrgRo[2], gEng.i2cCrgRo[3],
                gEng.i2cAbort[0], gEng.i2cAbort[1]);
        return -1;
    }

    gEng.hwReady = true;
    __atomic_store_n(&xring_audio_hw_state, 1u, __ATOMIC_RELEASE);
    setStageErr(XRING_AUD_STAGE_READY, XRING_AUD_OK);
    kprintf("[VIOLIN_AUDIO_HW] READY CS35L42 mldo8=0x%x adsp=1(lpwr=%u,vw=%ums,bw=%ums) amps=%u/6 det=0x%x l42=0x%x ok=0x%x play_mask=0x%x(4W,2T_muted) dev0=0x%x rev0=0x%x por_amp=0x%x por_blk=0x%x ipc1=0x%x\n",
            static_cast<unsigned>(gEng.mldo8Reg),
            gEng.adspDiag.lpis_pwr_after,
            gEng.adspDiag.vote_wait_ms,
            gEng.adspDiag.boot_wait_ms,
            xring_audio_hw_amps_ok,
            gEng.cs35DetMask,
            gEng.cs35L42Mask,
            gEng.ampReadyMask,
            gEng.activePlayMask,
            gEng.cs35FirstDevid,
            gEng.cs35FirstRevid,
            gEng.porAmpCtrl,
            gEng.porBlockEnables,
            gEng.ipc1Id);
    kprintf("[VIOLIN_AUDIO_HW] CS35L42 IDs: 0=%x/%x 1=%x/%x 2=%x/%x(T:muted) 3=%x/%x 4=%x/%x(T:muted) 5=%x/%x\n",
            gEng.cs35Devid[0], gEng.cs35Revid[0],
            gEng.cs35Devid[1], gEng.cs35Revid[1],
            gEng.cs35Devid[2], gEng.cs35Revid[2],
            gEng.cs35Devid[3], gEng.cs35Revid[3],
            gEng.cs35Devid[4], gEng.cs35Revid[4],
            gEng.cs35Devid[5], gEng.cs35Revid[5]);
    return 0;
}

extern "C" void xring_audio_engine_shutdown_runtime(void)
{
    ensureEngLock();
    ScopedEngLock guard(gEng.lock);

    stopOutputLocked();
    softMuteAndPowerDownAmps();
    powerOffAdspClean();

    gEng.hwReady = false;
    gEng.ampReadyMask = 0u;
    gEng.activePlayMask = 0u;
    gEng.ampPllMask = 0u;
    __atomic_store_n(&xring_audio_hw_amps_ok, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&xring_audio_hw_pll_mask, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&xring_audio_hw_state, 0u, __ATOMIC_RELEASE);
    setStageErr(XRING_AUD_STAGE_IDLE, XRING_AUD_OK);
    kprintf("[VIOLIN_AUDIO_HW] runtime shutdown -> virtual 38.4MHz mode\n");
}

extern "C" int xring_audio_engine_start_output(void)
{
    ensureEngLock();
    ScopedEngLock guard(gEng.lock);

    if (!gEng.hwReady || gEng.wCma.base == 0u || gEng.wMbx.base == 0u) {
        return 0;
    }
    if (gEng.strm.streaming) {
        return 0;
    }

    volatile uint8_t *cmaVa = reinterpret_cast<volatile uint8_t *>(gEng.wCma.base);
    volatile uint8_t *mbxVa = reinterpret_cast<volatile uint8_t *>(gEng.wMbx.base);

    xring_audio_hw_err_t err = xring_audio_stream_start_seq_timed(
        &gEng.strm, cmaVa, mbxVa,
        ipcTrackedRd32, ipcTrackedWr32, adaptiveDelayUsCb, yieldMsCb, &gEng,
        kIpcReplyMaxMs, &gEng.rxStats);
    __asm__ volatile("dsb sy" ::: "memory");
    __atomic_store_n(&xring_audio_hw_ipc_rx, gEng.rxStats.rx_msgs_total, __ATOMIC_RELEASE);

    if (err != XRING_AUD_OK) {
        setStageErr(XRING_AUD_STAGE_FAULT, err);
        recordFirstFault(XRING_AUD_STAGE_FAULT, gEng.rxStats.last_fail_sub, err, 0xFFFFFFFFu, 0u,
                         gEng.rxStats.last_adsp_result, static_cast<int32_t>(xring_audio_hw_ipc_sent));
        softMuteAndPowerDownAmps();
        gEng.hwReady = false;
        __atomic_store_n(&xring_audio_hw_state, 0u, __ATOMIC_RELEASE);
        kprintf("[VIOLIN_AUDIO_HW] start_output FAIL sub=%u err=%d tx=%u rx=%u res=%u -> virtual fallback\n",
                gEng.rxStats.last_fail_sub, static_cast<int>(err),
                __atomic_load_n(&xring_audio_hw_ipc_sent, __ATOMIC_RELAXED),
                __atomic_load_n(&xring_audio_hw_ipc_rx, __ATOMIC_RELAXED),
                gEng.rxStats.last_adsp_result);
        return -1;
    }

    gEng.streamPeriods = 0u;
    gEng.relBlksBase = gEng.rxStats.write_acks_seen;
    gEng.relBlks = 0u;

    /* Wave 2.6i/2.6L: prefill 4 silent blocks with dc cvac Clean-to-PoC before amp unmute */
    cmaCleanPocCb(cmaVa, static_cast<size_t>(XRING_FK_SMEM_HEAD_SIZE + (2u * gEng.strm.blk_bytes)));
    for (uint32_t p = 0u; p < XRING_AUD_V16_PREFILL_BLKS; ++p) {
        (void)xring_audio_v16_stream_pump_s16_clean(&gEng.strm, cmaVa, nullptr, VIOLIN_AUDIO_PERIOD_FRAMES, gEng.relBlks, cmaCleanPocCb);
    }

    powerUpAmpsAndVerifyPll();

    /* Top up back to 4 in-flight silent blocks after CS35L42 power-up / PLL lock wait */
    (void)xring_audio_ipc_drain_rx(mbxVa, ipcTrackedRd32, ipcTrackedWr32, &gEng, 16u, &gEng.rxStats);
    __atomic_store_n(&xring_audio_hw_ipc_rx, gEng.rxStats.rx_msgs_total, __ATOMIC_RELEASE);
    gEng.relBlks = (uint32_t)(gEng.rxStats.write_acks_seen - gEng.relBlksBase);
    uint32_t topUp = xring_audio_v16_blocks_needed(gEng.strm.w_off, gEng.relBlks, gEng.strm.period_count);
    for (uint32_t p = 0u; p < topUp && (gEng.strm.w_off < gEng.relBlks + XRING_AUD_V16_TARGET_INFLIGHT); ++p) {
        (void)xring_audio_v16_stream_pump_s16_clean(&gEng.strm, cmaVa, nullptr, VIOLIN_AUDIO_PERIOD_FRAMES, gEng.relBlks, cmaCleanPocCb);
    }

    __atomic_store_n(&xring_audio_hw_state, 2u, __ATOMIC_RELEASE);
    setStageErr(XRING_AUD_STAGE_STREAMING, XRING_AUD_OK);
    kprintf("[VIOLIN_AUDIO_HW] STREAMING CS35L42 48k/4ch/32b TDM7 pll=0x%x/play_mask=0x%x(ok=0x%x) prefill=%u/%u\n",
            gEng.ampPllMask, gEng.activePlayMask, gEng.ampReadyMask, gEng.strm.w_off, gEng.relBlks);
    return 0;
}

extern "C" void xring_audio_engine_stop_output(void)
{
    ensureEngLock();
    ScopedEngLock guard(gEng.lock);
    stopOutputLocked();
}

extern "C" uint32_t xring_audio_engine_blocks_needed(void)
{
    ensureEngLock();
    ScopedEngLock guard(gEng.lock);

    if (!gEng.hwReady || !gEng.strm.streaming || gEng.wCma.base == 0u || gEng.wMbx.base == 0u) {
        return 1u;
    }
    volatile uint8_t *mbxVa = reinterpret_cast<volatile uint8_t *>(gEng.wMbx.base);
    (void)xring_audio_ipc_drain_rx(mbxVa, ipcTrackedRd32, ipcTrackedWr32, &gEng, 16u, &gEng.rxStats);
    __atomic_store_n(&xring_audio_hw_ipc_rx, gEng.rxStats.rx_msgs_total, __ATOMIC_RELEASE);
    gEng.relBlks = (uint32_t)(gEng.rxStats.write_acks_seen - gEng.relBlksBase);
    return xring_audio_v16_blocks_needed(gEng.strm.w_off, gEng.relBlks, gEng.strm.period_count);
}

extern "C" int xring_audio_engine_pump_period(const int16_t *stereo48k, uint32_t frames)
{
    ensureEngLock();
    ScopedEngLock guard(gEng.lock);

    if (!gEng.hwReady || !gEng.strm.streaming || gEng.wCma.base == 0u || gEng.wMbx.base == 0u) {
        return 0;
    }

    volatile uint8_t *mbxVa = reinterpret_cast<volatile uint8_t *>(gEng.wMbx.base);
    (void)xring_audio_ipc_drain_rx(mbxVa, ipcTrackedRd32, ipcTrackedWr32, &gEng, 8u, &gEng.rxStats);
    __atomic_store_n(&xring_audio_hw_ipc_rx, gEng.rxStats.rx_msgs_total, __ATOMIC_RELEASE);
    gEng.relBlks = (uint32_t)(gEng.rxStats.write_acks_seen - gEng.relBlksBase);

    volatile uint8_t *cmaVa = reinterpret_cast<volatile uint8_t *>(gEng.wCma.base);
    xring_audio_hw_err_t err = xring_audio_v16_stream_pump_s16_clean(
        &gEng.strm, cmaVa, stereo48k, frames, gEng.relBlks, cmaCleanPocCb);
    __atomic_store_n(&xring_audio_hw_dma_drops, gEng.strm.drops, __ATOMIC_RELEASE);

    /* Periodic round-robin CS35L42 fault check (active woofers only, 1 amp / 1.0 s) */
    gEng.streamPeriods++;
    if ((gEng.streamPeriods % 100u) == 0u) {
        uint32_t ampIdx = (gEng.streamPeriods / 100u) % XRING_O81A_CS35_AMPS;
        if (!checkOneAmpHealthLocked(ampIdx)) {
            stopOutputLocked();
            gEng.hwReady = false;
            __atomic_store_n(&xring_audio_hw_state, 0u, __ATOMIC_RELEASE);
            setStageErr(XRING_AUD_STAGE_FAULT, XRING_AUD_ERR_CS35_FAULT);
            return -1;
        }
    }

    return (err == XRING_AUD_OK) ? 0 : -1;
}

extern "C" size_t xring_audio_hw_format_diag(char *out, size_t cap)
{
    violin_audio_wake_pump();
    if (!out || cap < 32u) {
        if (out && cap > 0u) out[0] = '\0';
        return 0u;
    }
    int n = snprintf(
        out, cap,
        "audio_hw v=1.6 st_ok=%u state=%u stage=%u err=%d mldo8=%u(0x%x) adsp=%u(sub=%u,rc=%d,lpwr=%u->%u,vw=%u,bw=%u) amps=%u(det=0x%x,l42=0x%x,ok=0x%x,play_mask=0x%x,dev0=0x%x,rev0=0x%x,por_amp=0x%x,por_blk=0x%x) pll=0x%x ipc_tx=%u ipc_rx=%u rtc=%u w_off=%u r_off=%u rel=%u drops=%u hf=%u ff=%u(%u,%d,a=%d,r=0x%x,v=0x%x)",
        __atomic_load_n(&xring_audio_hw_selftest_ok, __ATOMIC_RELAXED),
        __atomic_load_n(&xring_audio_hw_state, __ATOMIC_RELAXED),
        __atomic_load_n(&xring_audio_hw_stage, __ATOMIC_RELAXED),
        static_cast<int>(__atomic_load_n(&xring_audio_hw_err, __ATOMIC_RELAXED)),
        __atomic_load_n(&xring_audio_hw_mldo8_ok, __ATOMIC_RELAXED),
        static_cast<unsigned>(gEng.mldo8Reg),
        __atomic_load_n(&xring_audio_hw_adsp_on, __ATOMIC_RELAXED),
        gEng.adspDiag.substage,
        static_cast<int>(gEng.adspDiag.adsp_rc),
        gEng.adspDiag.lpis_pwr_before,
        gEng.adspDiag.lpis_pwr_after,
        gEng.adspDiag.vote_wait_ms,
        gEng.adspDiag.boot_wait_ms,
        __atomic_load_n(&xring_audio_hw_amps_ok, __ATOMIC_RELAXED),
        gEng.cs35DetMask,
        gEng.cs35L42Mask,
        gEng.ampReadyMask,
        gEng.activePlayMask,
        gEng.cs35FirstDevid,
        gEng.cs35FirstRevid,
        gEng.porAmpCtrl,
        gEng.porBlockEnables,
        __atomic_load_n(&xring_audio_hw_pll_mask, __ATOMIC_RELAXED),
        __atomic_load_n(&xring_audio_hw_ipc_sent, __ATOMIC_RELAXED),
        __atomic_load_n(&xring_audio_hw_ipc_rx, __ATOMIC_RELAXED),
        gEng.rxStats.rtc_replies_sent,
        gEng.strm.w_off,
        gEng.strm.r_off_seen,
        gEng.relBlks,
        __atomic_load_n(&xring_audio_hw_dma_drops, __ATOMIC_RELAXED),
        gEng.healthFaults,
        gEng.firstFault.valid,
        gEng.firstFault.stage,
        static_cast<int>(gEng.firstFault.err),
        static_cast<int>(gEng.firstFault.amp_idx),
        gEng.firstFault.reg,
        gEng.firstFault.val);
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
