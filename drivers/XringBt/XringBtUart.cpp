/*
 * XringBtUart.cpp (bt@2.4 / MT6639 E2 Guarded BT-Only RGU Recovery + Expanded
 * Static-BAR0 X-Ray + Slice 2A Skywalk) — Clean-room MediaTek MT6639 Bluetooth
 * Bring-Up & Skywalk `NEXUS_TYPE_KERNEL_PIPE` Bidirectional H4 HCI Bridge for
 * Xiaomi Pad 7S Pro (violin / O81A / XRING O1).
 *
 * Target: XNU 12377.121.6 RELEASE_ARM64_BCM2837 (arm64e PAC), iPadOS 27.0.1 (24A446).
 *
 * bt@2.4 Silicon Fixes (resolving wave2.9q-live silent-BGF tx=36 B, rx=0, rc=-7
 * where PAD_GPIO_114 physically toggled MT6639 GPIO_DIN0 bit 31 0x68731832->0xE8731832
 * while CONNSYS_PWR_STATES=0xfdf5f6fc & BGFSYS_ON_TOP=0xfee1c001 stayed unchanged):
 *   1. Attempt 1 remains 100% ZERO-BAR0-WRITE (preserving all bt@2.3 UART3/FMD/
 *      loopback-calibration/BT_RST fixes).
 *   2. Attempt 2a (ONLY if Attempt 1 WMT GETBAUD times out AND bt.rgu_kick=1 AND
 *      PCIe1 stage>=7 + MT6639 VID/DID + CONN_CFG_IP_VERSION==E1/E2):
 *      Single-address guarded bit-preserving RMW pulse on CB_INFRA_RGU_BT_SUBSYS_RST
 *      (0x70028610 / static BAR0 PA 0xDC1F8610) preserving bit 6 (BYPASS_WFDMA_2_SLP_PROT)
 *      verbatim and enabling bit 7 (PAD_BT_SUBSYS_RST_EN=1), then retries WMT GETBAUD.
 *   3. Attempt 2b (if 2a times out, 0 extra BAR0 writes): clean external PAD_GPIO_114
 *      BT_RST 50ms/150ms pulse with PAD_BT_SUBSYS_RST_EN=1, then retries WMT GETBAUD.
 *   4. Expanded ZERO-WRITE RO static-BAR0 X-Ray across 10 static-mapped pages
 *      (0x7C000010/020/124/144/400/404/414/424, 0x7C011444/454/464, 0x70028600/8610/8730,
 *      0x7C060030/1A0/1A4/1A8, 0x7C001208, 0x7C00E500, 0x70003014/3100, 0x70005330..5360,
 *      0x70025304/5410/5414) — ZERO cmdbt writes (0x7C000000..0x7C000FFF / 0x7C050000..0x7C051000
 *      strictly RO per kal_pdma.c:L1101-1109)!
 *
 * Modes (`bt.enable` knob, range 0..2, default 0):
 *   - 0 (default): 100% passive (0 GPIO/UART/PMIC/BAR0 touches, 0 Wi-Fi impact, QEMU-safe).
 *   - 1 (Slice 1): Wi-Fi-safe bring-up + Patch V2 + O81A CONNFEM + WMT POWER ON + HCI probe.
 *   - 2 (Slice 2A): Full live 24A446 bluetoothd Skywalk kernel-pipe + H4 HCI bridge.
 *
 * ABI & Safety Invariants:
 *   - 0 new OSMetaClass subclasses, 0 new C++ vtables, +0 B __DATA_CONST,
 *     0 PAC mismatches, 0 __mod_init_func, 0 UBSan, 0 dc ivac, 0 smc.
 *   - SOLE permitted BAR0 write: guarded single-address RMW on 0x70028610 (PA 0xDC1F8610).
 *   - ZERO writes to 0x70028600 (WF_SUBSYS_RST), 0x7C000xxx (CONN_RGU_ON cmdbt),
 *     PCTRL, LPIS GPIO, GPIO_113 (WF_RST), or GPIO_115 (while Wi-Fi active).
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>

#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>

#include "XringConnv3ArbiterCore.h"
#include "XringBtUartCore.h"
#include "XringBtHciBridgeCore.h"

extern "C" {

typedef struct thread *thread_t;
typedef void (*thread_continue_t)(void *param, int wait_result);

extern int        PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_len);
extern void       kprintf(const char *fmt, ...);
extern int        snprintf(char *buf, size_t size, const char *fmt, ...);
extern int        vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
extern uintptr_t  ml_io_map(uint64_t phys_addr, uint64_t size);
extern void       IOSleep(unsigned int milliseconds);
extern void       IODelay(unsigned int microseconds);
extern int        kernel_thread_start(thread_continue_t continuation, void *parameter, thread_t *new_thread);
extern void       thread_deallocate(thread_t thread);

/* Existing violin kernel symbols (XringPcie.cpp + XringPmic + kern_exec NGPUADD2 loader) */
extern volatile uint32_t xring_pcie1_stats[4];
extern int  xring_pmic_enable_clk32k_o2(uint8_t *outBefore, uint8_t *outAfter);
extern int  violin_wifi_fw_ready(void);
extern int  violin_wifi_fw_read(const char *path, uint8_t **outBuf, size_t *outLen);
extern void violin_wifi_fw_free(uint8_t *buf, size_t len);

/* XringBtSkywalk.c interfaces (same archive libXringBtUart.a) */
extern int  xring_bt_skywalk_start(uint32_t initial_baud);
extern void xring_bt_skywalk_set_active(int active);
extern int  xring_bt_skywalk_is_started(void);
extern void xring_bt_skywalk_kick_rx(void);
extern void xring_bt_skywalk_get_stats(uint32_t *started_out,
                                       uint32_t *channel_up_out,
                                       uint32_t *kctl_open_out,
                                       uint32_t *uuid_served_out,
                                       uint32_t *tx_slots_out,
                                       uint32_t *rx_slots_out,
                                       uint32_t *rx_alloc_fail_out,
                                       uint32_t *bufsz_out);

/* Callbacks exported to XringBtSkywalk.c */
void     xring_bt_bridge_tx_from_skywalk(const uint8_t *data, uint32_t len);
uint32_t xring_bt_bridge_rx_to_skywalk(uint8_t *out, uint32_t max_len);
void     xring_bt_kprintf(const char *fmt, ...);

/* Plugin-schema required runtime knobs & exported entrypoints */
volatile uint32_t violin_knob_bt_enable   = 0u; /* 0 = passive (default), 1 = Slice 1 HW, 2 = Slice 2A Skywalk */
volatile uint32_t violin_knob_bt_baud     = 0u; /* 0 = 4 Mbaud (default), 1 = 12 Mbaud */
volatile uint32_t violin_knob_bt_rgu_kick = 1u; /* 1 = allow guarded 0x70028610 pulse on Attempt 1 timeout (default), 0 = RO only */
volatile uint32_t xring_bt_selftest_ok    = 0u;

int    xring_bt_selftest(uint32_t *passed_out);
int    xring_bt_boot_init(void);
int    xring_bt_apply_runtime_knob(void);
int    xring_bt_is_skywalk_active(void);
size_t xring_bt_format_diag(char *out, size_t cap);

/* Legacy connv3 arbiter helper exports */
int      xring_connv3_bt_acquire_safe(void);
int      xring_connv3_bt_release_safe(void);
void     xring_connv3_wifi_notify_state(uint32_t active);
uint32_t xring_connv3_get_state(void);

} /* extern "C" */

namespace {

constexpr const char *kMt6639BtFwPath =
    "/private/var/ngpu/firmware/mt6639/BT_RAM_CODE_MT6639_x12_dx3_1_hdr.bin";

/* Static MT6639 PCIe1 BAR0 (0xDC000000) diagnostic & BT-only RGU page PAs (0 dynamic remap!) */
constexpr uint32_t kMt6639VidDid          = 0x663914C3u;
constexpr uint64_t kMtBar0ConnCfgPagePa   = 0xDC101000ULL; /* RO: 0x7C011000 CONN_CFG (+000 ver, +444/454/464 GALS) */
constexpr uint64_t kMtBar0HostCsrPagePa   = 0xDC0E0000ULL; /* RO: 0x7C060000 HOST_CSR (+030,+1A0..1A8,+A00,+A10) */
constexpr uint64_t kMtBar0ConnRguPagePa   = 0xDC0F0000ULL; /* RO ONLY (cmdbt!): 0x7C000000 (+010,+020,+124,+144,+400..424) */
constexpr uint64_t kMtBar0ConnCfgOnPagePa = 0xDC0F1000ULL; /* RO: 0x7C001000 CONN_CFG_ON (+208 BT_PWRCTRL0) */
constexpr uint64_t kMtBar0ConnSecPagePa   = 0xDC0FE000ULL; /* RO: 0x7C00E000 CONN_BUS_CR_ON (+500 SEC_CTRL) */
constexpr uint64_t kMtBar0CbUdsPagePa     = 0xDC1E3000ULL; /* RO: 0x70003000 VLP_UDS_CTRL (+014,+100) */
constexpr uint64_t kMtBar0CbDinPagePa     = 0xDC1E5000ULL; /* RO: 0x70005000 CBTOP_GPIO (+200,+330..360) */
constexpr uint64_t kMtBar0CbVlpPagePa     = 0xDC1E7000ULL; /* RO: 0x70007000 CBTOP_VLP_CR (+204) */
constexpr uint64_t kMtBar0CbOffPagePa     = 0xDC1F5000ULL; /* RO: 0x70025000 CB_INFRA_SLP_CTRL (+304,+410,+414) */
constexpr uint64_t kMtBar0CbRguPagePa     = 0xDC1F8000ULL; /* 0x70028000 CB_INFRA_RGU (+600 RO WF, +610 guarded BT, +730 RO) */

static inline uint32_t mmioRead32(uintptr_t base, uint32_t off)
{
    volatile uint32_t *p = reinterpret_cast<volatile uint32_t *>(base + static_cast<uintptr_t>(off));
    uint32_t v = *p;
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static inline void mmioWrite32(uintptr_t base, uint32_t off, uint32_t val)
{
    volatile uint32_t *p = reinterpret_cast<volatile uint32_t *>(base + static_cast<uintptr_t>(off));
    __asm__ volatile("dsb st" ::: "memory");
    *p = val;
    __asm__ volatile("dsb st" ::: "memory");
}

static uint64_t hwNowUs(void * /*ctx*/)
{
    uint64_t cnt = 0ULL, frq = 0ULL;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(cnt));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
    if (frq == 0ULL) frq = 38400000ULL;
    return (cnt / frq) * 1000000ULL + ((cnt % frq) * 1000000ULL) / frq;
}

struct XringBtState {
    IOLock   *lock;
    IOLock   *bridgeLock;
    bool      isQemu;
    bool      pcieExpected;
    bool      bootInitDone;
    bool      mmioMapped;
    bool      diagMmioAttempted;
    bool      mtBar0Attempted;
    bool      hwReady;
    bool      ioServicePublished;
    bool      bootWaitLogged;
    IOService *btService;

    volatile uint32_t workerRunning;
    volatile uint32_t pumpRunning;
    volatile uint32_t pumpStopReq;
    volatile uint32_t bringupAttempts;

    uintptr_t crgBase;
    uintptr_t iomBase;
    uintptr_t iocBase;
    uintptr_t gpioPageBase;
    uintptr_t gpio3Base;
    uint32_t  gpio3Ver;
    bool      gpio3Valid;
    uintptr_t gpio4Base;
    uint32_t  gpio4Ver;
    uintptr_t uart3Base;

    /* Read-only diagnostic MMIO maps (9 BAR0 pages strictly RO; mtBar0CbRgu+0x610 sole guarded BT RGU) */
    uintptr_t pctrlPage3Base;
    uintptr_t lpisGpioBase;
    bool      lpisGpio0Valid;
    bool      lpisGpio1Valid;
    uintptr_t mtBar0ConnCfg;
    uintptr_t mtBar0HostCsr;
    uintptr_t mtBar0ConnRgu;
    uintptr_t mtBar0ConnCfgOn;
    uintptr_t mtBar0ConnSec;
    uintptr_t mtBar0CbUds;
    uintptr_t mtBar0CbDin;
    uintptr_t mtBar0CbVlp;
    uintptr_t mtBar0CbOff;
    uintptr_t mtBar0CbRgu;

    XrConnv3Arbiter      arb;
    XrBtBringupTelemetry tel;
    XrMt6639PatchImage   patchImg;

    /* Slice 2A Bidirectional H4 HCI Bridge (all static BSS, 0 stack pressure!) */
    XrBtHciBridge        bridge;
    XrBtH4Frame          txScratchFrame;
    XrBtH4Frame          rxScratchFrame;
    uint8_t              pumpTxFrameBuf[XR_BT_H4_MAX_FRAME];
    uint8_t              pumpRxChunkBuf[512];

    /* Selftest scratch (never concurrently used with live bridge) */
    XrBtH4Parser         selftestHp;
    XrBtH4Frame          selftestFr;
};

static XringBtState gBt = {};

static bool ensureMmioMapped()
{
    if (gBt.mmioMapped) {
        return true;
    }
    if (gBt.isQemu) {
        return false;
    }
    gBt.crgBase      = ml_io_map(XR_BT_PERI_CRG_PA,       XR_BT_NS_REG_LIMIT);
    gBt.iomBase      = ml_io_map(XR_BT_PERI_IOM_PA,       XR_BT_NS_REG_LIMIT);
    gBt.iocBase      = ml_io_map(XR_BT_PERIR_IOC_PA,      XR_BT_NS_REG_LIMIT);
    gBt.gpioPageBase = ml_io_map(XR_CONNV3_GPIO_PAGE_PA,  XR_CONNV3_GPIO_PAGE_SIZE);
    gBt.uart3Base    = ml_io_map(XR_BT_DWUART3_PA,        XR_BT_DWUART3_MAP_SIZE);
    if (!gBt.crgBase || !gBt.iomBase || !gBt.iocBase || !gBt.gpioPageBase || !gBt.uart3Base) {
        return false;
    }
    gBt.gpio3Base  = gBt.gpioPageBase + static_cast<uintptr_t>(XR_CONNV3_GPIO3_BANK_OFF);
    gBt.gpio3Ver   = mmioRead32(gBt.gpio3Base, XR_CONNV3_DW_GPIO_VER_ID);
    gBt.gpio3Valid = xr_connv3_is_valid_gpio_ver(gBt.gpio3Ver);

    gBt.gpio4Base = gBt.gpioPageBase + static_cast<uintptr_t>(XR_CONNV3_GPIO4_BANK_OFF);
    gBt.gpio4Ver  = mmioRead32(gBt.gpio4Base, XR_CONNV3_DW_GPIO_VER_ID);
    if (!xr_connv3_is_valid_gpio_ver(gBt.gpio4Ver)) {
        kprintf("[XRING_BT] FAIL: unexpected dw_gpio4 VER_ID=0x%08x\n", gBt.gpio4Ver);
        return false;
    }
    gBt.mmioMapped = true;
    return true;
}

static __attribute__((noinline)) void ensureDiagMmioMapped(uint32_t pstage)
{
    if (gBt.isQemu) {
        return;
    }
    if (!gBt.diagMmioAttempted) {
        gBt.diagMmioAttempted = true;
        gBt.pctrlPage3Base = ml_io_map(XR_BT_PCTRL_PAGE3_PA, 0x1000u);
        gBt.lpisGpioBase   = ml_io_map(XR_CONNV3_LPIS_GPIO_PAGE_PA, XR_CONNV3_LPIS_GPIO_PAGE_SIZE);
        if (gBt.lpisGpioBase) {
            uint32_t v0 = mmioRead32(gBt.lpisGpioBase + XR_CONNV3_GPIO0_BANK_OFF, XR_CONNV3_DW_GPIO_VER_ID);
            uint32_t v1 = mmioRead32(gBt.lpisGpioBase + XR_CONNV3_GPIO1_BANK_OFF, XR_CONNV3_DW_GPIO_VER_ID);
            gBt.lpisGpio0Valid = xr_connv3_is_valid_gpio_ver(v0);
            gBt.lpisGpio1Valid = xr_connv3_is_valid_gpio_ver(v1);
        }
    }
    /* Map static MT6639 BAR0 pages ONLY when PCIe1 Wi-Fi is up & enumerated */
    if (!gBt.mtBar0Attempted &&
        pstage >= XR_CONNV3_PCIE_STAGE_READY &&
        pstage != XR_CONNV3_PCIE_STAGE_QEMU &&
        __atomic_load_n(&xring_pcie1_stats[1], __ATOMIC_ACQUIRE) == kMt6639VidDid) {
        gBt.mtBar0Attempted = true;
        gBt.mtBar0ConnCfg   = ml_io_map(kMtBar0ConnCfgPagePa,   0x1000u);
        gBt.mtBar0HostCsr   = ml_io_map(kMtBar0HostCsrPagePa,   0x1000u);
        gBt.mtBar0ConnRgu   = ml_io_map(kMtBar0ConnRguPagePa,   0x1000u);
        gBt.mtBar0ConnCfgOn = ml_io_map(kMtBar0ConnCfgOnPagePa, 0x1000u);
        gBt.mtBar0ConnSec   = ml_io_map(kMtBar0ConnSecPagePa,   0x1000u);
        gBt.mtBar0CbUds     = ml_io_map(kMtBar0CbUdsPagePa,     0x1000u);
        gBt.mtBar0CbDin     = ml_io_map(kMtBar0CbDinPagePa,     0x1000u);
        gBt.mtBar0CbVlp     = ml_io_map(kMtBar0CbVlpPagePa,     0x1000u);
        gBt.mtBar0CbOff     = ml_io_map(kMtBar0CbOffPagePa,     0x1000u);
        gBt.mtBar0CbRgu     = ml_io_map(kMtBar0CbRguPagePa,     0x1000u);
    }
}

/*
 * ZERO-WRITE read-only snapshot of 10 static MT6639 BAR0 pages + PCTRL_UART3_DEBUG + LPIS GPIO0/1.
 * Verifies CONN_CFG_IP_VERSION (0x7C011000) == E1/E2 before reading the other 9 BAR0 pages.
 */
static __attribute__((noinline)) void snapshotReadOnlyXray(uint32_t pstage, bool isPre)
{
    if (gBt.isQemu) {
        return;
    }
    ensureDiagMmioMapped(pstage);
    if (gBt.pctrlPage3Base) {
        gBt.tel.pctrl_uart3_dbg = mmioRead32(gBt.pctrlPage3Base, XR_BT_PCTRL_UART3_DBG_OFF);
    }
    if (gBt.lpisGpioBase) {
        if (gBt.lpisGpio0Valid) {
            gBt.tel.gpio0_ext = mmioRead32(gBt.lpisGpioBase + XR_CONNV3_GPIO0_BANK_OFF, XR_CONNV3_DW_GPIO_EXT);
        }
        if (gBt.lpisGpio1Valid) {
            gBt.tel.gpio1_ext = mmioRead32(gBt.lpisGpioBase + XR_CONNV3_GPIO1_BANK_OFF, XR_CONNV3_DW_GPIO_EXT);
        }
    }
    if (!gBt.mtBar0ConnCfg) {
        return;
    }
    if (pstage < XR_CONNV3_PCIE_STAGE_READY || pstage == XR_CONNV3_PCIE_STAGE_QEMU ||
        __atomic_load_n(&xring_pcie1_stats[1], __ATOMIC_ACQUIRE) != kMt6639VidDid) {
        return;
    }
    uint32_t ver = mmioRead32(gBt.mtBar0ConnCfg, 0x000u);
    gBt.tel.mt_conn_ver = ver;
    if (!xr_mt6639_bt_rgu_is_valid_ver(ver)) {
        return;
    }
    gBt.tel.mt_slp_wf = mmioRead32(gBt.mtBar0ConnCfg, 0x444u);
    uint32_t c2b      = mmioRead32(gBt.mtBar0ConnCfg, 0x454u);
    gBt.tel.mt_slp_b2c = mmioRead32(gBt.mtBar0ConnCfg, 0x464u);
    if (isPre) {
        gBt.tel.mt_slp_c2b_pre = c2b;
    } else {
        gBt.tel.mt_slp_c2b_post = c2b;
    }

    if (gBt.mtBar0HostCsr) {
        uint32_t pwr          = mmioRead32(gBt.mtBar0HostCsr, 0xA10u);
        gBt.tel.mt_strap      = mmioRead32(gBt.mtBar0HostCsr, 0xA00u);
        gBt.tel.mt_bgf_lpctl  = mmioRead32(gBt.mtBar0HostCsr, 0x030u);
        gBt.tel.mt_wakepu_top = mmioRead32(gBt.mtBar0HostCsr, 0x1A0u);
        gBt.tel.mt_wakepu_wf  = mmioRead32(gBt.mtBar0HostCsr, 0x1A4u);
        gBt.tel.mt_wakepu_bt  = mmioRead32(gBt.mtBar0HostCsr, 0x1A8u);
        if (isPre) {
            gBt.tel.mt_pwr_pre = pwr;
        } else {
            gBt.tel.mt_pwr_post = pwr;
        }
    }
    if (gBt.mtBar0ConnRgu) {
        gBt.tel.mt_wf_pwr_ctl  = mmioRead32(gBt.mtBar0ConnRgu, 0x010u);
        uint32_t bgf           = mmioRead32(gBt.mtBar0ConnRgu, 0x020u);
        gBt.tel.mt_bgf_cpu_rst = mmioRead32(gBt.mtBar0ConnRgu, 0x124u);
        gBt.tel.mt_bgf_sw_rst  = mmioRead32(gBt.mtBar0ConnRgu, 0x144u);
        gBt.tel.mt_wf_pwr_st   = mmioRead32(gBt.mtBar0ConnRgu, 0x400u);
        uint32_t bgfSt         = mmioRead32(gBt.mtBar0ConnRgu, 0x404u);
        gBt.tel.mt_bgf_on_ack  = mmioRead32(gBt.mtBar0ConnRgu, 0x414u);
        gBt.tel.mt_bgf_off_ack = mmioRead32(gBt.mtBar0ConnRgu, 0x424u);
        if (isPre) {
            gBt.tel.mt_bgf_pre        = bgf;
            gBt.tel.mt_bgf_pwr_st_pre = bgfSt;
        } else {
            gBt.tel.mt_bgf_post        = bgf;
            gBt.tel.mt_bgf_pwr_st_post = bgfSt;
        }
    }
    if (gBt.mtBar0ConnCfgOn) {
        gBt.tel.mt_bt_pwrctrl0 = mmioRead32(gBt.mtBar0ConnCfgOn, 0x208u);
    }
    if (gBt.mtBar0ConnSec) {
        gBt.tel.mt_sec_ctrl = mmioRead32(gBt.mtBar0ConnSec, 0x500u);
    }
    if (gBt.mtBar0CbUds) {
        gBt.tel.mt_uds_cnt = mmioRead32(gBt.mtBar0CbUds, 0x014u);
        gBt.tel.mt_uds_rsv = mmioRead32(gBt.mtBar0CbUds, 0x100u);
    }
    if (gBt.mtBar0CbDin) {
        uint32_t din        = mmioRead32(gBt.mtBar0CbDin, 0x200u);
        gBt.tel.mt_cb_mode3 = mmioRead32(gBt.mtBar0CbDin, 0x330u);
        gBt.tel.mt_cb_mode4 = mmioRead32(gBt.mtBar0CbDin, 0x340u);
        gBt.tel.mt_cb_mode5 = mmioRead32(gBt.mtBar0CbDin, 0x350u);
        gBt.tel.mt_cb_mode6 = mmioRead32(gBt.mtBar0CbDin, 0x360u);
        if (isPre) {
            gBt.tel.mt_din_pre = din;
        } else {
            gBt.tel.mt_din_post = din;
        }
    }
    if (gBt.mtBar0CbVlp) {
        gBt.tel.mt_vlp = mmioRead32(gBt.mtBar0CbVlp, 0x204u);
    }
    if (gBt.mtBar0CbOff) {
        gBt.tel.mt_slp_304 = mmioRead32(gBt.mtBar0CbOff, 0x304u);
        gBt.tel.mt_wf_off  = mmioRead32(gBt.mtBar0CbOff, 0x410u);
        gBt.tel.mt_bt_off  = mmioRead32(gBt.mtBar0CbOff, 0x414u);
    }
    if (gBt.mtBar0CbRgu) {
        gBt.tel.mt_rgu_wf       = mmioRead32(gBt.mtBar0CbRgu, 0x600u);
        uint32_t rguBt          = mmioRead32(gBt.mtBar0CbRgu, XR_MT6639_CB_RGU_BT_SUBSYS_OFF);
        gBt.tel.mt_slp_prot_rdy = mmioRead32(gBt.mtBar0CbRgu, 0x730u);
        if (isPre) {
            gBt.tel.mt_rgu_bt_pre = rguBt;
        } else {
            gBt.tel.mt_rgu_bt_post = rguBt;
        }
    }
}

static uint32_t readPcie1Stage();

static bool hwMtBar0ReadConnVer(void * /*ctx*/, uint32_t *verOut)
{
    if (!verOut || gBt.isQemu || !gBt.mtBar0ConnCfg) {
        return false;
    }
    uint32_t pstage = readPcie1Stage();
    if (pstage < XR_CONNV3_PCIE_STAGE_READY || pstage == XR_CONNV3_PCIE_STAGE_QEMU ||
        __atomic_load_n(&xring_pcie1_stats[1], __ATOMIC_ACQUIRE) != kMt6639VidDid) {
        return false;
    }
    *verOut = mmioRead32(gBt.mtBar0ConnCfg, 0x000u);
    return true;
}

static bool hwMtBar0BtRguRead32(void * /*ctx*/, uint32_t chipAddr, uint32_t *valOut)
{
    if (!valOut || gBt.isQemu || !gBt.mtBar0CbRgu || !gBt.mtBar0ConnCfg) {
        return false;
    }
    if (!xr_mt6639_bt_rgu_write_allowed(chipAddr)) {
        return false;
    }
    uint32_t pstage = readPcie1Stage();
    if (pstage < XR_CONNV3_PCIE_STAGE_READY || pstage == XR_CONNV3_PCIE_STAGE_QEMU ||
        __atomic_load_n(&xring_pcie1_stats[1], __ATOMIC_ACQUIRE) != kMt6639VidDid) {
        return false;
    }
    uint32_t ver = mmioRead32(gBt.mtBar0ConnCfg, 0x000u);
    if (!xr_mt6639_bt_rgu_is_valid_ver(ver)) {
        return false;
    }
    *valOut = mmioRead32(gBt.mtBar0CbRgu, XR_MT6639_CB_RGU_BT_SUBSYS_OFF);
    return true;
}

static bool hwMtBar0BtRguWrite32(void * /*ctx*/, uint32_t chipAddr, uint32_t val)
{
    if (gBt.isQemu || !gBt.mtBar0CbRgu || !gBt.mtBar0ConnCfg) {
        return false;
    }
    if (!xr_mt6639_bt_rgu_write_allowed(chipAddr)) {
        return false;
    }
    if (__atomic_load_n(&violin_knob_bt_rgu_kick, __ATOMIC_ACQUIRE) == 0u) {
        return false;
    }
    uint32_t pstage = readPcie1Stage();
    if (pstage < XR_CONNV3_PCIE_STAGE_READY || pstage == XR_CONNV3_PCIE_STAGE_QEMU ||
        __atomic_load_n(&xring_pcie1_stats[1], __ATOMIC_ACQUIRE) != kMt6639VidDid) {
        return false;
    }
    uint32_t ver = mmioRead32(gBt.mtBar0ConnCfg, 0x000u);
    if (!xr_mt6639_bt_rgu_is_valid_ver(ver)) {
        return false;
    }
    /* SOLE permitted MT6639 static-BAR0 write in bt@2.7a: CB_INFRA_RGU_BT_SUBSYS_RST (0x70028610) */
    mmioWrite32(gBt.mtBar0CbRgu, XR_MT6639_CB_RGU_BT_SUBSYS_OFF, val);
    return true;
}

static void hwMtBar0PreKickSnapshot(void * /*ctx*/)
{
    snapshotReadOnlyXray(readPcie1Stage(), false);
    kprintf("[XRING_BT] v2.7a guarded 0x70028610 RGU kick "
            "(rgu_wf=0x%08x rgu_bt=0x%08x bst=0x%08x c2b=0x%08x wfpwr=0x%08x bgfpwr=0x%08x)\n",
            gBt.tel.mt_rgu_wf, gBt.tel.mt_rgu_bt_post,
            gBt.tel.mt_bgf_pwr_st_post, gBt.tel.mt_slp_c2b_post,
            gBt.tel.mt_wf_pwr_ctl, gBt.tel.mt_bgf_post);
}

static uint32_t hwGpio3RegRead32(void * /*ctx*/, uint32_t off)
{
    if (!gBt.mmioMapped || !gBt.gpio3Valid || off >= XR_CONNV3_GPIO4_MAP_SIZE) return 0u;
    return mmioRead32(gBt.gpio3Base, off);
}

static void hwGpio3RegWrite32(void * /*ctx*/, uint32_t off, uint32_t val)
{
    if (!gBt.mmioMapped || !gBt.gpio3Valid || off >= XR_CONNV3_GPIO4_MAP_SIZE) return;
    mmioWrite32(gBt.gpio3Base, off, val);
}

static uint32_t hwGpio4RegRead32(void * /*ctx*/, uint32_t off)
{
    if (!gBt.mmioMapped || off >= XR_CONNV3_GPIO4_MAP_SIZE) return 0u;
    return mmioRead32(gBt.gpio4Base, off);
}

static void hwGpio4RegWrite32(void * /*ctx*/, uint32_t off, uint32_t val)
{
    if (!gBt.mmioMapped || off >= XR_CONNV3_GPIO4_MAP_SIZE) return;
    mmioWrite32(gBt.gpio4Base, off, val);
}

static void snapshotGpioTelemetry()
{
    if (!gBt.mmioMapped) {
        return;
    }
    gBt.tel.gpio3_ver = gBt.gpio3Ver;
    if (gBt.gpio3Valid) {
        gBt.tel.gpio3_ddr = mmioRead32(gBt.gpio3Base, XR_CONNV3_DW_GPIO_DDR);
        gBt.tel.gpio3_ext = mmioRead32(gBt.gpio3Base, XR_CONNV3_DW_GPIO_EXT);
    }
    gBt.tel.gpio4_ver = gBt.gpio4Ver;
    gBt.tel.gpio4_ddr = mmioRead32(gBt.gpio4Base, XR_CONNV3_DW_GPIO_DDR);
    gBt.tel.gpio4_ext = mmioRead32(gBt.gpio4Base, XR_CONNV3_DW_GPIO_EXT);
}

static uint32_t readPcie1Stage()
{
    uint32_t s0 = __atomic_load_n(&xring_pcie1_stats[0], __ATOMIC_ACQUIRE);
    return (s0 >> 16u) & 0xFFu;
}

static bool padToGpio4Bit(uint32_t pad, uint32_t *bitOut)
{
    switch (pad) {
    case XR_PAD_GPIO_WF_RST:     *bitOut = XR_GPIO4_BIT_WF_RST;     return true;
    case XR_PAD_GPIO_BT_RST:     *bitOut = XR_GPIO4_BIT_BT_RST;     return true;
    case XR_PAD_GPIO_EP_PMIC_EN: *bitOut = XR_GPIO4_BIT_EP_PMIC_EN; return true;
    default: return false;
    }
}

static bool hwGpioRead(void * /*ctx*/, uint32_t pad, uint32_t *valOut)
{
    if (!gBt.mmioMapped || !valOut) {
        return false;
    }
    if (pad == XR_PAD_GPIO_BT_FMD) {
        if (!gBt.gpio3Valid) return false;
        uint32_t ext3 = mmioRead32(gBt.gpio3Base, XR_CONNV3_DW_GPIO_EXT);
        *valOut = (ext3 >> XR_GPIO3_BIT_BT_FMD) & 1u;
        return true;
    }
    uint32_t bit = 0u;
    if (!padToGpio4Bit(pad, &bit)) {
        return false;
    }
    uint32_t ext = mmioRead32(gBt.gpio4Base, XR_CONNV3_DW_GPIO_EXT);
    *valOut = (ext >> bit) & 1u;
    return true;
}

static bool hwGpioWrite(void * /*ctx*/, uint32_t pad, bool high)
{
    if (!gBt.mmioMapped) {
        return false;
    }
    if (pad == XR_PAD_GPIO_BT_FMD) {
        if (!gBt.gpio3Valid) return false;
        return xr_connv3_dw_gpio3_write_fmd_pin(hwGpio3RegRead32, hwGpio3RegWrite32,
                                                nullptr, XR_GPIO3_BIT_BT_FMD, high);
    }
    uint32_t bit = 0u;
    if (!padToGpio4Bit(pad, &bit)) {
        return false;
    }
    if (pad == XR_PAD_GPIO_WF_RST) {
        return false;
    }
    /* Glitch-free silicon-exact order: DR0 (0x08) FIRST, then DDR (0x04)! */
    return xr_connv3_dw_gpio_write_pin(hwGpio4RegRead32, hwGpio4RegWrite32, nullptr, bit, high);
}

static void hwSleepMs(void * /*ctx*/, uint32_t ms)
{
    if (ms > 0u) IOSleep(ms);
}

static void hwDelayUs(void * /*ctx*/, uint32_t us)
{
    if (us > 0u) IODelay(us);
}

static uint32_t hwCrgRead32(void * /*ctx*/, uint32_t off)
{
    if (!gBt.mmioMapped || !xr_bt_offset_is_non_secure(off)) return 0u;
    return mmioRead32(gBt.crgBase, off);
}

static void hwCrgWrite32(void * /*ctx*/, uint32_t off, uint32_t val)
{
    if (!gBt.mmioMapped || !xr_bt_offset_is_non_secure(off)) return;
    mmioWrite32(gBt.crgBase, off, val);
}

static uint32_t hwIomRead32(void * /*ctx*/, uint32_t off)
{
    if (!gBt.mmioMapped || !xr_bt_offset_is_non_secure(off)) return 0u;
    return mmioRead32(gBt.iomBase, off);
}

static void hwIomWrite32(void * /*ctx*/, uint32_t off, uint32_t val)
{
    if (!gBt.mmioMapped || !xr_bt_offset_is_non_secure(off)) return;
    mmioWrite32(gBt.iomBase, off, val);
}

static uint32_t hwIocRead32(void * /*ctx*/, uint32_t off)
{
    if (!gBt.mmioMapped || !xr_bt_offset_is_non_secure(off)) return 0u;
    return mmioRead32(gBt.iocBase, off);
}

static void hwIocWrite32(void * /*ctx*/, uint32_t off, uint32_t val)
{
    if (!gBt.mmioMapped || !xr_bt_offset_is_non_secure(off)) return;
    mmioWrite32(gBt.iocBase, off, val);
}

static uint32_t hwUartRead32(void * /*ctx*/, uint32_t off)
{
    if (!gBt.mmioMapped || off >= XR_BT_DWUART3_MAP_SIZE) return 0xFFu;
    return mmioRead32(gBt.uart3Base, off);
}

static void hwUartWrite32(void * /*ctx*/, uint32_t off, uint32_t val)
{
    if (!gBt.mmioMapped || off >= XR_BT_DWUART3_MAP_SIZE) return;
    mmioWrite32(gBt.uart3Base, off, val);
}

static const char *stageName(uint32_t st)
{
    switch (st) {
    case XR_BT_STAGE_IDLE:         return "IDLE";
    case XR_BT_STAGE_WAIT_WIFI:    return "WAIT_WIFI";
    case XR_BT_STAGE_CLK_PINMUX1:  return "CLK_PINMUX1";
    case XR_BT_STAGE_BT_RST_HIGH:  return "BT_RST_HIGH";
    case XR_BT_STAGE_PINMUX2_RXD:  return "PINMUX2_RXD";
    case XR_BT_STAGE_WMT_GETBAUD:  return "WMT_GETBAUD";
    case XR_BT_STAGE_WMT_CTSRTS:   return "WMT_CTSRTS";
    case XR_BT_STAGE_WMT_SETBAUD1: return "WMT_SETBAUD1";
    case XR_BT_STAGE_WMT_WAKE1:    return "WMT_WAKE1";
    case XR_BT_STAGE_PATCH_V2:     return "PATCH_V2";
    case XR_BT_STAGE_CONNFEM:      return "CONNFEM";
    case XR_BT_STAGE_WMT_SETBAUD2: return "WMT_SETBAUD2";
    case XR_BT_STAGE_WMT_WAKE2:    return "WMT_WAKE2";
    case XR_BT_STAGE_WMT_PWR_ON:   return "WMT_PWR_ON";
    case XR_BT_STAGE_HCI_PROBE:    return "HCI_PROBE";
    case XR_BT_STAGE_READY:        return "READY";
    case XR_BT_STAGE_ERROR:        return "ERROR";
    default:                       return "UNK";
    }
}

/*
 * Encode IODeviceTree C-string properties as NUL-terminated OSData (matching Apple ADT &
 * ViolinGopProbe.cpp:140-149). CRITICAL: 24A446 IOMobileFramebuffer iterates children of
 * IODeviceTree:/arm-io and calls unguarded CFDataGetBytes() on "device_type" and "compatible";
 * passing OSString crashes backboardd, MobileGestaltHelper, and PerfPowerServices!
 */
static bool setDtCStringData(IORegistryEntry *entry, const char *key, const char *val)
{
    if (!entry || !key || !val) {
        return false;
    }
    size_t len = 0u;
    while (val[len] != '\0') {
        ++len;
    }
    OSData *data = OSData::withBytes(val, static_cast<unsigned int>(len + 1u));
    if (!data) {
        return false;
    }
    bool ok = entry->setProperty(key, data);
    data->release();
    return ok;
}

/*
 * Publish plain `new IOService` named "bluetooth" (0 new OSMetaClass, 0 vtables,
 * +0 B __DATA_CONST!) matching 24A446 bluetoothd's IOServiceNameMatching("bluetooth").
 */
static void publishBluetoothIOService(uint32_t activeBaud)
{
    if (gBt.ioServicePublished || gBt.isQemu) {
        return;
    }

    uint8_t mac[6];
    bool hasMac = false;
    if (gBt.tel.bd_addr_valid) {
        for (unsigned i = 0u; i < 6u; ++i) {
            mac[i] = gBt.tel.bd_addr[5u - i];
            if (mac[i] != 0u) hasMac = true;
        }
    }
    if (!hasMac) {
        uint64_t h = 0xCBF29CE484222325ULL;
        IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
        if (chosen) {
            OSData *ecid = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
            if (ecid && ecid->getLength() > 0u) {
                const uint8_t *p = static_cast<const uint8_t *>(ecid->getBytesNoCopy());
                for (unsigned i = 0u; i < ecid->getLength(); ++i) {
                    h = (h ^ p[i]) * 0x100000001B3ULL;
                }
            }
            chosen->release();
        }
        for (unsigned i = 0u; i < 6u; ++i) {
            mac[i] = static_cast<uint8_t>((h >> (i * 8u)) & 0xFFu);
        }
        mac[0] = (mac[0] & 0xFEu) | 0x02u;
    }

    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (chosen) {
        (void)chosen->setProperty("mac-address-bluetooth0", mac, sizeof(mac));
        chosen->release();
    }

    IOService *svc = new IOService;
    if (!svc || !svc->init()) {
        if (svc) svc->release();
        kprintf("[XRING_BT] IOService('bluetooth') init failed\n");
        return;
    }
    svc->setName("bluetooth");
    svc->setName("bluetooth", gIODTPlane);

    uint8_t encLe[4], spdLe[4];
    /*
     * bt@2.5+: transport-encoding = <3> (H4BC @ 0x100c1c500 in 24A446 bluetoothd):
     *   - Uses exact same POSIX/Skywalk com.apple.uart.sk.bluetooth driver (0x100c1c360)
     *     with 100% pure H4 framing ({0x01, 0x02, 0x03, 0x04, 0x07}, 0 extra wire bytes).
     *   - Fixes H4 (<1>) NULL vtable[+0x60] PAC crash in OI_STOP_STACK (0x1003083cc)!
     */
    xr_bt_put_le32(encLe, 3u);
    xr_bt_put_le32(spdLe, activeBaud ? activeBaud : XR_BT_BAUD_4M);

    OSData   *encData = OSData::withBytes(encLe, sizeof(encLe));
    OSData   *spdData = OSData::withBytes(spdLe, sizeof(spdLe));
    OSData   *macData = OSData::withBytes(mac, sizeof(mac));
    OSString *bsdName = OSString::withCString("uart.bluetooth");

    bool ok = (encData && spdData && macData && bsdName);
    if (ok) {
        /* bt@2.7a: ALL IODeviceTree string properties MUST be NUL-terminated OSData! */
        ok = setDtCStringData(svc, "name", "bluetooth") &&
             setDtCStringData(svc, "device_type", "bluetooth") &&
             setDtCStringData(svc, "transport", "uart") &&
             svc->setProperty("IOBuiltin", kOSBooleanTrue) &&
             svc->setProperty("BSD Name", bsdName) &&
             svc->setProperty("transport-encoding", encData) &&
             svc->setProperty("transport-speed", spdData) &&
             svc->setProperty("local-mac-address", macData) &&
             svc->setProperty("bluetooth-mac", macData);
    }
    if (encData) encData->release();
    if (spdData) spdData->release();
    if (macData) macData->release();
    if (bsdName) bsdName->release();

    IOService *platform = IOService::getPlatform();
    if (ok && platform && svc->attach(platform)) {
        /*
         * Also attach into gIODTPlane so 24A446 bluetoothd FindLocalMacAddress
         * (0x1001f4d48: IORegistryEntrySearchCFProperty(svc, "IODeviceTree",
         * "local-mac-address", ..., kIORegistryIterateRecursively)) always succeeds!
         */
        IORegistryEntry *dtParent = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
        if (!dtParent) {
            dtParent = IORegistryEntry::getRegistryRoot();
            if (dtParent) dtParent->retain();
        }
        if (dtParent) {
            (void)svc->attachToParent(dtParent, gIODTPlane);
            dtParent->release();
        }
        gBt.btService = svc;
        gBt.ioServicePublished = true;
        svc->registerService();
        kprintf("[XRING_BT] published IOService('bluetooth') dt_osdata=1 enc=H4BC(3) mac=%02x:%02x:%02x:%02x:%02x:%02x baud=%u\n",
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], activeBaud);
    } else {
        svc->release();
        kprintf("[XRING_BT] IOService('bluetooth') attach failed\n");
    }
}

/*
 * Bounded Bidirectional H4 HCI Pump Thread (Slice 2A, active only when bt.enable == 2).
 */
static void btHciPumpWorker(void * /*param*/, int /*wait_result*/)
{
    XrBtUartHwOps uops = {
        nullptr,
        hwCrgRead32, hwCrgWrite32,
        hwIomRead32, hwIomWrite32,
        hwIocRead32, hwIocWrite32,
        hwUartRead32, hwUartWrite32,
        hwDelayUs, hwSleepMs, hwNowUs
    };

    kprintf("[XRING_BT] Slice 2A H4 HCI pump started\n");
    uint32_t idleTicks = 0u;

    while (__atomic_load_n(&gBt.pumpStopReq, __ATOMIC_ACQUIRE) == 0u &&
           __atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE) == XR_BT_ENABLE_SLICE2A_SKYWALK) {
        bool txDidWork = false;
        bool rxDidWork = false;

        for (uint32_t txLoop = 0u; txLoop < 8u; ++txLoop) {
            uint16_t txLen = 0u;
            if (gBt.bridgeLock) lck_mtx_lock(gBt.bridgeLock);
            txLen = xr_bt_bridge_tx_pop(&gBt.bridge, gBt.pumpTxFrameBuf, sizeof(gBt.pumpTxFrameBuf));
            if (gBt.bridgeLock) lck_mtx_unlock(gBt.bridgeLock);
            if (txLen == 0u) {
                break;
            }
            int trc = xr_bt_uart_tx_poll(&uops, gBt.pumpTxFrameBuf, txLen, 20000u);
            if (trc == XR_BT_OK) {
                gBt.tel.tx_bytes += txLen;
                txDidWork = true;
            } else if (trc == XR_BT_ERR_DEAD_BUS) {
                gBt.tel.last_error = XR_BT_ERR_DEAD_BUS;
                kprintf("[XRING_BT] H4 pump TX dead-bus abort\n");
                goto exit_pump;
            }
        }

        /* Coalesce up to 4x512 B (2048 B) UART RX drain into a single Skywalk RX kick per tick */
        uint32_t rxEnqTotal = 0u;
        for (uint32_t rxBatch = 0u; rxBatch < 4u; ++rxBatch) {
            size_t rxCnt = 0u;
            while (rxCnt < sizeof(gBt.pumpRxChunkBuf)) {
                uint32_t lsr = hwUartRead32(nullptr, XR_DW_UART_LSR) & 0xFFu;
                if (lsr == 0xFFu) {
                    gBt.tel.last_error = XR_BT_ERR_DEAD_BUS;
                    kprintf("[XRING_BT] H4 pump RX dead-bus abort\n");
                    goto exit_pump;
                }
                if ((lsr & XR_DW_LSR_DR) == 0u) {
                    break;
                }
                gBt.pumpRxChunkBuf[rxCnt++] = static_cast<uint8_t>(hwUartRead32(nullptr, XR_DW_UART_RBR) & 0xFFu);
            }
            if (rxCnt == 0u) {
                break;
            }
            gBt.tel.rx_bytes += static_cast<uint32_t>(rxCnt);
            if (gBt.bridgeLock) lck_mtx_lock(gBt.bridgeLock);
            rxEnqTotal += xr_bt_bridge_rx_feed_uart_bytes(&gBt.bridge, gBt.pumpRxChunkBuf, rxCnt, &gBt.rxScratchFrame);
            if (gBt.bridgeLock) lck_mtx_unlock(gBt.bridgeLock);
            rxDidWork = true;
            if (rxCnt < sizeof(gBt.pumpRxChunkBuf)) {
                break;
            }
        }
        if (rxEnqTotal > 0u) {
            xring_bt_skywalk_kick_rx();
        }

        const uint32_t sleepMs = xr_bt_pump_calc_sleep_ms(txDidWork, rxDidWork, idleTicks);
        if (txDidWork || rxDidWork) {
            idleTicks = 0u;
        } else if (idleTicks < 20u) {
            idleTicks++;
        }
        IOSleep(sleepMs);
    }

exit_pump:
    kprintf("[XRING_BT] Slice 2A H4 HCI pump stopped\n");
    __atomic_store_n(&gBt.pumpRunning, 0u, __ATOMIC_RELEASE);
}

static void stopHciPumpBounded()
{
    __atomic_store_n(&gBt.pumpStopReq, 1u, __ATOMIC_SEQ_CST);
    xring_bt_skywalk_set_active(0);
    for (uint32_t w = 0u; w < 100u; ++w) {
        if (__atomic_load_n(&gBt.pumpRunning, __ATOMIC_ACQUIRE) == 0u) {
            break;
        }
        IOSleep(10u);
    }
}

static int startHciPumpIfIdle()
{
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&gBt.pumpRunning, &expected, 1u, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    __atomic_store_n(&gBt.pumpStopReq, 0u, __ATOMIC_RELEASE);
    thread_t th = nullptr;
    int kr = kernel_thread_start(btHciPumpWorker, nullptr, &th);
    if (kr != 0) {
        __atomic_store_n(&gBt.pumpRunning, 0u, __ATOMIC_RELEASE);
        return -1;
    }
    if (th) {
        thread_deallocate(th);
    }
    return 0;
}

static __attribute__((noinline)) void logBringupFailureDiag(int rc)
{
    const auto &t = gBt.tel;
    kprintf("[XRING_BT] v2.7a FAILED stage=%s(%u) rc=%d tx=%u rx=%u n00=%u nff=%u lsr_err=0x%x "
            "clk=%uHz dlf=%u lb=(ok=%u,us=%u,baud=%u,mclk=%u,cal=%u) fmd=%u "
            "rk=(allow=%u,kick=%u,pad=%u,woke=%u) "
            "div=0x%x->0x%x gt1=0x%x rst2=0x%x g3=(0x%x/0x%x) g4=(0x%x/0x%x,phys=%u)\n",
            stageName(t.stage), t.stage, rc,
            t.tx_bytes, t.rx_bytes, t.rx_noise_00, t.rx_noise_ff, t.lsr_err_or,
            t.uart_clk_hz, t.dlf_bits,
            static_cast<unsigned>(t.loopback_ok), t.lb_dt_us, t.lb_meas_baud,
            t.lb_meas_clk_hz, static_cast<unsigned>(t.clk_calibrated),
            static_cast<unsigned>(t.fmd_pulsed),
            static_cast<unsigned>(t.mt_rgu_kick_allowed),
            static_cast<unsigned>(t.mt_rgu_kicked),
            static_cast<unsigned>(t.mt_rgu_pad_retry),
            static_cast<unsigned>(t.mt_rgu_woke_chip),
            t.clkdiv3_before, t.clkdiv3_after, t.clkgt1_ro, t.rst2_ro,
            t.gpio3_ddr, t.gpio3_ext, t.gpio4_ddr, t.gpio4_ext,
            gBt.arb.bt_rst_phys ? 1u : 0u);
    kprintf("[XRING_BT] UART3 ucv=0x%x cpr=0x%x lcr=0x%x mcr=0x%x lsr=0x%x msr=0x%x usr=0x%x tfl=%u rfl=%u "
            "pctrl_u3=0x%x g0=0x%x g1=0x%x PADS iom=(%x,%x,%x,%x,%x) ioc=(%x,%x,%x,%x,%x)\n",
            t.uart_ucv, t.uart_cpr, t.uart_lcr, t.uart_mcr, t.uart_lsr, t.uart_msr,
            t.uart_usr, t.uart_tfl, t.uart_rfl,
            t.pctrl_uart3_dbg, t.gpio0_ext, t.gpio1_ext,
            t.iom_snap[0], t.iom_snap[1], t.iom_snap[2], t.iom_snap[3], t.iom_snap[4],
            t.ioc_snap[0], t.ioc_snap[1], t.ioc_snap[2], t.ioc_snap[3], t.ioc_snap[4]);
    kprintf("[XRING_BT] MT6639_RO1 ver=0x%08x pwr=(0x%08x->0x%08x) wfctl=0x%08x bgf=(0x%08x->0x%08x) "
            "din=(0x%08x->0x%08x) strap=0x%08x vlp=0x%08x wfoff=0x%08x btoff=0x%08x slp304=0x%08x\n",
            t.mt_conn_ver, t.mt_pwr_pre, t.mt_pwr_post, t.mt_wf_pwr_ctl,
            t.mt_bgf_pre, t.mt_bgf_post, t.mt_din_pre, t.mt_din_post,
            t.mt_strap, t.mt_vlp, t.mt_wf_off, t.mt_bt_off, t.mt_slp_304);
    kprintf("[XRING_BT] MT6639_RO2 rgu=(wf=0x%08x,bt=0x%08x->0x%08x,rdy=0x%08x) "
            "pwrst=(wf=0x%08x,bgf=0x%08x->0x%08x,on=0x%08x,off=0x%08x) "
            "bgfrst=(cpu=0x%08x,sw=0x%08x) gals=(wf=0x%08x,c2b=0x%08x->0x%08x,b2c=0x%08x)\n",
            t.mt_rgu_wf, t.mt_rgu_bt_pre, t.mt_rgu_bt_post, t.mt_slp_prot_rdy,
            t.mt_wf_pwr_st, t.mt_bgf_pwr_st_pre, t.mt_bgf_pwr_st_post,
            t.mt_bgf_on_ack, t.mt_bgf_off_ack,
            t.mt_bgf_cpu_rst, t.mt_bgf_sw_rst,
            t.mt_slp_wf, t.mt_slp_c2b_pre, t.mt_slp_c2b_post, t.mt_slp_b2c);
    kprintf("[XRING_BT] MT6639_RO3 lpctl=0x%08x wpu=(t=0x%08x,w=0x%08x,b=0x%08x) pwr0=0x%08x sec=0x%08x "
            "uds=(cnt=0x%08x,rsv=0x%08x) mode=(m3=0x%08x,m4=0x%08x,m5=0x%08x,m6=0x%08x) "
            "raw_rx(%u)=%02x %02x %02x %02x %02x %02x %02x %02x\n",
            t.mt_bgf_lpctl, t.mt_wakepu_top, t.mt_wakepu_wf, t.mt_wakepu_bt,
            t.mt_bt_pwrctrl0, t.mt_sec_ctrl, t.mt_uds_cnt, t.mt_uds_rsv,
            t.mt_cb_mode3, t.mt_cb_mode4, t.mt_cb_mode5, t.mt_cb_mode6,
            static_cast<unsigned>(t.raw_rx_len),
            t.raw_rx_sample[0], t.raw_rx_sample[1], t.raw_rx_sample[2], t.raw_rx_sample[3],
            t.raw_rx_sample[4], t.raw_rx_sample[5], t.raw_rx_sample[6], t.raw_rx_sample[7]);
}

static void btBringupWorker(void * /*param*/, int /*wait_result*/)
{
    const uint32_t wantEnable = __atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE);
    const uint32_t wantBaud   = (__atomic_load_n(&violin_knob_bt_baud, __ATOMIC_ACQUIRE) != 0u)
                                    ? XR_BT_BAUD_12M : XR_BT_BAUD_4M;

    if (gBt.isQemu) {
        kprintf("[XRING_BT] worker skipped under QEMU (bt.enable=%u)\n", wantEnable);
        __atomic_store_n(&gBt.workerRunning, 0u, __ATOMIC_RELEASE);
        return;
    }

    if (wantEnable == XR_BT_ENABLE_OFF) {
        stopHciPumpBounded();
        if (gBt.mmioMapped && (gBt.arb.bt_rst_high || gBt.arb.bt_rst_phys)) {
            XrConnv3HwOps gops = { nullptr, hwGpioRead, hwGpioWrite, hwSleepMs };
            uint32_t pstage = readPcie1Stage();
            int prc = xr_connv3_bt_power_off(&gBt.arb, &gops, pstage);
            snapshotGpioTelemetry();
            kprintf("[XRING_BT] power_off rc=%d pcie_stage=%u pmic_owned_by_wifi=%u g4=(0x%x/0x%x)\n",
                    prc, pstage, gBt.arb.wifi_owns_pmic ? 1u : 0u,
                    gBt.tel.gpio4_ddr, gBt.tel.gpio4_ext);
        }
        gBt.hwReady        = false;
        gBt.tel.stage      = XR_BT_STAGE_IDLE;
        gBt.tel.last_error = XR_BT_OK;
        __atomic_store_n(&gBt.workerRunning, 0u, __ATOMIC_RELEASE);
        return;
    }

    if (wantEnable == XR_BT_ENABLE_SLICE1_HW && gBt.hwReady) {
        stopHciPumpBounded();
        kprintf("[XRING_BT] Slice 2A paused -> Slice 1 HW READY maintained\n");
        __atomic_store_n(&gBt.workerRunning, 0u, __ATOMIC_RELEASE);
        return;
    }

    if (!gBt.hwReady) {
        if (!ensureMmioMapped()) {
            gBt.tel.stage      = XR_BT_STAGE_ERROR;
            gBt.tel.last_error = XR_BT_ERR_DEAD_BUS;
            kprintf("[XRING_BT] MMIO map failed\n");
            __atomic_store_n(&gBt.workerRunning, 0u, __ATOMIC_RELEASE);
            return;
        }

        gBt.tel.stage = XR_BT_STAGE_WAIT_WIFI;

        /* Phase 1: Wait for NGPUADD2 firmware unpack (abort immediately if user disabled BT) */
        for (uint32_t w = 0u; w < 200u && violin_wifi_fw_ready() == 0; ++w) {
            if (__atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE) == XR_BT_ENABLE_OFF) {
                gBt.tel.stage = XR_BT_STAGE_IDLE;
                __atomic_store_n(&gBt.workerRunning, 0u, __ATOMIC_RELEASE);
                return;
            }
            IOSleep(100u);
        }

        /* Phase 2: Strict race-free Wi-Fi 7 cold-boot barrier (wait for pcie_stage>=7 + MT6639 + STA active) */
        uint32_t pstage = readPcie1Stage();
        uint32_t vidDid = __atomic_load_n(&xring_pcie1_stats[1], __ATOMIC_ACQUIRE);
        uint32_t wfSt3  = __atomic_load_n(&xring_pcie1_stats[3], __ATOMIC_ACQUIRE);
        uint32_t pcie7ElapsedMs = 0u;
        for (uint32_t w = 0u; w < 500u &&
             !xr_connv3_wifi_boot_ready(gBt.pcieExpected, pstage, vidDid, wfSt3, pcie7ElapsedMs); ++w) {
            if (__atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE) == XR_BT_ENABLE_OFF) {
                gBt.tel.stage = XR_BT_STAGE_IDLE;
                __atomic_store_n(&gBt.workerRunning, 0u, __ATOMIC_RELEASE);
                return;
            }
            IOSleep(50u);
            pstage = readPcie1Stage();
            vidDid = __atomic_load_n(&xring_pcie1_stats[1], __ATOMIC_ACQUIRE);
            wfSt3  = __atomic_load_n(&xring_pcie1_stats[3], __ATOMIC_ACQUIRE);
            if (pstage >= XR_CONNV3_PCIE_STAGE_READY && pstage != XR_CONNV3_PCIE_STAGE_QEMU &&
                vidDid == kMt6639VidDid) {
                pcie7ElapsedMs += 50u;
            }
        }
        if (!xr_connv3_wifi_boot_ready(gBt.pcieExpected, pstage, vidDid, wfSt3, pcie7ElapsedMs)) {
            gBt.tel.stage      = XR_BT_STAGE_ERROR;
            gBt.tel.last_error = XR_BT_ERR_WIFI_BUSY;
            kprintf("[XRING_BT] Wi-Fi PCIe1 not ready (stage=%u ep=0x%08x wf=0x%08x), aborting BT bring-up safely\n",
                    pstage, vidDid, wfSt3);
            __atomic_store_n(&gBt.workerRunning, 0u, __ATOMIC_RELEASE);
            return;
        }
        if (gBt.pcieExpected && (wfSt3 & XR_CONNV3_WIFI_STA_READY_BIT) != 0u) {
            IOSleep(250u); /* Settle margin for Wi-Fi en0 ifnet_attach before BT GPIO/RGU */
        }

        uint8_t *fwBuf = nullptr;
        size_t   fwLen = 0u;
        int frc = violin_wifi_fw_read(kMt6639BtFwPath, &fwBuf, &fwLen);
        if (frc != 0 || !fwBuf || fwLen == 0u) {
            gBt.tel.stage      = XR_BT_STAGE_ERROR;
            gBt.tel.last_error = XR_BT_ERR_FW_PARSE;
            kprintf("[XRING_BT] fw read failed rc=%d path=%s\n", frc, kMt6639BtFwPath);
            if (fwBuf) violin_wifi_fw_free(fwBuf, fwLen);
            __atomic_store_n(&gBt.workerRunning, 0u, __ATOMIC_RELEASE);
            return;
        }

        const bool allowRguKick = (__atomic_load_n(&violin_knob_bt_rgu_kick, __ATOMIC_ACQUIRE) != 0u);
        kprintf("[XRING_BT] v2.7a starting MT6639 bring-up: en=%u fw=%zu B baud=%u rgu_kick=%u pcie=%u wf=0x%08x g3ver=0x%08x g4ver=0x%08x\n",
                wantEnable, fwLen, wantBaud, allowRguKick ? 1u : 0u, pstage, wfSt3, gBt.gpio3Ver, gBt.gpio4Ver);

        /* Match running-fdt.dts uart3_4_rxd_init (PAD_GPIO_129 input-enable before BT_RST rise) */
        (void)xr_connv3_dw_gpio_set_input_bit(hwGpio4RegRead32, hwGpio4RegWrite32,
                                              nullptr, XR_GPIO4_BIT_UART3_RXD);

        /* Pre-BT_RST ZERO-WRITE RO snapshot of 10 MT6639 static BAR0 pages + PCTRL + LPIS GPIO0/1 */
        xr_bt_memzero(&gBt.tel, sizeof(gBt.tel));
        snapshotReadOnlyXray(pstage, true);

        XrConnv3HwOps gops = { nullptr, hwGpioRead, hwGpioWrite, hwSleepMs };
        XrBtUartHwOps uops = {
            nullptr,
            hwCrgRead32, hwCrgWrite32,
            hwIomRead32, hwIomWrite32,
            hwIocRead32, hwIocWrite32,
            hwUartRead32, hwUartWrite32,
            hwDelayUs, hwSleepMs, hwNowUs
        };
        XrBtMtRguOps rguOps = {
            nullptr,
            hwMtBar0ReadConnVer,
            hwMtBar0BtRguRead32,
            hwMtBar0BtRguWrite32,
            hwMtBar0PreKickSnapshot,
            hwSleepMs
        };

        /* In standalone BT mode only (Wi-Fi OFF, EP_PMIC_EN=0), ensure clk_32k_o2 is enabled */
        uint32_t preWf = 0u, preBt = 0u, prePmic = 0u;
        if (xr_connv3_probe_live_state(&gBt.arb, &gops, &preWf, &preBt, &prePmic) == XR_CONNV3_OK &&
            preWf == 0u && prePmic == 0u) {
            uint8_t c32Before = 0u, c32After = 0u;
            int c32Rc = xring_pmic_enable_clk32k_o2(&c32Before, &c32After);
            kprintf("[XRING_BT] standalone clk_32k_o2 rc=%d reg0x1001=(0x%02x->0x%02x)\n",
                    c32Rc, static_cast<unsigned>(c32Before), static_cast<unsigned>(c32After));
        }

        int rc = xr_mt6639_bt_bringup_ex(&gBt.arb, &gops, &uops, &rguOps, allowRguKick,
                                         pstage, wantBaud, fwBuf, fwLen, &gBt.patchImg, &gBt.tel);
        violin_wifi_fw_free(fwBuf, fwLen);
        snapshotGpioTelemetry();
        snapshotReadOnlyXray(pstage, false);

        if (rc != XR_BT_OK) {
            xr_bt_uart_snapshot_hw(&uops, &gBt.tel);
            logBringupFailureDiag(rc);
            __atomic_store_n(&gBt.workerRunning, 0u, __ATOMIC_RELEASE);
            return;
        }
        gBt.hwReady = true;
        kprintf("[XRING_BT] v2.7a Slice 1 READY baud=%u clk=%uHz(dlf=%u,cal=%u,lb=%uus/%ubps) fmd=%u "
                "rk=(%u/%u/%u/%u/%u) rgu=(0x%x->0x%x) bst=(0x%x->0x%x) "
                "div=0x%x g4=(0x%x/0x%x) fw_sec=%u fw_sent=%u mfr=0x%04x hci=%u.%u "
                "bd=%02x:%02x:%02x:%02x:%02x:%02x pwr=(0x%x->0x%x) bgf=(0x%x->0x%x) wifi_safe=%u\n",
                gBt.tel.active_baud, gBt.tel.uart_clk_hz, gBt.tel.dlf_bits,
                static_cast<unsigned>(gBt.tel.clk_calibrated),
                gBt.tel.lb_dt_us, gBt.tel.lb_meas_baud,
                static_cast<unsigned>(gBt.tel.fmd_pulsed),
                static_cast<unsigned>(gBt.tel.mt_rgu_kick_allowed),
                static_cast<unsigned>(gBt.tel.mt_rgu_fastpath),
                static_cast<unsigned>(gBt.tel.mt_rgu_kicked),
                static_cast<unsigned>(gBt.tel.mt_rgu_pad_retry),
                static_cast<unsigned>(gBt.tel.mt_rgu_woke_chip),
                gBt.tel.mt_rgu_bt_pre, gBt.tel.mt_rgu_bt_post,
                gBt.tel.mt_bgf_pwr_st_pre, gBt.tel.mt_bgf_pwr_st_post,
                gBt.tel.clkdiv3_after, gBt.tel.gpio4_ddr, gBt.tel.gpio4_ext,
                gBt.tel.fw_sections_done, gBt.tel.fw_payload_sent,
                gBt.tel.lmp_mfr, gBt.tel.hci_ver, gBt.tel.hci_rev,
                gBt.tel.bd_addr[5], gBt.tel.bd_addr[4], gBt.tel.bd_addr[3],
                gBt.tel.bd_addr[2], gBt.tel.bd_addr[1], gBt.tel.bd_addr[0],
                gBt.tel.mt_pwr_pre, gBt.tel.mt_pwr_post,
                gBt.tel.mt_bgf_pre, gBt.tel.mt_bgf_post,
                gBt.tel.wifi_safe ? 1u : 0u);
    }

    /* Re-check runtime knob in case user toggled bt.enable=0 mid-bringup */
    const uint32_t curEnable = __atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE);
    if (curEnable == XR_BT_ENABLE_OFF) {
        stopHciPumpBounded();
        if (gBt.mmioMapped && (gBt.arb.bt_rst_high || gBt.arb.bt_rst_phys)) {
            XrConnv3HwOps gops = { nullptr, hwGpioRead, hwGpioWrite, hwSleepMs };
            (void)xr_connv3_bt_power_off(&gBt.arb, &gops, readPcie1Stage());
        }
        gBt.hwReady        = false;
        gBt.tel.stage      = XR_BT_STAGE_IDLE;
        gBt.tel.last_error = XR_BT_OK;
        __atomic_store_n(&gBt.workerRunning, 0u, __ATOMIC_RELEASE);
        return;
    }

    /* Slice 2A: Attach Skywalk NEXUS_TYPE_KERNEL_PIPE + IOService("bluetooth") + H4 pump! */
    if (curEnable == XR_BT_ENABLE_SLICE2A_SKYWALK && gBt.hwReady) {
        if (gBt.bridgeLock) lck_mtx_lock(gBt.bridgeLock);
        xr_bt_bridge_init(&gBt.bridge, true /* Slice 2A Broadcom VSC compat */);
        if (gBt.bridgeLock) lck_mtx_unlock(gBt.bridgeLock);

        publishBluetoothIOService(gBt.tel.active_baud);

        int skrc = xring_bt_skywalk_start(gBt.tel.active_baud);
        if (skrc != 0) {
            gBt.tel.last_error = skrc;
            kprintf("[XRING_BT] Slice 2A Skywalk start failed rc=%d\n", skrc);
        } else {
            (void)startHciPumpIfIdle();
        }
    }

    __atomic_store_n(&gBt.workerRunning, 0u, __ATOMIC_RELEASE);
}

static int launchWorkerIfIdle()
{
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&gBt.workerRunning, &expected, 1u, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    __atomic_add_fetch(&gBt.bringupAttempts, 1u, __ATOMIC_RELAXED);
    thread_t th = nullptr;
    int kr = kernel_thread_start(btBringupWorker, nullptr, &th);
    if (kr != 0) {
        __atomic_store_n(&gBt.workerRunning, 0u, __ATOMIC_RELEASE);
        return -1;
    }
    if (th) {
        thread_deallocate(th);
    }
    return 0;
}

} /* anonymous namespace */

extern "C" {

void xring_bt_kprintf(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    kprintf("%s", buf);
}

void xring_bt_bridge_tx_from_skywalk(const uint8_t *data, uint32_t len)
{
    if (!data || len == 0u) return;
    uint32_t synth = 0u;
    if (gBt.bridgeLock) lck_mtx_lock(gBt.bridgeLock);
    synth = xr_bt_bridge_tx_feed_bytes(&gBt.bridge, data, len, &gBt.txScratchFrame);
    if (gBt.bridgeLock) lck_mtx_unlock(gBt.bridgeLock);
    if (synth > 0u) {
        xring_bt_skywalk_kick_rx();
    }
}

uint32_t xring_bt_bridge_rx_to_skywalk(uint8_t *out, uint32_t max_len)
{
    if (!out || max_len == 0u) return 0u;
    uint16_t got = 0u;
    if (gBt.bridgeLock) lck_mtx_lock(gBt.bridgeLock);
    got = xr_bt_bridge_rx_pop(&gBt.bridge, out, max_len);
    if (gBt.bridgeLock) lck_mtx_unlock(gBt.bridgeLock);
    return (uint32_t)got;
}

static __attribute__((noinline)) int runSlice1Selftest(uint32_t *passedOut)
{
    return xr_bt_v2_run_selftest_with_scratch(passedOut, &gBt.patchImg,
                                              &gBt.selftestHp, &gBt.selftestFr);
}

static __attribute__((noinline)) int runSlice2ASelftest(uint32_t *passedOut)
{
    return xr_bt_v21_run_bridge_selftest(passedOut, &gBt.bridge, &gBt.selftestFr);
}

int xring_bt_selftest(uint32_t *passed_out)
{
    uint32_t p1 = 0u, p2 = 0u;
    int r1 = runSlice1Selftest(&p1);
    int r2 = runSlice2ASelftest(&p2);
    xr_bt_bridge_init(&gBt.bridge, true);
    if (passed_out) {
        *passed_out = p1 + p2;
    }
    return (r1 == XR_BT_OK && r2 == XR_BT_OK && (p1 + p2) == XR_BT_V21_SELFTEST_TOTAL)
               ? XR_BT_OK : -1;
}

int xring_bt_boot_init(void)
{
    if (gBt.bootInitDone) {
        return 0;
    }
    gBt.lock       = IOLockAlloc();
    gBt.bridgeLock = IOLockAlloc();
    xr_connv3_arbiter_init(&gBt.arb, true);
    xr_bt_memzero(&gBt.tel, sizeof(gBt.tel));
    xr_bt_bridge_init(&gBt.bridge, true);

    uint32_t qemuArg = 0u;
    (void)PE_parse_boot_argn("violin_qemu", &qemuArg, sizeof(qemuArg));
    gBt.isQemu = (qemuArg != 0u);

    uint32_t pcieArg = 1u;
    (void)PE_parse_boot_argn("xring-pcie", &pcieArg, sizeof(pcieArg));
    gBt.pcieExpected = (!gBt.isQemu && pcieArg != 0u);

    uint32_t disableArg = 0u;
    const bool hasDisableArg = (PE_parse_boot_argn("bt-disable", &disableArg, sizeof(disableArg)) != 0);

    uint32_t enableArg = 0u;
    const bool hasEnableArg = (PE_parse_boot_argn("violin_bt_enable", &enableArg, sizeof(enableArg)) != 0);

    const uint32_t resolvedEnable = xr_bt_resolve_boot_enable(
        gBt.isQemu, hasDisableArg, disableArg, hasEnableArg, enableArg);
    __atomic_store_n(&violin_knob_bt_enable, resolvedEnable, __ATOMIC_RELEASE);

    uint32_t baudArg = 0u;
    if (PE_parse_boot_argn("violin_bt_baud", &baudArg, sizeof(baudArg))) {
        __atomic_store_n(&violin_knob_bt_baud, baudArg ? 1u : 0u, __ATOMIC_RELEASE);
    }
    uint32_t rguKickArg = 1u;
    if (PE_parse_boot_argn("violin_bt_rgu_kick", &rguKickArg, sizeof(rguKickArg))) {
        __atomic_store_n(&violin_knob_bt_rgu_kick, rguKickArg ? 1u : 0u, __ATOMIC_RELEASE);
    }

    gBt.bootInitDone = true;
    kprintf("[XRING_BT] v2.7a boot_init qemu=%u enable=%u baud_sel=%u rgu_kick=%u pcie_exp=%u (silicon default=2 Skywalk; bt-disable=1 override)\n",
            gBt.isQemu ? 1u : 0u,
            __atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE),
            __atomic_load_n(&violin_knob_bt_baud, __ATOMIC_ACQUIRE),
            __atomic_load_n(&violin_knob_bt_rgu_kick, __ATOMIC_ACQUIRE),
            gBt.pcieExpected ? 1u : 0u);

    if (!gBt.isQemu && resolvedEnable != XR_BT_ENABLE_OFF) {
        (void)launchWorkerIfIdle();
    }
    return 0;
}

int xring_bt_apply_runtime_knob(void)
{
    if (!gBt.bootInitDone) {
        (void)xring_bt_boot_init();
    }
    return launchWorkerIfIdle();
}

static int isSkywalkActiveNow(void)
{
    if (gBt.isQemu || !gBt.ioServicePublished) {
        return 0;
    }
    if (__atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE) < XR_BT_ENABLE_SLICE2A_SKYWALK) {
        return 0;
    }
    return xring_bt_skywalk_is_started();
}

/*
 * Called ONLY for comm=="bluetoothd" from lock-free hvg_sysctl_bt.o:sysctl_vmm_present()
 * (kern_newsysctl.c drops sysctl_geometry_lock before CTLFLAG_LOCKED handler invocation).
 * If cold-boot MT6639 bring-up is actively finishing when launchd starts bluetoothd,
 * performs a bounded lock-free wait (<=15 s, aborts immediately on ready/error/bt.enable=0)
 * so bluetoothd attaches automatically on first boot without manual kill -9!
 */
int xring_bt_is_skywalk_active(void)
{
    if (isSkywalkActiveNow() != 0) {
        return 1;
    }
    if (gBt.isQemu ||
        __atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE) < XR_BT_ENABLE_SLICE2A_SKYWALK) {
        return 0;
    }
    uint32_t waitedMs = 0u;
    while (waitedMs < 15000u &&
           __atomic_load_n(&gBt.workerRunning, __ATOMIC_ACQUIRE) != 0u &&
           __atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE) >= XR_BT_ENABLE_SLICE2A_SKYWALK) {
        if (isSkywalkActiveNow() != 0) {
            break;
        }
        IOSleep(100u);
        waitedMs += 100u;
    }
    const int active = isSkywalkActiveNow();
    if (waitedMs > 0u && !gBt.bootWaitLogged) {
        gBt.bootWaitLogged = true;
        kprintf("[XRING_BT] v2.7a bluetoothd boot-wait synced in %u ms (active=%d stage=%s(%u))\n",
                waitedMs, active, stageName(gBt.tel.stage), gBt.tel.stage);
    }
    return active;
}

size_t xring_bt_format_diag(char *out, size_t cap)
{
    if (!out || cap == 0u) {
        return 0u;
    }
    const uint32_t en     = __atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE);
    const uint32_t stOk   = __atomic_load_n(&xring_bt_selftest_ok, __ATOMIC_ACQUIRE);
    const uint32_t busy   = __atomic_load_n(&gBt.workerRunning, __ATOMIC_ACQUIRE);
    const uint32_t pump   = __atomic_load_n(&gBt.pumpRunning, __ATOMIC_ACQUIRE);
    const uint32_t pstage = readPcie1Stage();
    const uint32_t vmmAct = isSkywalkActiveNow() ? 1u : 0u;

    uint32_t skStart = 0u, skUp = 0u, kctl = 0u, uuidSrv = 0u;
    uint32_t skTx = 0u, skRx = 0u, skAllocFail = 0u, skBufsz = 0u;
    xring_bt_skywalk_get_stats(&skStart, &skUp, &kctl, &uuidSrv,
                               &skTx, &skRx, &skAllocFail, &skBufsz);

    const auto &t = gBt.tel;
    /* Compact <450 B layout so vsh 512 B diag buffer NEVER truncates! */
    int n = snprintf(
        out, cap,
        "bt=v2.7a en=%u busy=%u pump=%u st=%u stage=%s(%u) err=%d baud=%u "
        "fw=%u/%u fem=%u mfr=0x%04x bd=%02x:%02x:%02x:%02x:%02x:%02x "
        "pcie=%u rst=%u rk=%u/%u/%u/%u/%u sk=%u/%u kctl=%u uuid=%u iosvc=%u vmm0=%u "
        "h4=%u/%u vsc=%u std=%u s1002=%u drop=%u/%u dyn=%u "
        "lb=%u/%uus/c%u lsr=0x%x/e%x msr=0x%x txrx=%u/%u "
        "rgu=(w%x,b%x->%x) bst=(b%x->%x) mt=(v%x,p%x->%x,b%x->%x)",
        en, busy, pump, stOk,
        stageName(t.stage), t.stage, t.last_error,
        t.active_baud,
        t.fw_sections_done, t.fw_payload_sent, t.connfem_sent,
        t.lmp_mfr,
        t.bd_addr[5], t.bd_addr[4], t.bd_addr[3],
        t.bd_addr[2], t.bd_addr[1], t.bd_addr[0],
        pstage, gBt.arb.bt_rst_phys ? 1u : 0u,
        static_cast<unsigned>(t.mt_rgu_kick_allowed),
        static_cast<unsigned>(t.mt_rgu_fastpath),
        static_cast<unsigned>(t.mt_rgu_kicked),
        static_cast<unsigned>(t.mt_rgu_pad_retry),
        static_cast<unsigned>(t.mt_rgu_woke_chip),
        skStart, skUp, kctl, uuidSrv, gBt.ioServicePublished ? 1u : 0u, vmmAct,
        gBt.bridge.tx_frames_to_chip, gBt.bridge.rx_frames_to_host,
        gBt.bridge.vsc_synthesized, gBt.bridge.std_synthesized,
        gBt.bridge.supp_cmds_patched,
        gBt.bridge.tx_ring.dropped_full, gBt.bridge.rx_ring.dropped_full,
        gBt.bridge.dyn_dl_events,
        static_cast<unsigned>(t.loopback_ok), t.lb_dt_us,
        static_cast<unsigned>(t.clk_calibrated),
        t.uart_lsr, t.lsr_err_or, t.uart_msr,
        t.tx_bytes, t.rx_bytes,
        t.mt_rgu_wf, t.mt_rgu_bt_pre, t.mt_rgu_bt_post,
        t.mt_bgf_pwr_st_pre, t.mt_bgf_pwr_st_post,
        t.mt_conn_ver, t.mt_pwr_pre, t.mt_pwr_post,
        t.mt_bgf_pre, t.mt_bgf_post);
    if (n < 0) {
        out[0] = '\0';
        return 0u;
    }
    return ((size_t)n >= cap) ? (cap - 1u) : (size_t)n;
}

int xring_connv3_bt_acquire_safe(void)
{
    if (!gBt.bootInitDone || gBt.isQemu || !ensureMmioMapped()) {
        return XR_CONNV3_ERR_GPIO_FAIL;
    }
    if (gBt.lock) lck_mtx_lock(gBt.lock);
    XrConnv3HwOps gops = { nullptr, hwGpioRead, hwGpioWrite, hwSleepMs };
    int rc = xr_connv3_bt_power_on(&gBt.arb, &gops, readPcie1Stage(), false);
    if (gBt.lock) lck_mtx_unlock(gBt.lock);
    return rc;
}

int xring_connv3_bt_release_safe(void)
{
    if (!gBt.bootInitDone || gBt.isQemu || !gBt.mmioMapped) {
        return XR_CONNV3_OK;
    }
    if (gBt.lock) lck_mtx_lock(gBt.lock);
    XrConnv3HwOps gops = { nullptr, hwGpioRead, hwGpioWrite, hwSleepMs };
    int rc = xr_connv3_bt_power_off(&gBt.arb, &gops, readPcie1Stage());
    if (gBt.lock) lck_mtx_unlock(gBt.lock);
    return rc;
}

void xring_connv3_wifi_notify_state(uint32_t active)
{
    if (gBt.lock) lck_mtx_lock(gBt.lock);
    if (active != 0u) {
        gBt.arb.active_radios |= XR_CONNV3_RADIO_WIFI;
        gBt.arb.wifi_owns_pmic = true;
    } else {
        gBt.arb.active_radios &= ~XR_CONNV3_RADIO_WIFI;
    }
    if (gBt.lock) lck_mtx_unlock(gBt.lock);
}

uint32_t xring_connv3_get_state(void)
{
    return (gBt.arb.active_radios & 0xFFu) |
           ((gBt.arb.bt_rst_high ? 1u : 0u) << 8u) |
           ((gBt.arb.wifi_owns_pmic ? 1u : 0u) << 9u);
}

} /* extern "C" */
