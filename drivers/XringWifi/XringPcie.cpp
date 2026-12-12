// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringPcie.cpp — XNU Kernel Driver for XRING O1 PCIe1 (Wi-Fi MT6639) RC +
 * Synopsys C20 PHY + HSS2 SMMU Bypass + Endpoint Enumeration (Phase 1).
 *
 * Security fences respected:
 *   - clk_pcie_pll enabled strictly via ARM FF-A v1.0 direct request to xsp1
 *     (FID 0xC3002802, SAFE_PLL_PCIE_PLL=0, VCO_RATE_2D4G=1).
 *   - Pinmux writes target only non-secure PERI_IOM (< 0x800) & HSS2_IOM (< 0x800).
 *   - GPIO bank 4 (0xEC128080: GPIO_113 WF_RST, GPIO_115 EP_PMIC_EN) and bank 7
 *     (0xEC128200: GPIO_223 PERST_N) are verified against DW APB GPIO VER_ID_CODE
 *     before any output write.
 *   - QEMU mode (violin_qemu=1) skips all hardware MMIO cleanly.
 */

#include "XringPcieCore.h"
#include "XringMt6639Core.h"
#include "XringMt6639Sta.h"
#include "XringFfaCore.h"
#include "XringPciePhyFirmware.h"
#include "nw_abi.h"
#include "nw_control_endpoint.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IORegistryEntry.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/libkern.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

extern "C" {
void kprintf(const char *fmt, ...);
void thread_yield_to_preemption(void);
int xring_pmic_enable_clk32k_o2(uint8_t *outBefore, uint8_t *outAfter);
int violin_wifi_fw_ready(void);
int violin_wifi_fw_read(const char *path, uint8_t **outBuf, size_t *outLen);
void violin_wifi_fw_free(uint8_t *buf, size_t len);
extern kmod_info_t g_kernel_kmod_info;
void native_wifi_net_static_init(void) __asm__("__GLOBAL__sub_I_XringWifiNet.cpp");
void sheng_wifi_net_start(const uint8_t mac[6]);

volatile uint32_t xring_pcie1_stats[4] = {0u, 0u, 0u, 0u};
struct nw_wifi_stats nw_wifi_stats = {};
volatile uint64_t nw_wifi_where[4] = {0ULL, 0ULL, 0ULL, 0ULL};
}

namespace {

constexpr uint64_t kGpioPagePa     = 0xEC128000ULL;
constexpr uint32_t kGpioBank4Off   = 0x0080u; /* GPIO_113..144 */
constexpr uint32_t kGpioBank7Off   = 0x0200u; /* GPIO_215..234 */
constexpr uint32_t kGpioRegDdr     = 0x04u;
constexpr uint32_t kGpioRegDr0     = 0x08u;
constexpr uint32_t kGpioRegExtA    = 0x50u;
constexpr uint32_t kGpioRegVer     = 0x6Cu;
constexpr uint32_t kGpioVer1       = 0x3231352Au;
constexpr uint32_t kGpioVer2       = 0x3231342Au;

constexpr uint32_t kWifiTxQueueCap = 1024u;
constexpr uint32_t kWifiTxBatchCap = 256u;
constexpr uint32_t kWifiRxFastCap  = 128u;
constexpr uint32_t kWifiRxBatchCap = 64u;
constexpr uint32_t kWifiMaxEthLen  = 1600u;

struct WifiTxSlot {
    void            *ctx;
    nw_packet_reader reader;     /* nullptr => ctx is IOMalloc'd flat buffer of size len */
    void           (*releaseFn)(void *);
    uint16_t         len;
};

struct WifiTxQueue {
    WifiTxSlot slots[kWifiTxQueueCap];
    uint32_t   head;
    uint32_t   tail;
    uint32_t   dropped;
};

struct WifiRxBatch {
    uint8_t  frames[kWifiRxBatchCap][2048];
    uint16_t lens[kWifiRxBatchCap];
    uint32_t count;
    bool     hasConnDone;
    int      connDoneResult;
    bool     hasLinkLost;
    int      linkLostReason;
};

struct XringPcieCtx {
    IOMemoryMap *maps[XR_PCIE_BLK_COUNT] = {};
    uintptr_t    bases[XR_PCIE_BLK_COUNT] = {};
    uint64_t     sizes[XR_PCIE_BLK_COUNT] = {};

    IOMemoryMap *gpioPageMap = nullptr;
    uintptr_t    gpioBank4 = 0u;
    uintptr_t    gpioBank7 = 0u;

    XringFfaClient ffa = {};
    XringPcieState state = {};
    uint32_t       attempt = 0u;
    bool           started = false;
    bool           done = false;

    /* MT6639 Phase 2A + 2B-1 + 2B-2A + 2B-2B + V68 Split-DMA High-Throughput Data Path */
    IOBufferMemoryDescriptor *wifiRingDesc = nullptr;
    uint8_t       *wifiRingVa = nullptr;
    uint64_t       wifiRingPa = 0ULL;
    int32_t        wifiRingAtuRc = -99;
    bool           wifiSplitDma = false;
    IOBufferMemoryDescriptor *wifiDmaDesc = nullptr;
    uint8_t       *wifiDmaVa = nullptr;
    uint64_t       wifiDmaPa = 0ULL;
    IOBufferMemoryDescriptor *wifiEmiDesc = nullptr;
    uint8_t       *wifiEmiVa = nullptr;
    uint64_t       wifiEmiPa = 0ULL;
    int32_t        wifiEmiAtuRc = -99;
    XringPcieBlock wifiBar0Blk = XR_PCIE_BLK_MEM32;
    uint32_t       wifiBar0Off = 0u;
    Mt6639State    wifiState = {};
    Mt6639StaState *wifiSta = nullptr;
    WifiTxQueue   *wifiTxQ = nullptr;
    int32_t        wifiAtuRc = -99;
    int32_t        wifiClk32kRc = -99;
    uint8_t        wifiClk32kBefore = 0u;
    uint8_t        wifiClk32kAfter = 0u;
    int32_t        wifiFwLoadRc = -99;
    int32_t        wifiStaActRc = -99;
    bool           wifiProbed = false;
    bool           wifiNetStarted = false;

    lck_grp_t     *wifiLckGrp = nullptr;
    lck_mtx_t     *wifiLock = nullptr;
    lck_mtx_t     *wifiTxLock = nullptr;
    IOLock        *wifiWakeLock = nullptr;
    uint32_t       wifiWakeEvent = 0u;
    volatile uint32_t wifiSleeping = 0u;
    volatile uint32_t wifiLinkUp = 0u;
    struct nw_wifi_events wifiEvents = {};
    bool           wifiHaveEvents = false;
    volatile uint32_t wifiWakeFlag = 0u;
    uint32_t       wifiTxKicks = 0u;
    uint32_t       wifiRxKicks = 0u;
    uint32_t       wifiRxFastEth = 0u;

    /* Pending requests queued by WifiNet/USB callers, serviced by worker loop */
    bool           reqScan = false;
    uint8_t        reqScanSsid[32] = {};
    uint8_t        reqScanSsidLen = 0u;
    uint32_t       reqScanFreqs[NW_WIFI_SCAN_FREQUENCIES_MAX] = {};
    uint32_t       reqScanFreqCount = 0u;
    bool           reqPowerChange = false;
    bool           reqPowerVal = true;
    bool           reqConnect = false;
    uint8_t        reqConnSsid[32] = {};
    uint8_t        reqConnSsidLen = 0u;
    uint8_t        reqConnBssid[6] = {};
    bool           reqConnHasBssid = false;
    char           reqConnPass[65] = {};
    uint8_t        reqConnPassLen = 0u;
    bool           reqDisconnect = false;
    uint8_t        wifiMac[6] = { 0x02u, 0x66u, 0x39u, 0x81u, 0x54u, 0x01u };
};

static XringPcieCtx gPcie;

void wifiBatchOnEthRx(void *ctx, const uint8_t *eth, uint32_t len)
{
    auto *b = static_cast<WifiRxBatch *>(ctx);
    if (!b || !eth || len < 14u || len > 2048u || b->count >= kWifiRxBatchCap) return;
    memcpy(b->frames[b->count], eth, len);
    b->lens[b->count] = static_cast<uint16_t>(len);
    b->count++;
}

void wifiBatchOnConnDone(void *ctx, int result)
{
    auto *b = static_cast<WifiRxBatch *>(ctx);
    if (!b) return;
    b->hasConnDone = true;
    b->connDoneResult = result;
}

void wifiBatchOnLinkLost(void *ctx, int reason)
{
    auto *b = static_cast<WifiRxBatch *>(ctx);
    if (!b) return;
    b->hasLinkLost = true;
    b->linkLostReason = reason;
}

const char *wifiConnStateName(Mt6639ConnState st)
{
    switch (st) {
    case MT6639_CONN_IDLE:            return "IDLE";
    case MT6639_CONN_SCANNING_TARGET: return "SCAN_TGT";
    case MT6639_CONN_WAIT_CH_GRANT:   return "CH_GRANT";
    case MT6639_CONN_AUTH_SENT:       return "AUTH";
    case MT6639_CONN_SAE_COMMIT:      return "SAE_COMMIT";
    case MT6639_CONN_SAE_CONFIRM:     return "SAE_CONFIRM";
    case MT6639_CONN_ASSOC_SENT:      return "ASSOC";
    case MT6639_CONN_EAPOL_M1:        return "EAPOL_M1";
    case MT6639_CONN_EAPOL_M3:        return "EAPOL_M3";
    case MT6639_CONN_UP:              return "UP";
    default:                          return "?";
    }
}

uint64_t wifiNowUs()
{
    uint64_t cnt = 0ULL, frq = 0ULL;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(cnt));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
    if (frq == 0ULL) frq = 38400000ULL;
    return (cnt / frq) * 1000000ULL + ((cnt % frq) * 1000000ULL) / frq;
}

uint64_t wifiNowMs()
{
    return wifiNowUs() / 1000ULL;
}

void wifiDeriveAndPublishMac(const Mt6639State &ws, uint8_t outMac[6])
{
    if (ws.mac_valid) {
        memcpy(outMac, ws.mac_addr, 6u);
    } else {
        /* Match UniXNU WifiProbe.cpp: deterministic locally-administered unicast MAC from /chosen/unique-chip-id */
        uint64_t seed = 0x<device-serial>ULL;
        if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
            OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
            if (id && id->getLength() >= sizeof(seed)) {
                memcpy(&seed, id->getBytesNoCopy(), sizeof(seed));
            }
            chosen->release();
        }
        uint64_t h = 0xcbf29ce484222325ULL;
        for (unsigned i = 0u; i < 8u; ++i) {
            h = (h ^ ((seed >> (8u * i)) & 0xFFu)) * 0x100000001b3ULL;
        }
        for (unsigned i = 0u; i < 6u; ++i) {
            outMac[i] = static_cast<uint8_t>(h >> (8u * i));
        }
        outMac[0] = static_cast<uint8_t>((outMac[0] & 0xFEu) | 0x02u);
    }

    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        if (!chosen->getProperty("mac-address-wifi0")) {
            chosen->setProperty("mac-address-wifi0", outMac, 6u);
        }
        chosen->release();
    }
    if (IORegistryEntry *wlan = IORegistryEntry::fromPath("/arm-io/wlan", gIODTPlane)) {
        if (!wlan->getProperty("local-mac-address")) {
            wlan->setProperty("local-mac-address", outMac, 6u);
        }
        wlan->release();
    }
}

void wifiStartNetInterface(const uint8_t mac[6])
{
    if (gPcie.wifiNetStarted) return;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        kprintf("[XRING_MT6639] FAIL: OSMetaClass::preModLoad failed for XringWifiNet\n");
        return;
    }
    native_wifi_net_static_init();
    const OSReturn r = OSMetaClass::postModLoad(handle);
    if (r != kOSReturnSuccess) {
        kprintf("[XRING_MT6639] FAIL: OSMetaClass::postModLoad failed (%d)\n", static_cast<int>(r));
        return;
    }
    gPcie.wifiNetStarted = true;
    sheng_wifi_net_start(mac);
}

static void wifiLogDma(const Mt6639Ops &ops, const Mt6639State &hw,
                       const char *phase, unsigned sequence)
{
    const uint32_t rx6 = MT6639_WFDMA0_RX_RING6_CTRL0;
    const uint32_t tx15 = MT6639_WFDMA0_TX_RING15_CTRL0;
    const uint32_t rx6_cidx = mt6639_reg_rd32(&ops, rx6 + 0x8u);
    const uint32_t rx6_didx = mt6639_reg_rd32(&ops, rx6 + 0xCu);
    const uint32_t tx15_cidx = mt6639_reg_rd32(&ops, tx15 + 0x8u);
    const uint32_t tx15_didx = mt6639_reg_rd32(&ops, tx15 + 0xCu);
    const uint32_t config = mt6639_reg_rd32(&ops, MT6639_WFDMA0_GLO_CFG);
    const uint32_t interrupts = mt6639_reg_rd32(&ops, MT6639_WFDMA0_HOST_INT_STA);
    kprintf("[XRING_MT6639] WFDMA phase=%s seq=%u rx6=%u/%u next=%u desc=0x%08x pkts=%u tx15=%u/%u glo=0x%08x int=0x%08x\n",
            phase, sequence, rx6_cidx, rx6_didx, hw.rx6_next, hw.rx6_desc_ctrl,
            hw.rx6_pkts, tx15_cidx, tx15_didx, config, interrupts);
}

static void wifiEmiCacheFlush(uint8_t *base, uint32_t off, uint32_t len)
{
    if (!base || off >= MT6639_EMI_BYTES || len == 0u) return;
    if (len > MT6639_EMI_BYTES - off) len = MT6639_EMI_BYTES - off;
    uintptr_t start = reinterpret_cast<uintptr_t>(base + off) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = reinterpret_cast<uintptr_t>(base + off + len);
    __asm__ volatile("dsb ish" ::: "memory");
    for (uintptr_t addr = start; addr < end; addr += 64u) {
        __asm__ volatile("dc civac, %0" :: "r"(addr) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void wifiLogEmiCalCheck(const Mt6639State &ws)
{
    if (!gPcie.wifiEmiVa) return;
    uint32_t checkLen = (ws.phy_cal_emi_len >= 16u && ws.phy_cal_emi_len <= 0x8000u)
                        ? ws.phy_cal_emi_len : 256u;
    wifiEmiCacheFlush(gPcie.wifiEmiVa, MT6639_EMI_CAL_OFFSET, checkLen);
    const uint8_t *p = gPcie.wifiEmiVa + MT6639_EMI_CAL_OFFSET;
    uint32_t nz = 0u;
    for (uint32_t i = 0u; i + 4u <= checkLen; i += 4u) {
        if (mt6639_le32(p + i) != 0u) nz++;
    }
    kprintf("[XRING_MT6639] emi_cal off=0x%x chk=%u nz_words=%u w[0..3]=%08x %08x %08x %08x\n",
            MT6639_EMI_CAL_OFFSET, checkLen, nz,
            mt6639_le32(p + 0u), mt6639_le32(p + 4u),
            mt6639_le32(p + 8u), mt6639_le32(p + 12u));
}

static void wifiLogMcuAndEmiDiag(const Mt6639Ops &mops, const char *phase)
{
    Mt6639McuPcSample s[3] = {};
    for (uint32_t i = 0u; i < 3u; ++i) {
        (void)mt6639_read_mcu_pc_sample(&mops, &s[i]);
        if (i < 2u && mops.delay_us) mops.delay_us(mops.ctx, 500u);
    }
    kprintf("[XRING_MT6639] MCU_PC phase=%s pc=(0x%08x,0x%08x,0x%08x) lp=(0x%08x,0x%08x,0x%08x)\n",
            phase, s[0].pc, s[1].pc, s[2].pc, s[0].lp, s[1].lp, s[2].lp);

    if (!gPcie.wifiEmiVa) return;
    /* Invalidate common header + typical WF_WM/WF_MCU sub-headers before parsing */
    wifiEmiCacheFlush(gPcie.wifiEmiVa, MT6639_EMI_FW_LOG_BASE, 128u);
    wifiEmiCacheFlush(gPcie.wifiEmiVa, MT6639_EMI_FW_LOG_BASE + 0x18000u, 64u);
    Mt6639EmiFwLogInfo info = {};
    if (mt6639_parse_emi_fw_log(gPcie.wifiEmiVa, MT6639_EMI_BYTES, &info)) {
        if (info.wifi.valid) {
            wifiEmiCacheFlush(gPcie.wifiEmiVa, info.wifi.hdr_off, 32u);
            if (info.wifi.buf_off < MT6639_EMI_BYTES) {
                wifiEmiCacheFlush(gPcie.wifiEmiVa, info.wifi.buf_off, info.wifi.length);
            }
        }
        if (info.mcu.valid) {
            wifiEmiCacheFlush(gPcie.wifiEmiVa, info.mcu.hdr_off, 32u);
            if (info.mcu.buf_off < MT6639_EMI_BYTES) {
                wifiEmiCacheFlush(gPcie.wifiEmiVa, info.mcu.buf_off, info.mcu.length);
            }
        }
        (void)mt6639_parse_emi_fw_log(gPcie.wifiEmiVa, MT6639_EMI_BYTES, &info);
    }
    kprintf("[XRING_MT6639] EMI_FWLOG phase=%s magic=%u wifi=(v=%u,off=0x%x,len=0x%x,rp=0x%x,wp=0x%x,iwp=0x%x) mcu=(v=%u,off=0x%x,len=0x%x,rp=0x%x,wp=0x%x,iwp=0x%x)\n",
            phase, info.magic_ok ? 1u : 0u,
            info.wifi.valid ? 1u : 0u, info.wifi.hdr_off, info.wifi.length,
            info.wifi.rp, info.wifi.wp, info.wifi.iwp,
            info.mcu.valid ? 1u : 0u, info.mcu.hdr_off, info.mcu.length,
            info.mcu.rp, info.mcu.wp, info.mcu.iwp);
    char tail[161];
    if (info.wifi.valid && mt6639_extract_emi_fw_log_tail(gPcie.wifiEmiVa, MT6639_EMI_BYTES, &info.wifi, tail, sizeof(tail)) > 0u) {
        kprintf("[XRING_MT6639] EMI_WM_TAIL phase=%s \"%s\"\n", phase, tail);
    }
    if (info.mcu.valid && mt6639_extract_emi_fw_log_tail(gPcie.wifiEmiVa, MT6639_EMI_BYTES, &info.mcu, tail, sizeof(tail)) > 0u) {
        kprintf("[XRING_MT6639] EMI_MCU_TAIL phase=%s \"%s\"\n", phase, tail);
    }
}

static void wifiLogAuthMib(const Mt6639Ops *ops, const char *phase, uint8_t hwBand,
                           uint8_t token, unsigned pid)
{
    if (hwBand > 1u) return;
    /* mt6639.c static PCIe BAR map, bn[01]_wf_mib_top.h. The per-BSSID
     * samples are for own MAC index 0, as programmed in the auth TXD. */
    const uint32_t base = hwBand == 0u ? 0x24800u : 0xa4800u;
    const uint32_t control = ops->bar0_read32(ops->ctx, base);
    const uint32_t memoryControl = ops->bar0_read32(ops->ctx, base + 0x0f0u);
    if (control == UINT32_MAX || memoryControl == UINT32_MAX) {
        kprintf("[XRING_MT6639] AUTH_MIB phase=%s token=%u hw=%u pid=%u unavailable\n",
                phase, token, hwBand, pid);
        return;
    }
    const uint32_t ackFail = ops->bar0_read32(ops->ctx, base + 0x5f0u);
    const uint32_t rtsDrop = ops->bar0_read32(ops->ctx, base + 0x6ccu);
    const uint32_t rtsTx = ops->bar0_read32(ops->ctx, base + 0x73cu);
    const uint32_t rtsRetry = ops->bar0_read32(ops->ctx, base + 0x74cu);
    kprintf("[XRING_MT6639] AUTH_MIB phase=%s token=%u hw=%u pid=%u m0scr0=0x%08x mmcr=0x%08x ack_fail=%u rts_drop=%u rts_tx=%u rts_retry=%u\n",
            phase, token, hwBand, pid, control, memoryControl, ackFail, rtsDrop, rtsTx, rtsRetry);
}

static void wifiLogBeforeAuth(const Mt6639Ops *ops, uint8_t hwBand, uint8_t token)
{
    wifiLogAuthMib(ops, "before", hwBand, token, 0u);
}

static void wifiLogAuthPeer(const Mt6639Ops *ops, const Mt6639StaState &sta)
{
    /* MT6639 static PCIe map for WF_WTBLON. Like halWtblReadRaw, select the
     * group in the read window, then restore the original selector. */
    const uint32_t index = MT6639_STA_AP_WLAN_IDX;
    const uint32_t selectorRegister = 0x34370u;
    const uint32_t groupMask = 0x1fu;
    const uint32_t savedSelector = ops->bar0_read32(ops->ctx, selectorRegister);
    const uint32_t selectedGroup = (savedSelector & ~groupMask) | (index >> 7u);
    uint32_t dw0 = UINT32_MAX, dw1 = UINT32_MAX, dw5 = UINT32_MAX, dw18 = UINT32_MAX;
    bool restored = false;
    if (savedSelector != UINT32_MAX) {
        if (selectedGroup != savedSelector) {
            ops->bar0_write32(ops->ctx, selectorRegister, selectedGroup);
        }
        if (ops->bar0_read32(ops->ctx, selectorRegister) == selectedGroup) {
            const uint32_t base = 0x38000u | ((index & 0x7fu) << 8u);
            dw0 = ops->bar0_read32(ops->ctx, base);
            dw1 = ops->bar0_read32(ops->ctx, base + 4u);
            dw5 = ops->bar0_read32(ops->ctx, base + 20u);
            dw18 = ops->bar0_read32(ops->ctx, base + 72u);
            if (ops->bar0_read32(ops->ctx, selectorRegister) == selectedGroup) {
                if (selectedGroup != savedSelector) {
                    ops->bar0_write32(ops->ctx, selectorRegister, savedSelector);
                }
                restored = ops->bar0_read32(ops->ctx, selectorRegister) == savedSelector;
            }
        }
    }
    if (!restored || dw0 == UINT32_MAX || dw1 == UINT32_MAX ||
        dw5 == UINT32_MAX || dw18 == UINT32_MAX) {
        kprintf("[XRING_MT6639] AUTH_PEER token=%u pid=%u widx=%u selector=0x%08x unavailable restored=%u\n",
                sta.last_cnm_token, sta.last_tx_done_pid, index, savedSelector, restored);
        return;
    }
    const uint8_t *peer = sta.conn_bssid;
    const bool match = (dw0 & 0xffffu) == mt6639_le16(peer + 4u) &&
                       dw1 == mt6639_le32(peer);
    kprintf("[XRING_MT6639] AUTH_PEER token=%u pid=%u widx=%u selector=0x%08x match=%u dw0=0x%08x dw1=0x%08x dw5=0x%08x dw18=0x%08x muar=%u band=%u rts=%u restored=1\n",
            sta.last_cnm_token, sta.last_tx_done_pid, index, savedSelector,
            match, dw0, dw1, dw5, dw18, (dw0 >> 16u) & 0x3fu,
            (dw0 >> 26u) & 3u, (dw5 >> 5u) & 1u);
}

static void wifiLogLinkDiag(const Mt6639Ops *ops, const Mt6639State &hw, const Mt6639StaState &sta)
{
    const uint32_t tx0_c = mt6639_reg_rd32(ops, MT6639_WFDMA0_TX_RING0_CTRL0 + 0x8u);
    const uint32_t tx0_d = mt6639_reg_rd32(ops, MT6639_WFDMA0_TX_RING0_CTRL0 + 0xCu);
    const uint32_t rx4_c = mt6639_reg_rd32(ops, MT6639_WFDMA0_RX_RING4_CTRL0 + 0x8u);
    const uint32_t rx4_d = mt6639_reg_rd32(ops, MT6639_WFDMA0_RX_RING4_CTRL0 + 0xCu);
    const uint32_t rx6_c = mt6639_reg_rd32(ops, MT6639_WFDMA0_RX_RING6_CTRL0 + 0x8u);
    const uint32_t rx6_d = mt6639_reg_rd32(ops, MT6639_WFDMA0_RX_RING6_CTRL0 + 0xCu);
    const uint32_t rx7_c = mt6639_reg_rd32(ops, MT6639_WFDMA0_RX_RING7_CTRL0 + 0x8u);
    const uint32_t rx7_d = mt6639_reg_rd32(ops, MT6639_WFDMA0_RX_RING7_CTRL0 + 0xCu);

    uint32_t ackFail = 0u, rtsDrop = 0u, rtsTx = 0u, rtsRetry = 0u;
    if (sta.conn_hw_band <= 1u) {
        const uint32_t mbase = (sta.conn_hw_band == 0u) ? 0x24800u : 0xa4800u;
        ackFail  = ops->bar0_read32(ops->ctx, mbase + 0x5f0u);
        rtsDrop  = ops->bar0_read32(ops->ctx, mbase + 0x6ccu);
        rtsTx    = ops->bar0_read32(ops->ctx, mbase + 0x73cu);
        rtsRetry = ops->bar0_read32(ops->ctx, mbase + 0x74cu);
    }

    const uint32_t lp = mt6639_reg_rd32(ops, MT6639_CONN_HOST_CSR_WF_BN0_LPCTL);
    uint32_t dw5 = 0u, dw7 = 0u, dw9 = 0u, dw10 = 0u, dw14 = 0u, dw16 = 0u;
    const uint32_t index = MT6639_STA_AP_WLAN_IDX;
    const uint32_t selReg = 0x34370u;
    const uint32_t savedSel = ops->bar0_read32(ops->ctx, selReg);
    const uint32_t grpSel = (savedSel & ~0x1fu) | (index >> 7u);
    if (savedSel != UINT32_MAX) {
        if (grpSel != savedSel) ops->bar0_write32(ops->ctx, selReg, grpSel);
        if (ops->bar0_read32(ops->ctx, selReg) == grpSel) {
            const uint32_t base = 0x38000u | ((index & 0x7fu) << 8u);
            dw5  = ops->bar0_read32(ops->ctx, base + 20u);
            dw7  = ops->bar0_read32(ops->ctx, base + 28u);
            dw9  = ops->bar0_read32(ops->ctx, base + 36u);
            dw10 = ops->bar0_read32(ops->ctx, base + 40u);
            dw14 = ops->bar0_read32(ops->ctx, base + 56u);
            dw16 = ops->bar0_read32(ops->ctx, base + 64u);
            if (grpSel != savedSel) ops->bar0_write32(ops->ctx, selReg, savedSel);
        }
    }

    kprintf("[XRING_MT6639] LINK_DIAG tx0=%u/%u(sw=%u/%u) rx4=%u/%u rx6=%u/%u(hwr=%u,ba=%u) rx7=%u/%u(%u) mib=(af=%u,rd=%u,rt=%u,rr=%u) sel=0x%x lp=0x%x wtbl=(psm=%u,sk=%u,ba0=%u,fcap=%u,r1=0x%04x,r2=0x%04x,r1cnt=%u/%u,bwcnt=%u/%u)\n",
            tx0_c, tx0_d, hw.tx0_cidx, hw.tx0_tail,
            rx4_c, rx4_d, rx6_c, rx6_d, sta.rx6_hw_report_evts, sta.rx6_ba_offload_evts,
            rx7_c, rx7_d, hw.rx7_pkts,
            ackFail, rtsDrop, rtsTx, rtsRetry,
            savedSel, lp,
            (dw5 >> 30u) & 1u, (dw5 >> 31u) & 1u,
            dw7 & 0xfu, (dw9 >> 20u) & 0x7u,
            dw10 & 0x7fffu, (dw10 >> 16u) & 0x7fffu,
            dw14 & 0xffffu, (dw14 >> 16u) & 0xffffu,
            dw16 & 0xffffu, (dw16 >> 16u) & 0xffffu);
}

static void wifiQueryAuthCnm(const Mt6639Ops *ops, uint8_t *arena, Mt6639State *hw, Mt6639StaState *sta)
{
    sta->auth_cnm = {};
    uint8_t cmd[56];
    const uint8_t seq = mt6639_next_seq(hw);
    const uint32_t len = mt6639_build_uni_cnm_get_info(cmd, sizeof(cmd), seq);
    const Mt6639Status rc = mt6639_tx15_submit_wait(ops, arena, MT6639_DMA_PCI_BASE, hw, cmd, len, 500u);
    if (rc == MT6639_OK) sta->auth_cnm.seq = seq;
    kprintf("[XRING_MT6639] AUTH_CNM_QUERY token=%u seq=%u rc=%d\n", sta->conn_cnm_token, seq, rc);
}

static void wifiLogAuthCnm(const Mt6639StaState &sta)
{
    const Mt6639CnmAuthInfo &info = sta.auth_cnm;
    const uint8_t *s = info.station;
    kprintf("[XRING_MT6639] AUTH_CNM_BSS token=%u seq=%u present=%u in_use=%u active=%u state=%u ch=%u hw=%u omac=%u omac_hw=%u tx_nss=%u rx_nss=%u\n",
            sta.conn_cnm_token, info.seq, info.station_reported, s[1], s[2], s[3], s[4], s[5], s[6], s[7], s[8], s[9]);
    for (unsigned i = 0; i < sizeof(info.bands) / sizeof(info.bands[0]); ++i) {
        const Mt6639CnmAuthBand &band = info.bands[i];
        if (!band.reported) continue;
        kprintf("[XRING_MT6639] AUTH_CNM_CHANNEL token=%u seq=%u hw=%u dbdc=%u timeline=%u channels=%u first_ch=%u station_ch=%u station_width=%u station_center1=%u\n",
                sta.conn_cnm_token, info.seq, i, band.dbdc_enabled, band.timeline_enabled, band.channel_count,
                band.first_channel, band.station_channel, band.station_width, band.station_center1);
    }
}

static void wifiQueryAuthTxPower(const Mt6639Ops *ops, uint8_t *arena, Mt6639State *hw, Mt6639StaState *sta)
{
    sta->auth_tx_power = {};
    uint8_t cmd[60];
    const uint8_t seq = mt6639_next_seq(hw);
    const uint32_t len = mt6639_build_uni_tx_power_query(cmd, sizeof(cmd), seq, sta->conn_hw_band);
    const Mt6639Status rc = mt6639_tx15_submit_wait(ops, arena, MT6639_DMA_PCI_BASE, hw, cmd, len, 500u);
    if (rc == MT6639_OK) sta->auth_tx_power.seq = seq;
    kprintf("[XRING_MT6639] AUTH_TX_POWER_QUERY token=%u seq=%u hw=%u rc=%d\n",
            sta->conn_cnm_token, seq, sta->conn_hw_band, rc);
}

static void wifiLogAuthTxPower(const Mt6639StaState &sta)
{
    const Mt6639AuthTxPower &info = sta.auth_tx_power;
    kprintf("[XRING_MT6639] AUTH_TX_POWER token=%u seq=%u hw=%u channel_band=%u format=%u cck_1m=%d ofdm_6m=%d\n",
            sta.conn_cnm_token, info.seq, sta.conn_hw_band, info.channel_band, info.format,
            info.cck_1m, info.ofdm_6m);
}

void wifiLogScanSummary(const Mt6639StaState &sta, const Mt6639State &hw)
{
    kprintf("[XRING_MT6639] scan_done #%u seq=%u ch=%u fw_bcn=%u bss=%u rx4=%u rx5=%u rx6=%u bcn=%u prb=%u fcs=%u non2=%u(w0=0x%08x)\n",
            sta.scans_done, static_cast<unsigned>(sta.last_scan_done_seq),
            static_cast<unsigned>(sta.last_scan_done_chans), sta.last_scan_done_bcns,
            sta.bss_count, hw.rx4_pkts, hw.rx5_pkts, hw.rx6_pkts,
            sta.rx_frames_beacons, sta.rx_frames_probes, sta.rx_frames_fcs_err,
            sta.rx_frames_non_normal, sta.last_non_normal_w0);
    uint32_t show = (sta.bss_count < 8u) ? sta.bss_count : 8u;
    for (uint32_t i = 0u; i < show; ++i) {
        const auto &e = sta.bss[i];
        char ssidStr[36];
        uint32_t n = (e.ssid_len < 32u) ? e.ssid_len : 32u;
        for (uint32_t k = 0u; k < n; ++k) {
            uint8_t c = e.ssid[k];
            ssidStr[k] = (c >= 0x20u && c <= 0x7Eu) ? static_cast<char>(c) : '?';
        }
        ssidStr[n] = '\0';
        const char *sec = (e.sec_flags & MT6639_SEC_WPA3) ? "WPA3" :
                          (e.sec_flags & MT6639_SEC_WPA2) ? "WPA2" :
                          (e.sec_flags & MT6639_SEC_WPA)  ? "WPA"  :
                          (e.sec_flags & MT6639_SEC_PRIVACY) ? "WEP" : "OPEN";
        kprintf("[XRING_MT6639]   AP[%u] %02x:%02x:%02x:%02x:%02x:%02x ch=%u(%uMHz) %ddBm %-4s \"%s\" (ie=%uB)\n",
                i, e.bssid[0], e.bssid[1], e.bssid[2], e.bssid[3], e.bssid[4], e.bssid[5],
                static_cast<unsigned>(e.channel), e.freq_mhz,
                static_cast<int>(e.signal_dbm), sec,
                n > 0u ? ssidStr : "<hidden>", static_cast<unsigned>(e.ie_len));
    }
}

inline uint32_t mmioRd32(uintptr_t addr)
{
    uint32_t v = *reinterpret_cast<volatile uint32_t *>(addr);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

inline void mmioWr32(uintptr_t addr, uint32_t v)
{
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(addr) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

void xnuSmcCall(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                uint64_t out[8], void *)
{
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    register uint64_t x4 __asm__("x4") = a4;
    register uint64_t x5 __asm__("x5") = a5;
    register uint64_t x6 __asm__("x6") = a6;
    register uint64_t x7 __asm__("x7") = a7;
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
                       "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                     :
                     : "memory");
    out[0] = x0; out[1] = x1; out[2] = x2; out[3] = x3;
    out[4] = x4; out[5] = x5; out[6] = x6; out[7] = x7;
}

bool mapWindow(XringPcieBlock blk, uint64_t pa, uint64_t sz)
{
    IODeviceMemory *mem = IODeviceMemory::withRange(pa, sz);
    if (!mem) return false;
    IOMemoryMap *map = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    if (!map || !map->getVirtualAddress() || map->getLength() < sz) {
        OSSafeReleaseNULL(map);
        return false;
    }
    gPcie.maps[blk] = map;
    gPcie.bases[blk] = static_cast<uintptr_t>(map->getVirtualAddress());
    gPcie.sizes[blk] = sz;
    return true;
}

bool mapAllWindows()
{
    struct WinSpec { XringPcieBlock blk; uint64_t pa; uint64_t sz; };
    static const WinSpec kWins[] = {
        { XR_PCIE_BLK_PERI_CRG,  XR_PERI_CRG_PA,         XR_PERI_CRG_SIZE },
        { XR_PCIE_BLK_PERI_IOM,  XR_PERI_IOM_PA,         XR_PERI_IOM_SIZE },
        { XR_PCIE_BLK_HSS2_IOM,  XR_HSS2_IOM_PA,         XR_HSS2_IOM_SIZE },
        { XR_PCIE_BLK_HSS2_CRG,  XR_HSS2_CRG_PA,         XR_HSS2_CRG_SIZE },
        { XR_PCIE_BLK_HSS2_TOP,  XR_HSS2_TOP_PA,         XR_HSS2_TOP_SIZE },
        { XR_PCIE_BLK_PCTRL,     XR_PCTRL_PA,            XR_PCTRL_SIZE },
        { XR_PCIE_BLK_PHY,       XR_PCIE1_PHY_PA,        XR_PCIE1_PHY_SIZE },
        { XR_PCIE_BLK_PHY_APB0,  XR_PCIE1_PHY_APB0_PA,   XR_PCIE1_PHY_APB0_SIZE },
        { XR_PCIE_BLK_CTRL,      XR_PCIE1_CTRL_PA,       XR_PCIE1_CTRL_SIZE },
        { XR_PCIE_BLK_DBI,       XR_PCIE1_DBI_PA,        XR_PCIE1_DBI_SIZE },
        { XR_PCIE_BLK_ATU,       XR_PCIE1_ATU_PA,        XR_PCIE1_ATU_SIZE },
        { XR_PCIE_BLK_CFG,       XR_PCIE1_CFG_PA,        XR_PCIE1_CFG_SIZE },
        { XR_PCIE_BLK_MEM32,     XR_PCIE1_MEM32_PA,      0x00400000ULL }, /* first 4 MiB for BAR probe */
        { XR_PCIE_BLK_PREF,      XR_PCIE1_PREF_MEM_PA,   0x00400000ULL }, /* first 4 MiB for BAR probe */
    };
    for (size_t i = 0u; i < sizeof(kWins) / sizeof(kWins[0]); ++i) {
        if (!mapWindow(kWins[i].blk, kWins[i].pa, kWins[i].sz)) {
            kprintf("[XRING_PCIE1] FAIL: map blk=%u pa=0x%llx sz=0x%llx failed\n",
                    static_cast<unsigned>(kWins[i].blk),
                    static_cast<unsigned long long>(kWins[i].pa),
                    static_cast<unsigned long long>(kWins[i].sz));
            return false;
        }
    }

    IODeviceMemory *gmem = IODeviceMemory::withRange(kGpioPagePa, 0x1000ULL);
    if (!gmem) return false;
    gPcie.gpioPageMap = gmem->map(kIOMapAnywhere | kIOMapInhibitCache);
    gmem->release();
    if (!gPcie.gpioPageMap || !gPcie.gpioPageMap->getVirtualAddress()) {
        OSSafeReleaseNULL(gPcie.gpioPageMap);
        return false;
    }
    uintptr_t gbase = static_cast<uintptr_t>(gPcie.gpioPageMap->getVirtualAddress());
    gPcie.gpioBank4 = gbase + kGpioBank4Off;
    gPcie.gpioBank7 = gbase + kGpioBank7Off;
    uint32_t v4 = mmioRd32(gPcie.gpioBank4 + kGpioRegVer);
    uint32_t v7 = mmioRd32(gPcie.gpioBank7 + kGpioRegVer);
    if ((v4 != kGpioVer1 && v4 != kGpioVer2) || (v7 != kGpioVer1 && v7 != kGpioVer2)) {
        kprintf("[XRING_PCIE1] FAIL: unexpected GPIO ver bank4=0x%08x bank7=0x%08x\n", v4, v7);
        return false;
    }
    kprintf("[XRING_PCIE1] MMIO mapped (14 blocks + GPIO b4=0x%08x b7=0x%08x)\n", v4, v7);
    return true;
}

uint32_t cbRd32(void *ctx, XringPcieBlock blk, uint32_t off)
{
    auto *p = static_cast<XringPcieCtx *>(ctx);
    if (blk >= XR_PCIE_BLK_COUNT || p->bases[blk] == 0u || (static_cast<uint64_t>(off) + 4u) > p->sizes[blk]) {
        return 0u;
    }
    return mmioRd32(p->bases[blk] + off);
}

void cbWr32(void *ctx, XringPcieBlock blk, uint32_t off, uint32_t val)
{
    auto *p = static_cast<XringPcieCtx *>(ctx);
    if (blk >= XR_PCIE_BLK_COUNT || p->bases[blk] == 0u || (static_cast<uint64_t>(off) + 4u) > p->sizes[blk]) {
        return;
    }
    mmioWr32(p->bases[blk] + off, val);
}

void cbDelayUs(void *, uint32_t us)
{
    if (us >= 2000u) {
        IOSleep(us / 1000u);
        uint32_t rem = us % 1000u;
        if (rem > 0u) IODelay(rem);
    } else if (us > 0u) {
        IODelay(us);
    }
}

bool gpioResolve(XringPcieCtx *p, XringPcieGpioId pin, uintptr_t *outBank, uint32_t *outBit)
{
    switch (pin) {
    case XR_PCIE_GPIO_WF_RST:     *outBank = p->gpioBank4; *outBit = 0u; return *outBank != 0u;
    case XR_PCIE_GPIO_EP_PMIC_EN: *outBank = p->gpioBank4; *outBit = 2u; return *outBank != 0u;
    case XR_PCIE_GPIO_PERST_N:    *outBank = p->gpioBank7; *outBit = 8u; return *outBank != 0u;
    default: return false;
    }
}

bool cbGpioSet(void *ctx, XringPcieGpioId pin, bool high)
{
    auto *p = static_cast<XringPcieCtx *>(ctx);
    uintptr_t bank = 0u;
    uint32_t bit = 0u;
    if (!gpioResolve(p, pin, &bank, &bit)) return false;
    /* All three pins have bit < 16 -> DR0 hiword-masked write */
    uint32_t drVal = (1u << (bit + 16u)) | (high ? (1u << bit) : 0u);
    mmioWr32(bank + kGpioRegDr0, drVal);
    uint32_t ddr = mmioRd32(bank + kGpioRegDdr);
    mmioWr32(bank + kGpioRegDdr, ddr | (1u << bit));
    return true;
}

bool cbGpioGet(void *ctx, XringPcieGpioId pin, uint32_t *outVal)
{
    auto *p = static_cast<XringPcieCtx *>(ctx);
    uintptr_t bank = 0u;
    uint32_t bit = 0u;
    if (!outVal || !gpioResolve(p, pin, &bank, &bit)) return false;
    *outVal = (mmioRd32(bank + kGpioRegExtA) >> bit) & 1u;
    return true;
}

int cbFfaEnablePciePll(void *ctx, uint64_t vcoRate)
{
    auto *p = static_cast<XringPcieCtx *>(ctx);
    if (!p->ffa.initialized) {
        int irc = xring_ffa_init(&p->ffa, xnuSmcCall, nullptr);
        kprintf("[XRING_PCIE1] ffa_init rc=%d ver=0x%x sender=0x%x dest=0x%x\n",
                irc, p->ffa.version, p->ffa.sender_id, p->ffa.dest_id);
        if (irc != 0) return irc;
    }
    XringFfaMsg msg = {};
    msg.fid   = XR_FFA_FID_CLK_PLL;
    msg.data0 = XR_SAFE_PLL_PCIE_PLL;
    msg.data1 = XR_FFA_CLK_OPS_WRITE;
    msg.data2 = XR_FFA_PLL_ENABLE;
    msg.data3 = vcoRate;
    int rc = xring_ffa_direct_req(&p->ffa, &msg);
    kprintf("[XRING_PCIE1] ffa_pcie_pll(vco=%llu) rc=%d out0=0x%llx mret=0x%llx lock=0x%x\n",
            static_cast<unsigned long long>(vcoRate), rc,
            static_cast<unsigned long long>(p->ffa.last_out0),
            static_cast<unsigned long long>(msg.ret),
            cbRd32(p, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_PCIE_PLL_LOCK));
    if (rc != 0 || msg.ret != 0ULL) return -1;
    return 0;
}

void dumpDiagnostics(XringPcieCtx *p)
{
    /* Pulse REF_CLKDET_EN (pcie-xring.c:555-568) to verify 100 MHz refclk presence */
    uint32_t cfg1 = cbRd32(p, XR_PCIE_BLK_PHY, XR_PCIE_PHY_MISC_CFG1);
    cbWr32(p, XR_PCIE_BLK_PHY, XR_PCIE_PHY_MISC_CFG1, cfg1 | (1u << 1u));
    IOSleep(10u);
    uint32_t rpt1 = cbRd32(p, XR_PCIE_BLK_PHY, XR_PCIE_PHY_MISC_RPT1);
    uint32_t rpt0 = cbRd32(p, XR_PCIE_BLK_PHY, XR_PCIE_PHY_MISC_RPT);
    cbWr32(p, XR_PCIE_BLK_PHY, XR_PCIE_PHY_MISC_CFG1, cfg1 & ~(1u << 1u));

    uint32_t lt0 = cbRd32(p, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SMLH_LTSSM_STATE);
    uint32_t lt1 = cbRd32(p, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SMLH_LTSSM_STATE + 8u);
    uint32_t lt2 = cbRd32(p, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SMLH_LTSSM_STATE + 12u);
    uint32_t lt3 = cbRd32(p, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SMLH_LTSSM_STATE + 16u);
    kprintf("[XRING_PCIE1_DIAG] clkgt0=0x%08x rst0=0x%08x pll=0x%x refclk_det=%u sram_done=%u physts=0x%x dbg0=0x%x lnk=0x%x ltssm=(0x%x,0x%x,0x%x,0x%x) top=0x%x\n",
            cbRd32(p, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_CLKGT0_RO),
            cbRd32(p, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_RST0_RO),
            cbRd32(p, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_PCIE_PLL_LOCK),
            (rpt1 >> 19u) & 1u, (rpt0 >> 20u) & 1u,
            cbRd32(p, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_PHY_STATUS),
            cbRd32(p, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SII_DEBUG_INFO_0),
            cbRd32(p, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SII_LINK_STATU),
            lt0 & 0x3Fu, lt1 & 0x3Fu, lt2 & 0x3Fu, lt3 & 0x3Fu,
            cbRd32(p, XR_PCIE_BLK_PHY, XR_PCIE_PHY_SYS_TOP_CFG));
}

void publishStats(const XringPcieState &st)
{
    xring_pcie1_stats[0] = (st.stage << 16u) | (static_cast<uint32_t>(st.last_error) & 0xFFFFu);
    xring_pcie1_stats[1] = st.ep_vid_did;
    xring_pcie1_stats[2] = (static_cast<uint32_t>(st.link_speed) << 8u) |
                           static_cast<uint32_t>(st.link_width) |
                           (st.smmu_bypassed ? 0x10000u : 0u);
    xring_pcie1_stats[3] = (st.ltssm_state & 0xFFu) |
                           ((st.phy_status_reg & 1u) << 8u) |
                           ((st.pll_lock_reg & 1u) << 16u);
}

void pcieBringUpThread(void *, wait_result_t)
{
    /* Wait 3.5s so USB-C CDC-ACM COM port is live and captures full bring-up logs */
    IOSleep(3500u);

    if (!mapAllWindows()) {
        gPcie.state.stage = 0u;
        gPcie.state.last_error = XR_PCIE_ERR_ARG;
        publishStats(gPcie.state);
        gPcie.done = true;
        thread_terminate(current_thread());
        return;
    }

    XringPcieOps ops = {
        &gPcie, cbRd32, cbWr32, cbDelayUs, cbGpioSet, cbGpioGet, cbFfaEnablePciePll
    };
    const size_t fwWords = sizeof(xring_pcie_phy_firmware) / sizeof(xring_pcie_phy_firmware[0]);

    /* Attempt 1: Exact Android pcie@ce400000 config (Gen3 x1, HW CLK_REQ_N) */
    gPcie.attempt = 1u;
    XringPcieStatus rc = xring_pcie1_bring_up(&ops, xring_pcie_phy_firmware, fwWords, 3u, false, &gPcie.state);
    publishStats(gPcie.state);
    if (rc != XR_PCIE_OK) {
        kprintf("[XRING_PCIE1] attempt1 FAIL rc=%d stg=%u pll=0x%x phy=0x%x ltssm=0x%x ep=0x%08x\n",
                static_cast<int>(rc), gPcie.state.stage, gPcie.state.pll_lock_reg,
                gPcie.state.phy_status_reg, gPcie.state.ltssm_state, gPcie.state.ep_vid_did);
        dumpDiagnostics(&gPcie);

        if (rc == XR_PCIE_ERR_PHY_STATUS || rc == XR_PCIE_ERR_LINK_TIMEOUT || rc == XR_PCIE_ERR_NO_ENDPOINT) {
            /* Attempt 2: Force SW CLK_REQ_N + Gen1 safe training (pcie-xring.c:2173,2200) */
            gPcie.attempt = 2u;
            kprintf("[XRING_PCIE1] retrying with force_clkreq=1 target_gen=1...\n");
            rc = xring_pcie1_bring_up(&ops, xring_pcie_phy_firmware, fwWords, 1u, true, &gPcie.state);
            publishStats(gPcie.state);
            if (rc != XR_PCIE_OK) {
                kprintf("[XRING_PCIE1] attempt2 FAIL rc=%d stg=%u pll=0x%x phy=0x%x ltssm=0x%x ep=0x%08x\n",
                        static_cast<int>(rc), gPcie.state.stage, gPcie.state.pll_lock_reg,
                        gPcie.state.phy_status_reg, gPcie.state.ltssm_state, gPcie.state.ep_vid_did);
                dumpDiagnostics(&gPcie);
            }
        }
    }

    if (rc == XR_PCIE_OK) {
        const auto &st = gPcie.state;
        kprintf("[XRING_PCIE1] PASS (att=%u): LINK UP Gen%u x%u smmu_byp=%u rc=0x%08x ep=0x%04x:0x%04x class=0x%08x subsys=0x%08x\n",
                gPcie.attempt, st.link_speed, st.link_width, st.smmu_bypassed ? 1u : 0u,
                st.rc_vid_did, st.ep_vid_did & 0xFFFFu, (st.ep_vid_did >> 16u) & 0xFFFFu,
                st.ep_class_rev, st.ep_subsys_vid_did);
        for (uint32_t b = 0u; b < 6u; ++b) {
            if (st.bars[b].present) {
                kprintf("[XRING_PCIE1]   BAR%u: pa=0x%llx sz=0x%llx %s %s\n",
                        b, static_cast<unsigned long long>(st.bars[b].assigned_pa),
                        static_cast<unsigned long long>(st.bars[b].size),
                        st.bars[b].is_64bit ? "64b" : "32b",
                        st.bars[b].prefetchable ? "pref" : "non-pref");
            }
        }
        kprintf("[XRING_PCIE1]   BAR0[0..3]=0x%08x 0x%08x 0x%08x 0x%08x\n",
                st.bar0_sample[0], st.bar0_sample[1], st.bar0_sample[2], st.bar0_sample[3]);

        /* Phase 2A: MT6639 Wi-Fi 7 hardware bring-up + Inbound iATU + WFDMA0 ROM round-trip */
        if (st.ep_vid_did == MT6639_PCI_VID_DID && st.bars[0].present && st.bars[0].size >= 0x200000ULL) {
            gPcie.wifiProbed = true;
            gPcie.wifiBar0Blk = st.bars[0].prefetchable ? XR_PCIE_BLK_PREF : XR_PCIE_BLK_MEM32;
            uint64_t winBase = st.bars[0].prefetchable ? XR_PCIE1_PREF_MEM_PA : XR_PCIE1_MEM32_PA;
            gPcie.wifiBar0Off = static_cast<uint32_t>(st.bars[0].assigned_pa - winBase);

            auto wifiBar0Rd = [](void *ctx, uint32_t off) -> uint32_t {
                auto *p = static_cast<XringPcieCtx *>(ctx);
                if (off + 4u > 0x200000u) return 0xFFFFFFFFu;
                return cbRd32(p, p->wifiBar0Blk, p->wifiBar0Off + off);
            };
            auto wifiBar0Wr = [](void *ctx, uint32_t off, uint32_t val) {
                auto *p = static_cast<XringPcieCtx *>(ctx);
                if (off + 4u > 0x200000u) return;
                cbWr32(p, p->wifiBar0Blk, p->wifiBar0Off + off, val);
            };
            auto wifiDmaFlush = [](void *ctx, uint32_t arenaOff, uint32_t len) {
                auto *p = static_cast<XringPcieCtx *>(ctx);
                if (!p->wifiDmaVa || arenaOff + len > MT6639_DMA_ARENA_BYTES) return;
                uintptr_t start = reinterpret_cast<uintptr_t>(p->wifiDmaVa + arenaOff) & ~static_cast<uintptr_t>(63u);
                uintptr_t end = reinterpret_cast<uintptr_t>(p->wifiDmaVa + arenaOff + len);
                __asm__ volatile("dsb ish" ::: "memory");
                for (uintptr_t addr = start; addr < end; addr += 64u) {
                    __asm__ volatile("dc civac, %0" :: "r"(addr) : "memory");
                }
                __asm__ volatile("dsb sy" ::: "memory");
            };
            auto wifiDmaClean = [](void *ctx, uint32_t arenaOff, uint32_t len) {
                auto *p = static_cast<XringPcieCtx *>(ctx);
                if (!p->wifiDmaVa || arenaOff + len > MT6639_DMA_ARENA_BYTES) return;
                uintptr_t start = reinterpret_cast<uintptr_t>(p->wifiDmaVa + arenaOff) & ~static_cast<uintptr_t>(63u);
                uintptr_t end = reinterpret_cast<uintptr_t>(p->wifiDmaVa + arenaOff + len);
                __asm__ volatile("dsb ish" ::: "memory");
                for (uintptr_t addr = start; addr < end; addr += 64u) {
                    __asm__ volatile("dc cvac, %0" :: "r"(addr) : "memory");
                }
                __asm__ volatile("dsb sy" ::: "memory");
            };
            auto wifiRingBarrier = [](void *) {
                __asm__ volatile("dsb sy" ::: "memory");
            };

            Mt6639Ops mops = {};
            mops.ctx = &gPcie;
            mops.bar0_read32 = wifiBar0Rd;
            mops.bar0_write32 = wifiBar0Wr;
            mops.delay_us = cbDelayUs;
            mops.dma_flush = wifiDmaFlush;

            Mt6639Status mrc = mt6639_hw_bring_up(&mops, &gPcie.wifiState);
            const auto &ws = gPcie.wifiState;
            uint32_t atu1Ctrl2 = cbRd32(&gPcie, XR_PCIE_BLK_ATU, XR_IATU_REGION_STRIDE + XR_IATU_REGION_CTRL2);
            uint32_t epCmd = cbRd32(&gPcie, XR_PCIE_BLK_CFG, XR_PCI_COMMAND);
            uint32_t epBar0 = cbRd32(&gPcie, XR_PCIE_BLK_CFG, XR_PCI_BAR0);
            kprintf("[XRING_MT6639] hw_bring_up rc=%d stg=%u cbr=(0x%08x->0x%08x) mac=0x%08x(date=0x%08x) lp=(0x%x->0x%x) conninfra=0x%08x pwr=0x%08x misc=0x%08x rom=0x%08x cry=0x%x hcr=0x%08x fvr=0x%08x (atu1=0x%08x cmd=0x%08x b0=0x%08x)\n",
                    static_cast<int>(mrc), ws.stage, ws.cb_remap_before, ws.cb_remap_after,
                    ws.pcie_mac_ver, ws.pcie_mac_date,
                    ws.lpctl_before, ws.lpctl_after, ws.conninfra_ver, ws.connsys_pwr_states,
                    ws.conn_on_misc, ws.romcode_idx, ws.crypto_own, ws.top_hcr_l2, ws.top_fvr_l2,
                    atu1Ctrl2, epCmd, epBar0);

            if (mrc == MT6639_OK) {
                /* Enable PMIC 32 kHz sleep clock right after HW bring-up (before WFDMA/EMI/FWDL),
                 * matching Android mt6639_mcu_init (mt6639.c:3395). */
                gPcie.wifiClk32kRc = xring_pmic_enable_clk32k_o2(
                    &gPcie.wifiClk32kBefore, &gPcie.wifiClk32kAfter);
                kprintf("[XRING_MT6639] clk_32k_o2 rc=%d reg0x1001=(0x%02x->0x%02x)\n",
                        gPcie.wifiClk32kRc,
                        static_cast<unsigned>(gPcie.wifiClk32kBefore),
                        static_cast<unsigned>(gPcie.wifiClk32kAfter));

                /* Allocate 12 MiB physically contiguous 64 KiB-aligned MCU shared EMI buffer
                 * (matches Android O81A rsv_mem_wifi_mcu_emi 0x00C00000) and map it on Inbound
                 * iATU Region 1 (PCI 0x81000000..0x81BFFFFF) BEFORE Patch/PHY/RAM download. */
                gPcie.wifiEmiDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
                    kernel_task,
                    static_cast<IOOptionBits>(kIODirectionInOut) |
                    static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                    static_cast<IOOptionBits>(kIOMapWriteCombineCache),
                    MT6639_EMI_BYTES,
                    0x000000FFFFFF0000ULL);
                if (gPcie.wifiEmiDesc && gPcie.wifiEmiDesc->prepare() == kIOReturnSuccess) {
                    gPcie.wifiEmiVa = static_cast<uint8_t *>(gPcie.wifiEmiDesc->getBytesNoCopy());
                    IOByteCount emiSegLen = 0u;
                    gPcie.wifiEmiPa = gPcie.wifiEmiDesc->getPhysicalSegment(0u, &emiSegLen, kIOMemoryMapperNone);
                    if (gPcie.wifiEmiVa && gPcie.wifiEmiPa != 0ULL && emiSegLen >= MT6639_EMI_BYTES) {
                        memset(gPcie.wifiEmiVa, 0, MT6639_EMI_BYTES);
                        wifiEmiCacheFlush(gPcie.wifiEmiVa, 0u, MT6639_EMI_BYTES);
                        XringPcieStatus erc = xr_pcie_program_inbound_iatu(
                            &ops, 1u, XR_IATU_TYPE_MEM,
                            MT6639_EMI_PCI_BASE, MT6639_EMI_BYTES, gPcie.wifiEmiPa);
                        gPcie.wifiEmiAtuRc = static_cast<int32_t>(erc);
                        Mt6639Status emiSetupRc = (erc == XR_PCIE_OK)
                            ? mt6639_setup_mcu_emi(&mops, MT6639_EMI_PCI_BASE, MT6639_EMI_BYTES, &gPcie.wifiState)
                            : MT6639_ERR_ARG;
                        kprintf("[XRING_MT6639] mcu_emi atu_rc=%d setup_rc=%d pci=0x%08x -> pa=0x%llx sz=0x%x reg_addr=0x%08x reg_sz=0x%08x\n",
                                gPcie.wifiEmiAtuRc, static_cast<int>(emiSetupRc),
                                MT6639_EMI_PCI_BASE, static_cast<unsigned long long>(gPcie.wifiEmiPa),
                                MT6639_EMI_BYTES, ws.emi_addr_reg, ws.emi_size_reg);
                    } else {
                        kprintf("[XRING_MT6639] WARN: MCU EMI segment invalid pa=0x%llx len=%llu\n",
                                static_cast<unsigned long long>(gPcie.wifiEmiPa),
                                static_cast<unsigned long long>(emiSegLen));
                        gPcie.wifiEmiVa = nullptr;
                    }
                } else {
                    kprintf("[XRING_MT6639] WARN: MCU EMI 12 MiB alloc/prepare failed\n");
                }

                /* V68 Split DMA: allocate 64 KiB uncached Normal-NC descriptor ring window on Inbound iATU
                 * Region 2 (PCI 0x80F00000) so 16B hardware descriptors never share cachelines, and put the
                 * 8 MiB packet data arena on Inbound iATU Region 0 (PCI 0x80000000) in Normal Write-Back
                 * cacheable memory (kIOMapDefaultCache) for fast CPU copy + directional dc cvac / dc civac.
                 * If Region 2 is unavailable, fall back cleanly to single uncached Region 0. */
                gPcie.wifiSplitDma = false;
                gPcie.wifiRingDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
                    kernel_task,
                    static_cast<IOOptionBits>(kIODirectionInOut) |
                    static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                    static_cast<IOOptionBits>(kIOMapWriteCombineCache),
                    MT6639_RING_ARENA_BYTES,
                    0x000000FFFFFF0000ULL);
                if (gPcie.wifiRingDesc && gPcie.wifiRingDesc->prepare() == kIOReturnSuccess) {
                    gPcie.wifiRingVa = static_cast<uint8_t *>(gPcie.wifiRingDesc->getBytesNoCopy());
                    IOByteCount rSegLen = 0u;
                    gPcie.wifiRingPa = gPcie.wifiRingDesc->getPhysicalSegment(0u, &rSegLen, kIOMemoryMapperNone);
                    if (gPcie.wifiRingVa && gPcie.wifiRingPa != 0ULL && rSegLen >= MT6639_RING_ARENA_BYTES) {
                        memset(gPcie.wifiRingVa, 0, MT6639_RING_ARENA_BYTES);
                        {
                            uintptr_t rStart = reinterpret_cast<uintptr_t>(gPcie.wifiRingVa) & ~static_cast<uintptr_t>(63u);
                            uintptr_t rEnd = reinterpret_cast<uintptr_t>(gPcie.wifiRingVa + MT6639_RING_ARENA_BYTES);
                            __asm__ volatile("dsb ish" ::: "memory");
                            for (uintptr_t a = rStart; a < rEnd; a += 64u) {
                                __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
                            }
                            __asm__ volatile("dsb sy" ::: "memory");
                        }
                        XringPcieStatus rrc = xr_pcie_program_inbound_iatu(
                            &ops, 2u, XR_IATU_TYPE_MEM,
                            MT6639_RING_PCI_BASE, MT6639_RING_ARENA_BYTES, gPcie.wifiRingPa);
                        gPcie.wifiRingAtuRc = static_cast<int32_t>(rrc);
                        if (rrc == XR_PCIE_OK) {
                            gPcie.wifiSplitDma = true;
                            mops.ring_va = gPcie.wifiRingVa;
                            mops.ring_pci_base = MT6639_RING_PCI_BASE;
                            mops.dma_clean = wifiDmaClean;
                            mops.dma_invalidate = wifiDmaFlush;
                            mops.ring_barrier = wifiRingBarrier;
                        }
                    }
                }

                /* Allocate 8 MiB physically contiguous 64 KiB-aligned DMA packet arena (Inbound iATU Region 0) */
                const IOOptionBits dataCacheMode = gPcie.wifiSplitDma
                    ? static_cast<IOOptionBits>(kIOMapDefaultCache)
                    : static_cast<IOOptionBits>(kIOMapWriteCombineCache);
                gPcie.wifiDmaDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
                    kernel_task,
                    static_cast<IOOptionBits>(kIODirectionInOut) |
                    static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                    dataCacheMode,
                    MT6639_DMA_ARENA_BYTES,
                    0x000000FFFFFF0000ULL);
                if (gPcie.wifiDmaDesc && gPcie.wifiDmaDesc->prepare() == kIOReturnSuccess) {
                    gPcie.wifiDmaVa = static_cast<uint8_t *>(gPcie.wifiDmaDesc->getBytesNoCopy());
                    IOByteCount segLen = 0u;
                    gPcie.wifiDmaPa = gPcie.wifiDmaDesc->getPhysicalSegment(0u, &segLen, kIOMemoryMapperNone);
                    if (gPcie.wifiDmaVa && gPcie.wifiDmaPa != 0ULL && segLen >= MT6639_DMA_ARENA_BYTES) {
                        memset(gPcie.wifiDmaVa, 0, MT6639_DMA_ARENA_BYTES);
                        wifiDmaFlush(&gPcie, 0u, MT6639_DMA_ARENA_BYTES);
                        XringPcieStatus irc = xr_pcie_program_inbound_iatu(
                            &ops, 0u, XR_IATU_TYPE_MEM,
                            MT6639_DMA_PCI_BASE, MT6639_DMA_ARENA_BYTES, gPcie.wifiDmaPa);
                        gPcie.wifiAtuRc = static_cast<int32_t>(irc);
                        kprintf("[XRING_MT6639] inbound_iatu rc=%d pci=0x%08x -> pa=0x%llx sz=0x%x split=%u ring_rc=%d ring_pa=0x%llx cached=%u\n",
                                gPcie.wifiAtuRc, MT6639_DMA_PCI_BASE,
                                static_cast<unsigned long long>(gPcie.wifiDmaPa),
                                MT6639_DMA_ARENA_BYTES,
                                gPcie.wifiSplitDma ? 1u : 0u, gPcie.wifiRingAtuRc,
                                static_cast<unsigned long long>(gPcie.wifiRingPa),
                                gPcie.wifiSplitDma ? 1u : 0u);
                        if (irc == XR_PCIE_OK) {
                            Mt6639Status drc = mt6639_wfdma_rom_probe(
                                &mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE, &gPcie.wifiState);
                            kprintf("[XRING_MT6639] wfdma_probe rc=%d stg=%u glo=0x%08x int=0x%08x tx15=(done=%u,ctrl=0x%08x,didx=%u) rx6=(done=%u,ctrl=0x%08x,didx=%u) match=%u hvr=0x%08x\n",
                                    static_cast<int>(drc), ws.stage, ws.glo_cfg, ws.host_int_sta,
                                    ws.tx_dma_done ? 1u : 0u, ws.tx15_desc_ctrl, ws.tx15_didx,
                                    ws.rx_evt_done ? 1u : 0u, ws.rx6_desc_ctrl, ws.rx6_didx,
                                    ws.rom_reg_matched ? 1u : 0u, ws.rom_hvr_val);
                            if (ws.rx_evt_done) {
                                kprintf("[XRING_MT6639] rx6_evt len=%u w[0..5]=%08x %08x %08x %08x %08x %08x w[6..11]=%08x %08x %08x %08x %08x %08x\n",
                                        ws.rom_evt_len,
                                        ws.rom_evt_words[0], ws.rom_evt_words[1], ws.rom_evt_words[2],
                                        ws.rom_evt_words[3], ws.rom_evt_words[4], ws.rom_evt_words[5],
                                        ws.rom_evt_words[6], ws.rom_evt_words[7], ws.rom_evt_words[8],
                                        ws.rom_evt_words[9], ws.rom_evt_words[10], ws.rom_evt_words[11]);
                            }

                            /* Phase 2B-1: VFS firmware load + Patch V2 + PHY Action + RAM + MCU Ready + NIC_CAP_V2 */
                            if (drc == MT6639_OK && ws.rom_reg_matched) {
                                /* Wait up to 25s for /private/var/ngpu/firmware/mt6639/ addon installation */
                                bool fwReadyFs = false;
                                for (uint32_t w = 0u; w < 125u; ++w) {
                                    if (violin_wifi_fw_ready() != 0) {
                                        fwReadyFs = true;
                                        break;
                                    }
                                    IOSleep(200u);
                                }
                                if (!fwReadyFs) {
                                    gPcie.wifiFwLoadRc = -110;
                                    kprintf("[XRING_MT6639] FAIL: timeout waiting for /private/var/ngpu addon\n");
                                } else {
                                    static const char kPatchPath[] =
                                        "/private/var/ngpu/firmware/mt6639/WIFI_MT6639_PATCH_MCU_x12_dx3_1_hdr.bin";
                                    static const char kRamPath[] =
                                        "/private/var/ngpu/firmware/mt6639/WIFI_RAM_CODE_MT6639_x12_dx3_1.bin";
                                    uint8_t *patchBuf = nullptr, *ramBuf = nullptr;
                                    size_t patchLen = 0u, ramLen = 0u;
                                    int prc = violin_wifi_fw_read(kPatchPath, &patchBuf, &patchLen);
                                    int rrc = (prc == 0) ? violin_wifi_fw_read(kRamPath, &ramBuf, &ramLen) : prc;
                                    gPcie.wifiFwLoadRc = (prc != 0) ? prc : rrc;
                                    kprintf("[XRING_MT6639] fw_vfs rc=%d patch=%zu(err=%d) ram=%zu(err=%d)\n",
                                            gPcie.wifiFwLoadRc, patchLen, prc, ramLen, rrc);

                                    if (prc == 0 && rrc == 0 && patchBuf && ramBuf) {
                                        Mt6639Status pdl = mt6639_download_patch_v2(
                                            &mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE,
                                            &gPcie.wifiState, patchBuf, patchLen);
                                        kprintf("[XRING_MT6639] patch_dl rc=%d stg=%u sema=%u evt_st=%u secs=%u bytes=%u\n",
                                                static_cast<int>(pdl), ws.stage,
                                                static_cast<unsigned>(ws.patch_sema_status),
                                                static_cast<unsigned>(ws.last_cmd_evt_status),
                                                ws.patch_sections_dl, ws.patch_bytes_dl);

                                        if (pdl == MT6639_OK) {
                                            Mt6639Status rdl = mt6639_phy_action_connfem(
                                                &mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE, &gPcie.wifiState);
                                            kprintf("[XRING_MT6639] phy_action fem_rc=%d tag=%u status=%u cal_rc=%d event=0x%02x status=%u emi=0x%08x/%u temp=%u nvram=%u\n",
                                                    ws.phy_fem_rc, static_cast<unsigned>(ws.phy_fem_tag),
                                                    static_cast<unsigned>(ws.phy_fem_status), ws.phy_cal_rc,
                                                    static_cast<unsigned>(ws.phy_cal_event), static_cast<unsigned>(ws.phy_cal_status),
                                                    ws.phy_cal_emi_addr, ws.phy_cal_emi_len, ws.phy_cal_temperature,
                                                    ws.phy_nvram_len);
                                            wifiLogEmiCalCheck(ws);
                                            if (rdl == MT6639_OK) {
                                                rdl = mt6639_download_ram_connac(
                                                    &mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE,
                                                    &gPcie.wifiState, ramBuf, ramLen);
                                                kprintf("[XRING_MT6639] ram_dl rc=%d stg=%u evt_st=%u regs=%u bytes=%u entry=0x%08x\n",
                                                        static_cast<int>(rdl), ws.stage,
                                                        static_cast<unsigned>(ws.last_cmd_evt_status),
                                                        ws.ram_regions_dl, ws.ram_bytes_dl, ws.ram_entry_addr);
                                            }

                                            if (rdl == MT6639_OK) {
                                                Mt6639Status crc = mt6639_wait_fw_ready_and_query_cap(
                                                    &mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE,
                                                    &gPcie.wifiState);
                                                kprintf("[XRING_MT6639] mcu_ready rc=%d stg=%u rdy=%u wait_ms=%u misc=0x%08x unsol=%u(l=%u,w0=%08x,w8=%08x,w9=%08x) cap=%u(len=%u,elems=%u) pid=0x%04x eco=E%u top=0x%08x sw=0x%04x.%u br=%s dt=%s mac=%02x:%02x:%02x:%02x:%02x:%02x(v=%u) phy=(%u,%u,%u) cap6g=(%u,0x%x,aa=%u)\n",
                                                        static_cast<int>(crc), ws.stage,
                                                        ws.fw_ready ? 1u : 0u, ws.fw_ready_wait_ms,
                                                        ws.fw_ready_misc, ws.fw_unsolicited_evts,
                                                        ws.first_unsol_len, ws.first_unsol_w0,
                                                        ws.first_unsol_w8, ws.first_unsol_w9,
                                                        ws.cap_v2_ok ? 1u : 0u, ws.cap_evt_len,
                                                        static_cast<unsigned>(ws.cap_elem_cnt),
                                                        static_cast<unsigned>(ws.fw_product_id),
                                                        static_cast<unsigned>(ws.fw_eco_ver),
                                                        ws.fw_top_ip_id,
                                                        static_cast<unsigned>(ws.fw_sw_ver),
                                                        static_cast<unsigned>(ws.fw_build_num),
                                                        ws.fw_branch, ws.fw_date,
                                                        ws.mac_addr[0], ws.mac_addr[1], ws.mac_addr[2],
                                                        ws.mac_addr[3], ws.mac_addr[4], ws.mac_addr[5],
                                                        ws.mac_valid ? 1u : 0u,
                                                        static_cast<unsigned>(ws.phy_ht),
                                                        static_cast<unsigned>(ws.phy_vht),
                                                        static_cast<unsigned>(ws.phy_5g),
                                                        static_cast<unsigned>(ws.cap_6g_support),
                                                        static_cast<unsigned>(ws.cap_6g_path),
                                                        static_cast<unsigned>(ws.cap_dbdc_aa));
                                                wifiLogMcuAndEmiDiag(mops, "mcu_ready");
                                                /* Phase 2B-2A + 2B-2B: Activate STA + start en0 (XringWifiNet) + run live scan/join/data loop */
                                                if (crc == MT6639_OK && ws.cap_v2_ok) {
                                                    wifiDeriveAndPublishMac(ws, gPcie.wifiMac);
                                                    gPcie.wifiLckGrp = lck_grp_alloc_init("xring-wifi", LCK_GRP_ATTR_NULL);
                                                    gPcie.wifiLock = lck_mtx_alloc_init(gPcie.wifiLckGrp, LCK_ATTR_NULL);
                                                    gPcie.wifiTxLock = lck_mtx_alloc_init(gPcie.wifiLckGrp, LCK_ATTR_NULL);
                                                    gPcie.wifiWakeLock = IOLockAlloc();
                                                    gPcie.wifiSta = static_cast<Mt6639StaState *>(IOMallocZero(sizeof(Mt6639StaState)));
                                                    gPcie.wifiTxQ = static_cast<WifiTxQueue *>(IOMallocZero(sizeof(WifiTxQueue)));

                                                    Mt6639Status arc = (gPcie.wifiSta && gPcie.wifiTxQ) ? mt6639_sta_activate(
                                                        &mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE,
                                                        &gPcie.wifiState, gPcie.wifiSta, gPcie.wifiMac) : MT6639_ERR_ARG;
                                                    gPcie.wifiStaActRc = static_cast<int32_t>(arc);
                                                    if (arc == MT6639_OK) {
                                                        kprintf("[XRING_MT6639] p2p_device_bss_init tx15_done=4 bss=%u\n",
                                                                MT6639_P2P_DEV_BSS_IDX);
                                                    }
                                                    kprintf("[XRING_MT6639] sta_activate rc=%d stg=%u dmashdl=%u nvram=%u mbmc=%u(evts=%u,ok=%u,bss=0x%02x,band=0x%04x) cmd=(%u,err=%u) mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
                                                            gPcie.wifiStaActRc, ws.stage, ws.dmashdl_done ? 1u : 0u,
                                                            ws.nvram_frags_sent,
                                                            (gPcie.wifiSta && gPcie.wifiSta->mbmc_enabled) ? 1u : 0u,
                                                            gPcie.wifiSta ? gPcie.wifiSta->rx6_mbmc_evts : 0u,
                                                            gPcie.wifiSta ? static_cast<unsigned>(gPcie.wifiSta->mbmc_switch_ok) : 0u,
                                                            gPcie.wifiSta ? static_cast<unsigned>(gPcie.wifiSta->mbmc_bss_bitmap) : 0u,
                                                            gPcie.wifiSta ? static_cast<unsigned>(gPcie.wifiSta->mbmc_band_bitmap) : 0u,
                                                            gPcie.wifiSta ? gPcie.wifiSta->rx6_cmd_result_evts : 0u,
                                                            gPcie.wifiSta ? gPcie.wifiSta->rx6_cmd_result_errs : 0u,
                                                            gPcie.wifiMac[0], gPcie.wifiMac[1], gPcie.wifiMac[2],
                                                            gPcie.wifiMac[3], gPcie.wifiMac[4], gPcie.wifiMac[5]);
                                                    if (const auto *sta = gPcie.wifiSta) {
                                                        kprintf("[XRING_MT6639] nvram_result sent=%u received=%u errors=%u last_cid=0x%04x last_status=0x%08x\n",
                                                                sta->nvram_frags_sent, sta->nvram_results, sta->nvram_result_errors,
                                                                static_cast<unsigned>(sta->last_cmd_res_cid), sta->last_cmd_res_status);
                                                        for (unsigned i = 0; i < sta->rx6_cmd_result_errs &&
                                                                i < sizeof(sta->first_cmd_errors) / sizeof(sta->first_cmd_errors[0]); ++i) {
                                                            const auto &err = sta->first_cmd_errors[i];
                                                            kprintf("[XRING_MT6639] cmd_result_error index=%u cid=0x%04x seq=%u status=0x%08x\n",
                                                                    i + 1u, static_cast<unsigned>(err.cid), static_cast<unsigned>(err.seq), err.status);
                                                        }
                                                    }

                                                    if (arc == MT6639_OK) {
                                                        /* Publish stats before entering persistent worker loop */
                                                        xring_pcie1_stats[3] = ((ws.stage & 0xFFu) << 24u)
                                                                             | ((ws.tx_dma_done ? 1u : 0u) << 16u)
                                                                             | ((ws.rx_evt_done ? 1u : 0u) << 17u)
                                                                             | ((ws.rom_reg_matched ? 1u : 0u) << 18u)
                                                                             | ((ws.patch_done ? 1u : 0u) << 19u)
                                                                             | ((ws.ram_done ? 1u : 0u) << 20u)
                                                                             | ((ws.fw_ready ? 1u : 0u) << 21u)
                                                                             | ((ws.cap_v2_ok ? 1u : 0u) << 22u)
                                                                             | (1u << 23u)
                                                                             | (ws.romcode_idx & 0xFFFFu);

                                                        /* Register IO80211Controller / IO80211Interface / en0 */
                                                        wifiStartNetInterface(gPcie.wifiMac);

                                                        /* Free firmware staging buffers before entering long-lived worker loop */
                                                        if (patchBuf) { violin_wifi_fw_free(patchBuf, patchLen); patchBuf = nullptr; }
                                                        if (ramBuf) { violin_wifi_fw_free(ramBuf, ramLen); ramBuf = nullptr; }

                                                        /* Kick off an initial 2.4+5 GHz scan right away */
                                                        lck_mtx_lock(gPcie.wifiLock);
                                                        Mt6639Status s0 = mt6639_sta_start_scan(
                                                            &mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE,
                                                            &gPcie.wifiState, gPcie.wifiSta,
                                                            nullptr, 0u, nullptr, 0u, wifiNowMs());
                                                        lck_mtx_unlock(gPcie.wifiLock);
                                                        kprintf("[XRING_MT6639] initial_scan rc=%d seq=%u\n",
                                                                static_cast<int>(s0),
                                                                static_cast<unsigned>(gPcie.wifiSta->scan_seq));

                                                        uint8_t *rxScratch = static_cast<uint8_t *>(IOMallocZero(MT6639_RX_BUF_BYTES));
                                                        WifiRxBatch *rxBatch = static_cast<WifiRxBatch *>(IOMallocZero(sizeof(WifiRxBatch)));
                                                        WifiTxSlot *txBatch = static_cast<WifiTxSlot *>(IOMallocZero(sizeof(WifiTxSlot) * kWifiTxBatchCap));

                                                        if (rxScratch && rxBatch && txBatch) {
                                                            gPcie.done = true;
                                                            Mt6639ConnState lastLoggedState = MT6639_CONN_IDLE;
                                                            uint64_t lastTrafficUs = 0ULL;
                                                            uint64_t lastDiagMs = 0ULL;
                                                            uint32_t activeTurns = 0u;
                                                            struct nw_wifi_events cachedEv = {};
                                                            bool cachedHasEv = false;
                                                            lck_mtx_lock(gPcie.wifiLock);
                                                            cachedEv = gPcie.wifiEvents;
                                                            cachedHasEv = gPcie.wifiHaveEvents;
                                                            lck_mtx_unlock(gPcie.wifiLock);

                                                            for (;;) {
                                                                /* Step A: Fast batch TX0 drain (outside wifiLock, single copy into cacheable DMA slot, 1 CIDX kick) */
                                                                const bool linkUp = (__atomic_load_n(&gPcie.wifiLinkUp, __ATOMIC_ACQUIRE) != 0u);
                                                                uint32_t txSubmitted = 0u;
                                                                if (gPcie.wifiTxLock && gPcie.wifiTxQ) {
                                                                    uint32_t txPopCap = kWifiTxBatchCap;
                                                                    if (linkUp) {
                                                                        (void)mt6639_tx0_reclaim(&mops, gPcie.wifiDmaVa, &gPcie.wifiState);
                                                                        const uint32_t inFlight =
                                                                            (gPcie.wifiState.tx0_cidx + MT6639_TX0_DESC_COUNT - gPcie.wifiState.tx0_tail)
                                                                            % MT6639_TX0_DESC_COUNT;
                                                                        const uint32_t tx0Free = (MT6639_TX0_DESC_COUNT - 1u > inFlight)
                                                                            ? (MT6639_TX0_DESC_COUNT - 1u - inFlight) : 0u;
                                                                        if (tx0Free < txPopCap) txPopCap = tx0Free;
                                                                    }
                                                                    uint32_t txPopped = 0u;
                                                                    if (txPopCap > 0u) {
                                                                        lck_mtx_lock(gPcie.wifiTxLock);
                                                                        while (gPcie.wifiTxQ->head != gPcie.wifiTxQ->tail && txPopped < txPopCap) {
                                                                            WifiTxSlot &sl = gPcie.wifiTxQ->slots[gPcie.wifiTxQ->tail];
                                                                            txBatch[txPopped++] = sl;
                                                                            sl.ctx = nullptr;
                                                                            sl.reader = nullptr;
                                                                            sl.releaseFn = nullptr;
                                                                            sl.len = 0u;
                                                                            gPcie.wifiTxQ->tail = (gPcie.wifiTxQ->tail + 1u) % kWifiTxQueueCap;
                                                                        }
                                                                        lck_mtx_unlock(gPcie.wifiTxLock);
                                                                    }
                                                                    for (uint32_t i = 0u; i < txPopped; ++i) {
                                                                        WifiTxSlot &sl = txBatch[i];
                                                                        if (linkUp) {
                                                                            uint32_t slot = 0u;
                                                                            uint8_t *payloadDst = nullptr;
                                                                            if (mt6639_tx0_acquire_slot(gPcie.wifiDmaVa, &gPcie.wifiState, &slot, &payloadDst)) {
                                                                                int rrc = 0;
                                                                                if (sl.reader) {
                                                                                    rrc = sl.reader(sl.ctx, 0u, payloadDst, sl.len);
                                                                                } else if (sl.ctx) {
                                                                                    memcpy(payloadDst, sl.ctx, sl.len);
                                                                                } else {
                                                                                    rrc = -EINVAL;
                                                                                }
                                                                                if (rrc == 0) {
                                                                                    uint8_t txd[32];
                                                                                    mt6639_sta_compose_eth_txd(gPcie.wifiSta, payloadDst, sl.len, txd);
                                                                                    mt6639_tx0_enqueue_prepared(
                                                                                        &mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE,
                                                                                        &gPcie.wifiState, slot, txd, sl.len);
                                                                                    gPcie.wifiSta->tx_data_sent++;
                                                                                    txSubmitted++;
                                                                                } else {
                                                                                    gPcie.wifiSta->tx_data_err++;
                                                                                }
                                                                            } else {
                                                                                gPcie.wifiSta->tx_data_err++;
                                                                            }
                                                                        }
                                                                        if (sl.reader) {
                                                                            if (sl.releaseFn) sl.releaseFn(sl.ctx);
                                                                        } else if (sl.ctx) {
                                                                            IOFree(sl.ctx, sl.len);
                                                                        }
                                                                    }
                                                                    if (txSubmitted > 0u) {
                                                                        mt6639_tx0_commit_cidx(&mops, &gPcie.wifiState);
                                                                        gPcie.wifiTxKicks++;
                                                                    }
                                                                }

                                                                /* Step B: Fast batch RX4 drain (outside wifiLock, 1 cached copy -> mbuf, 1 CIDX kick) */
                                                                uint32_t rx4Fast = 0u;
                                                                if (linkUp && cachedHasEv && cachedEv.rx) {
                                                                    for (uint32_t i = 0u; i < kWifiRxFastCap; ++i) {
                                                                        uint32_t slot = 0u, rxLen = 0u;
                                                                        const uint8_t *rawPtr = nullptr;
                                                                        if (!mt6639_rx_data_peek(&mops, gPcie.wifiDmaVa, &gPcie.wifiState, 4u, &slot, &rawPtr, &rxLen)) {
                                                                            break;
                                                                        }
                                                                        const uint8_t *ethPtr = nullptr;
                                                                        uint32_t ethLen = 0u;
                                                                        if (!mt6639_sta_try_fast_eth_rx(gPcie.wifiSta, rawPtr, rxLen, &ethPtr, &ethLen)) {
                                                                            break; /* Hand EAPOL/mgmt/raw/FCS-err to Step C under wifiLock */
                                                                        }
                                                                        cachedEv.rx(ethPtr, ethLen);
                                                                        mt6639_rx_data_rearm(&mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE, &gPcie.wifiState, 4u, slot);
                                                                        rx4Fast++;
                                                                    }
                                                                    if (rx4Fast > 0u) {
                                                                        mt6639_rx_data_commit_cidx(&mops, &gPcie.wifiState, 4u);
                                                                        gPcie.wifiRxKicks++;
                                                                        gPcie.wifiRxFastEth += rx4Fast;
                                                                        if (cachedEv.rx_flush) cachedEv.rx_flush();
                                                                    }
                                                                }

                                                                /* Step C: Control requests + slow-path rings (RX4 non-fast, RX5, RX6 events/TX_FREE_DONE, RX7) */
                                                                bool doScan = false;
                                                                uint8_t sSsid[32] = {};
                                                                uint8_t sSsidLen = 0u;
                                                                uint32_t sFreqs[NW_WIFI_SCAN_FREQUENCIES_MAX] = {};
                                                                uint32_t sFreqCnt = 0u;
                                                                bool doPower = false;
                                                                bool pVal = true;
                                                                bool doDisconnect = false;
                                                                bool doConnect = false;
                                                                uint8_t cSsid[32] = {};
                                                                uint8_t cSsidLen = 0u;
                                                                uint8_t cBssid[6] = {};
                                                                bool cHasBssid = false;
                                                                char cPass[65] = {};
                                                                uint8_t cPassLen = 0u;

                                                                rxBatch->count = 0u;
                                                                rxBatch->hasConnDone = false;
                                                                rxBatch->hasLinkLost = false;
                                                                Mt6639StaCallbacks staCb = {
                                                                    rxBatch, wifiBatchOnEthRx, wifiBatchOnConnDone,
                                                                    wifiBatchOnLinkLost, wifiLogBeforeAuth
                                                                };

                                                                uint64_t nowMs = wifiNowMs();
                                                                lck_mtx_lock(gPcie.wifiLock);
                                                                const uint8_t oldCnmToken = gPcie.wifiSta->conn_cnm_token;
                                                                if (gPcie.reqPowerChange) {
                                                                    doPower = true;
                                                                    pVal = gPcie.reqPowerVal;
                                                                    gPcie.reqPowerChange = false;
                                                                }
                                                                if (gPcie.reqDisconnect) {
                                                                    doDisconnect = true;
                                                                    gPcie.reqDisconnect = false;
                                                                }
                                                                if (gPcie.reqConnect) {
                                                                    doConnect = true;
                                                                    cSsidLen = gPcie.reqConnSsidLen;
                                                                    if (cSsidLen > 0u) memcpy(cSsid, gPcie.reqConnSsid, cSsidLen);
                                                                    cHasBssid = gPcie.reqConnHasBssid;
                                                                    if (cHasBssid) memcpy(cBssid, gPcie.reqConnBssid, 6u);
                                                                    cPassLen = gPcie.reqConnPassLen;
                                                                    if (cPassLen > 0u) memcpy(cPass, gPcie.reqConnPass, cPassLen);
                                                                    memset(gPcie.reqConnPass, 0, sizeof(gPcie.reqConnPass));
                                                                    gPcie.reqConnect = false;
                                                                }
                                                                if (gPcie.reqScan && !doConnect && !gPcie.wifiSta->scan_in_flight &&
                                                                    (gPcie.wifiSta->conn_state == MT6639_CONN_IDLE ||
                                                                     gPcie.wifiSta->conn_state == MT6639_CONN_UP)) {
                                                                    doScan = true;
                                                                    sSsidLen = gPcie.reqScanSsidLen;
                                                                    if (sSsidLen > 0u) memcpy(sSsid, gPcie.reqScanSsid, sSsidLen);
                                                                    sFreqCnt = gPcie.reqScanFreqCount;
                                                                    if (sFreqCnt > 0u) memcpy(sFreqs, gPcie.reqScanFreqs, sFreqCnt * sizeof(uint32_t));
                                                                    gPcie.reqScan = false;
                                                                }

                                                                bool scanForceDone = false;
                                                                if (doPower) {
                                                                    if (!pVal && gPcie.wifiSta->conn_state != MT6639_CONN_IDLE) {
                                                                        mt6639_sta_disconnect(&mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE,
                                                                                              &gPcie.wifiState, gPcie.wifiSta);
                                                                    }
                                                                    if (!pVal) {
                                                                        if (gPcie.wifiSta->scan_in_flight || gPcie.wifiSta->scanning) {
                                                                            gPcie.wifiSta->scan_in_flight = false;
                                                                            gPcie.wifiSta->scanning = false;
                                                                            scanForceDone = true;
                                                                        }
                                                                        gPcie.reqScan = false;
                                                                        doScan = false;
                                                                    }
                                                                    uint8_t pcmd[64];
                                                                    uint32_t plen = mt6639_build_uni_band_radio_onoff(
                                                                        pcmd, sizeof(pcmd), mt6639_next_seq(&gPcie.wifiState), pVal);
                                                                    (void)mt6639_tx15_submit_wait(
                                                                        &mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE,
                                                                        &gPcie.wifiState, pcmd, plen, 500u);
                                                                    gPcie.wifiSta->radio_on = pVal;
                                                                }

                                                                if (doDisconnect) {
                                                                    mt6639_sta_disconnect(&mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE,
                                                                                          &gPcie.wifiState, gPcie.wifiSta);
                                                                    kprintf("[XRING_MT6639] conn: disconnected by host\n");
                                                                }

                                                                bool scanCancelled = false;
                                                                if (doConnect) {
                                                                    const uint32_t cancelled = gPcie.wifiSta->scans_cancelled;
                                                                    const uint8_t scanSeq = gPcie.wifiSta->scan_seq;
                                                                    const bool notifyScan = gPcie.wifiSta->scanning;
                                                                    int jrc = mt6639_sta_connect(
                                                                        &mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE,
                                                                        &gPcie.wifiState, gPcie.wifiSta,
                                                                        cSsidLen > 0u ? cSsid : nullptr, cSsidLen,
                                                                        cHasBssid ? cBssid : nullptr,
                                                                        cPassLen > 0u ? cPass : nullptr, cPassLen,
                                                                        nowMs);
                                                                    if (cancelled != gPcie.wifiSta->scans_cancelled) {
                                                                        scanCancelled = notifyScan;
                                                                        kprintf("[XRING_MT6639] scan cancelled for join seq=%u\n", scanSeq);
                                                                    }
                                                                    memset(cPass, 0, sizeof(cPass));
                                                                    kprintf("[XRING_MT6639] conn: start ssid=\"%.*s\" bssid=%u pass_len=%u rc=%d state=%s ch=%u band=%u tok=%u\n",
                                                                            static_cast<int>(cSsidLen), reinterpret_cast<const char *>(cSsid),
                                                                            cHasBssid ? 1u : 0u, static_cast<unsigned>(cPassLen),
                                                                            jrc, wifiConnStateName(gPcie.wifiSta->conn_state),
                                                                            static_cast<unsigned>(gPcie.wifiSta->conn_channel),
                                                                            static_cast<unsigned>(gPcie.wifiSta->conn_band),
                                                                            static_cast<unsigned>(gPcie.wifiSta->conn_cnm_token));
                                                                    if (jrc != MT6639_JOIN_OK) {
                                                                        rxBatch->hasConnDone = true;
                                                                        rxBatch->connDoneResult = jrc;
                                                                    }
                                                                }

                                                                if (doScan) {
                                                                    if (gPcie.wifiSta->radio_on) {
                                                                        Mt6639Status src = mt6639_sta_start_scan(
                                                                            &mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE,
                                                                            &gPcie.wifiState, gPcie.wifiSta,
                                                                            sSsidLen > 0u ? sSsid : nullptr, sSsidLen,
                                                                            sFreqCnt > 0u ? sFreqs : nullptr, sFreqCnt,
                                                                            nowMs);
                                                                        kprintf("[XRING_MT6639] scan_req rc=%d seq=%u freqs=%u ssid_len=%u\n",
                                                                                static_cast<int>(src),
                                                                                static_cast<unsigned>(gPcie.wifiSta->scan_seq),
                                                                                sFreqCnt, static_cast<unsigned>(sSsidLen));
                                                                        if (src != MT6639_OK) {
                                                                            scanForceDone = true;
                                                                        }
                                                                    } else {
                                                                        scanForceDone = true;
                                                                    }
                                                                }

                                                                const auto &wsta = *gPcie.wifiSta;
                                                                uint32_t unknown = wsta.rx6_unhandled_evts;
                                                                uint32_t mbmcEvts = wsta.rx6_mbmc_evts;
                                                                uint32_t bcnTo = wsta.rx6_bcn_timeout_evts;
                                                                uint32_t cmdErrs = wsta.rx6_cmd_result_errs;
                                                                uint32_t cnmResults = wsta.rx6_cnm_cmd_results;
                                                                uint32_t bssAbsence = wsta.rx6_bss_absence_evts;
                                                                bool cnmRetried = wsta.conn_cnm_retried;
                                                                uint32_t grants = wsta.rx6_cnm_grants;
                                                                uint32_t txDone = wsta.rx6_tx_done_evts;
                                                                uint32_t mgmt = wsta.rx_frames_other_mgmt;
                                                                uint32_t timeouts = wsta.scans_timed_out;
                                                                const bool cnmLookedUp = wsta.auth_cnm.received;
                                                                const bool txPowerLookedUp = wsta.auth_tx_power.received;
                                                                bool scanDone = mt6639_sta_poll_rings_cb(
                                                                    &mops, gPcie.wifiDmaVa, MT6639_DMA_PCI_BASE,
                                                                    &gPcie.wifiState, gPcie.wifiSta,
                                                                    rxScratch, MT6639_RX_BUF_BYTES, 64u, nowMs, &staCb);
                                                                if (!cnmLookedUp && wsta.auth_cnm.received) wifiLogAuthCnm(wsta);
                                                                if (!txPowerLookedUp && wsta.auth_tx_power.received) wifiLogAuthTxPower(wsta);
                                                                if (mbmcEvts != wsta.rx6_mbmc_evts) {
                                                                    kprintf("[XRING_MT6639] RX6 MBMC switch_done ok=%u bss=0x%02x band=0x%04x count=%u\n",
                                                                            static_cast<unsigned>(wsta.mbmc_switch_ok),
                                                                            static_cast<unsigned>(wsta.mbmc_bss_bitmap),
                                                                            static_cast<unsigned>(wsta.mbmc_band_bitmap),
                                                                            wsta.rx6_mbmc_evts);
                                                                }
                                                                if (bcnTo != wsta.rx6_bcn_timeout_evts) {
                                                                    kprintf("[XRING_MT6639] RX6 BEACON_TIMEOUT bss=%u reason=%u count=%u\n",
                                                                            static_cast<unsigned>(wsta.last_bcn_timeout_bss),
                                                                            static_cast<unsigned>(wsta.last_bcn_timeout_reason),
                                                                            wsta.rx6_bcn_timeout_evts);
                                                                }
                                                                if (cmdErrs != wsta.rx6_cmd_result_errs) {
                                                                    kprintf("[XRING_MT6639] RX6 CMD_RESULT ERR cid=0x%04x status=0x%x count=%u\n",
                                                                            static_cast<unsigned>(wsta.last_cmd_res_cid),
                                                                            wsta.last_cmd_res_status,
                                                                            wsta.rx6_cmd_result_errs);
                                                                }
                                                                if (oldCnmToken != wsta.conn_cnm_token) {
                                                                    kprintf("[XRING_MT6639] CNM CH_REQ seq=%u token=%u ch=%u band=%u hw=%u width=%u sco=%u s1=%u\n",
                                                                            wsta.conn_cnm_cmd_seq, wsta.conn_cnm_token,
                                                                            wsta.conn_channel, wsta.conn_band, wsta.conn_hw_band,
                                                                            wsta.conn_join_channel.width, wsta.conn_join_channel.sco,
                                                                            wsta.conn_join_channel.center1);
                                                                    wifiLogDma(mops, gPcie.wifiState, "join_req", wsta.conn_cnm_cmd_seq);
                                                                }
                                                                if (cnmResults != wsta.rx6_cnm_cmd_results) {
                                                                    kprintf("[XRING_MT6639] RX6 CNM CMD_RESULT seq=%u status=0x%x count=%u delta=%u\n",
                                                                            wsta.last_cnm_cmd_seq, wsta.last_cnm_cmd_status,
                                                                            wsta.rx6_cnm_cmd_results, wsta.rx6_cnm_cmd_results - cnmResults);
                                                                }
                                                                if (bssAbsence != wsta.rx6_bss_absence_evts) {
                                                                    kprintf("[XRING_MT6639] RX6 BSS_ABSENCE bss=%u absent=%u quota=%u state=%s count=%u delta=%u\n",
                                                                            wsta.last_bss_absence_index, wsta.last_bss_absent,
                                                                            wsta.last_bss_absence_quota, wifiConnStateName(wsta.conn_state),
                                                                            wsta.rx6_bss_absence_evts, wsta.rx6_bss_absence_evts - bssAbsence);
                                                                }
                                                                if (!cnmRetried && wsta.conn_cnm_retried) {
                                                                    kprintf("[XRING_MT6639] conn: CH_REQ fallback tok=%u ch=%u band=%u hw_band=%u rx6=%u(last=0x%02x,cnm_o=%u:%u,abs=%u)\n",
                                                                            static_cast<unsigned>(wsta.conn_cnm_token),
                                                                            static_cast<unsigned>(wsta.conn_channel),
                                                                            static_cast<unsigned>(wsta.conn_band),
                                                                            static_cast<unsigned>(wsta.conn_hw_band),
                                                                            wsta.rx6_evts_total,
                                                                            static_cast<unsigned>(wsta.last_rx6_eid),
                                                                            wsta.rx6_cnm_other_evts,
                                                                            static_cast<unsigned>(wsta.last_cnm_other_tag),
                                                                            wsta.rx6_bss_absence_evts);
                                                                }
                                                                if (grants != wsta.rx6_cnm_grants) {
                                                                    kprintf("[XRING_MT6639] RX6 CNM grant token=%u status=%u ch=%u hw=%u interval_ms=%u\n",
                                                                            wsta.last_cnm_token, wsta.last_cnm_status, wsta.last_cnm_channel,
                                                                            wsta.last_cnm_hw_band, wsta.last_cnm_interval_ms);
                                                                }
                                                                if (txDone != wsta.rx6_tx_done_evts &&
                                                                    (txDone < 32u || (txDone / 32u != wsta.rx6_tx_done_evts / 32u))) {
                                                                    kprintf("[XRING_MT6639] RX6 TX_DONE pid=%u widx=%u st=%u cnt=%u flush=%u sn=%u rate=0x%04x count=%u\n",
                                                                            wsta.last_tx_done_pid, wsta.last_tx_done_widx, wsta.last_tx_done_status,
                                                                            wsta.last_tx_done_cnt, wsta.last_tx_done_flush, wsta.last_tx_done_sn,
                                                                            wsta.last_tx_done_rate, wsta.rx6_tx_done_evts);
                                                                }
                                                                if (txDone != wsta.rx6_tx_done_evts &&
                                                                    (lastLoggedState == MT6639_CONN_AUTH_SENT || lastLoggedState == MT6639_CONN_SAE_COMMIT) &&
                                                                    wsta.last_tx_done_widx == MT6639_STA_AP_WLAN_IDX) {
                                                                    wifiLogAuthMib(&mops, "tx_done", wsta.last_cnm_hw_band,
                                                                                   wsta.last_cnm_token, wsta.last_tx_done_pid);
                                                                    wifiLogAuthPeer(&mops, wsta);
                                                                }
                                                                if (unknown != wsta.rx6_unhandled_evts &&
                                                                    (unknown < 16u || (unknown / 64u != wsta.rx6_unhandled_evts / 64u))) {
                                                                    kprintf("[XRING_MT6639] RX6 unhandled eid=0x%02x count=%u\n",
                                                                            wsta.last_rx6_unhandled_eid, wsta.rx6_unhandled_evts);
                                                                }
                                                                if (mgmt != wsta.rx_frames_other_mgmt &&
                                                                    (mgmt < 16u || wsta.last_mgmt_subtype == 11u || wsta.last_mgmt_subtype == 1u)) {
                                                                    const uint8_t *m = wsta.last_mgmt_source;
                                                                    kprintf("[XRING_MT6639] RX mgmt subtype=%u len=%u src=%02x:%02x:%02x:%02x:%02x:%02x count=%u\n",
                                                                            wsta.last_mgmt_subtype, wsta.last_mgmt_len, m[0], m[1], m[2],
                                                                            m[3], m[4], m[5], wsta.rx_frames_other_mgmt);
                                                                }
                                                                Mt6639ConnState curConn = gPcie.wifiSta->conn_state;
                                                                if (curConn != lastLoggedState) {
                                                                    if (curConn == MT6639_CONN_AUTH_SENT || curConn == MT6639_CONN_SAE_COMMIT) {
                                                                        wifiQueryAuthCnm(&mops, gPcie.wifiDmaVa, &gPcie.wifiState, gPcie.wifiSta);
                                                                        wifiQueryAuthTxPower(&mops, gPcie.wifiDmaVa, &gPcie.wifiState, gPcie.wifiSta);
                                                                    }
                                                                    if (lastLoggedState == MT6639_CONN_AUTH_SENT || lastLoggedState == MT6639_CONN_SAE_COMMIT) {
                                                                        kprintf("[XRING_MT6639] AUTH_BEACON token=%u ch=%u band=%u channel_beacons=%u target_beacons=%u target_span_ms=%llu\n",
                                                                                wsta.conn_cnm_token, wsta.conn_channel, wsta.conn_band,
                                                                                wsta.auth_channel_beacons, wsta.auth_target_beacons,
                                                                                static_cast<unsigned long long>(wsta.auth_last_target_beacon_ms -
                                                                                                                wsta.auth_first_target_beacon_ms));
                                                                    }
                                                                    const char *akmStr = gPcie.wifiSta->conn_use_sae
                                                                        ? (gPcie.wifiSta->conn_sae_h2e ? "sae-h2e" : "sae")
                                                                        : (gPcie.wifiSta->conn_is_wpa2 ? "psk" : "open");
                                                                    const uint32_t bwVal = gPcie.wifiSta->conn_granted_channel.width == 2u ? 160u
                                                                        : gPcie.wifiSta->conn_granted_channel.width == 1u ? 80u
                                                                        : (gPcie.wifiSta->conn_granted_channel.sco != 0u ? 40u : 20u);
                                                                    kprintf("[XRING_MT6639] conn: %s -> %s ch=%u(%uMHz) bw=%u nss=%u phy=0x%x akm=%s aid=%u ptk=%u gtk=%u(%u) igtk=%u(%u) akd=%u res=%d rsn=%u pm=%u dtim=%u\n",
                                                                            wifiConnStateName(lastLoggedState),
                                                                            wifiConnStateName(curConn),
                                                                            static_cast<unsigned>(gPcie.wifiSta->conn_channel),
                                                                            gPcie.wifiSta->conn_freq_mhz,
                                                                            bwVal,
                                                                            static_cast<unsigned>(gPcie.wifiSta->conn_nss),
                                                                            gPcie.wifiSta->conn_phy_mode,
                                                                            akmStr,
                                                                            static_cast<unsigned>(gPcie.wifiSta->conn_aid),
                                                                            gPcie.wifiSta->conn_ptk_installed ? 1u : 0u,
                                                                            gPcie.wifiSta->conn_gtk_installed ? 1u : 0u,
                                                                            static_cast<unsigned>(gPcie.wifiSta->conn_gtk_id),
                                                                            gPcie.wifiSta->conn_igtk_installed ? 1u : 0u,
                                                                            static_cast<unsigned>(gPcie.wifiSta->conn_igtk_id),
                                                                            gPcie.wifiSta->rx6_add_key_done_evts,
                                                                            gPcie.wifiSta->conn_last_result,
                                                                            static_cast<unsigned>(gPcie.wifiSta->conn_last_reason),
                                                                            gPcie.wifiSta->conn_pm_enabled ? 1u : 0u,
                                                                            static_cast<unsigned>(gPcie.wifiSta->conn_dtim_period));
                                                                    if (lastLoggedState == MT6639_CONN_WAIT_CH_GRANT && curConn == MT6639_CONN_IDLE) {
                                                                        kprintf("[XRING_MT6639] ch_grant_fail diag rx6=%u last_eid=0x%02x cnm_g=%u cnm_o=%u(tag=%u) abs=%u cmd=%u(err=%u) unhand=%u(0x%02x)\n",
                                                                                wsta.rx6_evts_total,
                                                                                static_cast<unsigned>(wsta.last_rx6_eid),
                                                                                wsta.rx6_cnm_grants, wsta.rx6_cnm_other_evts,
                                                                                static_cast<unsigned>(wsta.last_cnm_other_tag),
                                                                                wsta.rx6_bss_absence_evts,
                                                                                wsta.rx6_cmd_result_evts, wsta.rx6_cmd_result_errs,
                                                                                wsta.rx6_unhandled_evts,
                                                                                static_cast<unsigned>(wsta.last_rx6_unhandled_eid));
                                                                        wifiLogDma(mops, gPcie.wifiState, "join_timeout", wsta.conn_cnm_cmd_seq);
                                                                        wifiLogMcuAndEmiDiag(mops, "ch_grant_fail");
                                                                    } else if ((lastLoggedState == MT6639_CONN_AUTH_SENT ||
                                                                                lastLoggedState == MT6639_CONN_SAE_COMMIT ||
                                                                                lastLoggedState == MT6639_CONN_SAE_CONFIRM) &&
                                                                               curConn == MT6639_CONN_IDLE) {
                                                                        wifiLogMcuAndEmiDiag(mops, "auth_fail");
                                                                    }
                                                                    lastLoggedState = curConn;
                                                                }
                                                                bool isScanning = gPcie.wifiSta->scanning;
                                                                struct nw_wifi_events ev = gPcie.wifiEvents;
                                                                bool hasEv = gPcie.wifiHaveEvents;
                                                                __atomic_store_n(&gPcie.wifiLinkUp, (curConn == MT6639_CONN_UP) ? 1u : 0u, __ATOMIC_RELEASE);
                                                                if (timeouts != wsta.scans_timed_out) {
                                                                    kprintf("[XRING_MT6639] scan timeout seq=%u count=%u\n",
                                                                            wsta.scan_seq, wsta.scans_timed_out);
                                                                    wifiLogDma(mops, gPcie.wifiState, "scan_timeout", wsta.scan_seq);
                                                                    wifiLogMcuAndEmiDiag(mops, "scan_timeout");
                                                                } else if (scanDone) {
                                                                    wifiLogScanSummary(*gPcie.wifiSta, gPcie.wifiState);
                                                                    wifiLogDma(mops, gPcie.wifiState, "scan_done", wsta.last_scan_done_seq);
                                                                }
                                                                if (curConn == MT6639_CONN_UP &&
                                                                    (lastDiagMs == 0ULL || nowMs >= lastDiagMs + 5000ULL)) {
                                                                    lastDiagMs = nowMs;
                                                                    wifiLogLinkDiag(&mops, gPcie.wifiState, wsta);
                                                                } else if (curConn != MT6639_CONN_UP) {
                                                                    lastDiagMs = 0ULL;
                                                                }
                                                                lck_mtx_unlock(gPcie.wifiLock);

                                                                cachedEv = ev;
                                                                cachedHasEv = hasEv;

                                                                /* Deliver slow-path RX & control callbacks OUTSIDE wifiLock */
                                                                if (rxBatch->count > 0u && hasEv && ev.rx) {
                                                                    for (uint32_t r = 0u; r < rxBatch->count; ++r) {
                                                                        ev.rx(rxBatch->frames[r], rxBatch->lens[r]);
                                                                    }
                                                                    if (ev.rx_flush) ev.rx_flush();
                                                                }
                                                                if ((scanDone || scanCancelled || scanForceDone) && hasEv && ev.scan_done) {
                                                                    ev.scan_done();
                                                                }
                                                                if (rxBatch->hasConnDone && hasEv && ev.connect_done) {
                                                                    ev.connect_done(rxBatch->connDoneResult);
                                                                }
                                                                if (rxBatch->hasLinkLost && hasEv && ev.link_lost) {
                                                                    ev.link_lost(rxBatch->linkLostReason);
                                                                }

                                                                /* Step D: NAPI active budget + interruptible IOLockSleepDeadline */
                                                                const uint32_t workDone = txSubmitted + rx4Fast + rxBatch->count;
                                                                const bool woken = (__atomic_exchange_n(&gPcie.wifiWakeFlag, 0u, __ATOMIC_ACQ_REL) != 0u);
                                                                if (workDone > 0u) {
                                                                    lastTrafficUs = wifiNowUs();
                                                                    activeTurns++;
                                                                    if ((activeTurns & 63u) == 0u) {
                                                                        thread_yield_to_preemption();
                                                                    }
                                                                    continue;
                                                                }
                                                                activeTurns = 0u;
                                                                if (woken) {
                                                                    continue;
                                                                }
                                                                const uint64_t nowUs = wifiNowUs();
                                                                const uint64_t idleUs = (lastTrafficUs != 0ULL && nowUs >= lastTrafficUs)
                                                                    ? (nowUs - lastTrafficUs) : 1000000ULL;
                                                                if (curConn == MT6639_CONN_UP && idleUs < 2000ULL) {
                                                                    IODelay(25u);
                                                                    continue;
                                                                }
                                                                uint32_t sleepUs = 25000u;
                                                                if (curConn == MT6639_CONN_UP && idleUs < 20000ULL) sleepUs = 200u;
                                                                else if (curConn == MT6639_CONN_UP && idleUs < 200000ULL) sleepUs = 1000u;
                                                                else if (curConn != MT6639_CONN_IDLE && curConn != MT6639_CONN_UP) sleepUs = 1000u;
                                                                else if (curConn == MT6639_CONN_UP || isScanning) sleepUs = 5000u;

                                                                if (gPcie.wifiWakeLock) {
                                                                    IOLockLock(gPcie.wifiWakeLock);
                                                                    __atomic_store_n(&gPcie.wifiSleeping, 1u, __ATOMIC_SEQ_CST);
                                                                    if (__atomic_exchange_n(&gPcie.wifiWakeFlag, 0u, __ATOMIC_SEQ_CST) == 0u) {
                                                                        uint64_t deadline = 0ULL;
                                                                        clock_interval_to_deadline(sleepUs, kMicrosecondScale, &deadline);
                                                                        (void)IOLockSleepDeadline(gPcie.wifiWakeLock, &gPcie.wifiWakeEvent, deadline, THREAD_UNINT);
                                                                    }
                                                                    __atomic_store_n(&gPcie.wifiSleeping, 0u, __ATOMIC_RELEASE);
                                                                    IOLockUnlock(gPcie.wifiWakeLock);
                                                                } else {
                                                                    IOSleep(sleepUs >= 1000u ? (sleepUs / 1000u) : 1u);
                                                                }
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    if (patchBuf) violin_wifi_fw_free(patchBuf, patchLen);
                                    if (ramBuf) violin_wifi_fw_free(ramBuf, ramLen);
                                }
                            }
                        }
                    } else {
                        kprintf("[XRING_MT6639] FAIL: DMA segment invalid pa=0x%llx len=%llu\n",
                                static_cast<unsigned long long>(gPcie.wifiDmaPa),
                                static_cast<unsigned long long>(segLen));
                    }
                } else {
                    kprintf("[XRING_MT6639] FAIL: IOBufferMemoryDescriptor alloc/prepare failed\n");
                }
            }

            xring_pcie1_stats[3] = ((ws.stage & 0xFFu) << 24u)
                                 | ((ws.tx_dma_done ? 1u : 0u) << 16u)
                                 | ((ws.rx_evt_done ? 1u : 0u) << 17u)
                                 | ((ws.rom_reg_matched ? 1u : 0u) << 18u)
                                 | ((ws.patch_done ? 1u : 0u) << 19u)
                                 | ((ws.ram_done ? 1u : 0u) << 20u)
                                 | ((ws.fw_ready ? 1u : 0u) << 21u)
                                 | ((ws.cap_v2_ok ? 1u : 0u) << 22u)
                                 | (ws.romcode_idx & 0xFFFFu);
        }
    }

    gPcie.done = true;
    thread_terminate(current_thread());
}

} // namespace

extern "C" void xring_pcie1_boot_init(void)
{
    if (gPcie.started) return;
    uint32_t en = 0u;
    if (!PE_parse_boot_argn("xring-pcie", &en, sizeof(en)) || en == 0u) {
        return;
    }
    uint32_t isQemu = 0u;
    (void)PE_parse_boot_argn("violin_qemu", &isQemu, sizeof(isQemu));
    if (isQemu != 0u) {
        xring_pcie1_stats[0] = 0x00FF0000u; /* QEMU standby */
        kprintf("[XRING_PCIE1] PASS: QEMU standby (skipping PCIe1/MT6639 hardware MMIO)\n");
        gPcie.started = true;
        gPcie.done = true;
        return;
    }

    gPcie.started = true;
    thread_t thr = nullptr;
    if (kernel_thread_start(pcieBringUpThread, nullptr, &thr) == KERN_SUCCESS) {
        thread_deallocate(thr);
        kprintf("[XRING_PCIE1] started PCIe1 (Wi-Fi MT6639) bring-up thread\n");
    } else {
        gPcie.started = false;
        kprintf("[XRING_PCIE1] FAIL: kernel_thread_start failed\n");
    }
}

extern "C" void xring_pcie1_format_status(char *buf, size_t cap)
{
    if (!buf || cap == 0u) return;
    const auto &st = gPcie.state;
    snprintf(buf, cap,
             "[VIOLIN_USB_CMD] pcie1 att=%u stg=%u err=%d pll=0x%x phy=0x%x ltssm=0x%x Gen%u x%u smmu_byp=%u ep=%04x:%04x cls=0x%08x bar0=0x%llx(0x%llx) s0=0x%08x\r\n",
             gPcie.attempt, st.stage, st.last_error, st.pll_lock_reg,
             st.phy_status_reg, st.ltssm_state, st.link_speed, st.link_width,
             st.smmu_bypassed ? 1u : 0u,
             st.ep_vid_did & 0xFFFFu, (st.ep_vid_did >> 16u) & 0xFFFFu,
             st.ep_class_rev,
             static_cast<unsigned long long>(st.bars[0].assigned_pa),
             static_cast<unsigned long long>(st.bars[0].size),
             st.bar0_sample[0]);
}

extern "C" void xring_wifi_format_status(char *buf, size_t cap)
{
    if (!buf || cap == 0u) return;
    const auto &ws = gPcie.wifiState;
    const Mt6639StaState *sta = gPcie.wifiSta;
    snprintf(buf, cap,
             "[VIOLIN_USB_CMD] mt6639 stg=%u err=%d sta=%u(en0=%u) conn=%s(ch=%u,aid=%u,ptk=%u,gtk=%u,res=%d) scans=%u/%u bss=%u tx0=%u mgmt=%u eapol=%u/%u eth=(tx=%u,rx=%u) rx=(%u,%u,%u,%u)\r\n",
             ws.stage, ws.last_error,
             (sta && sta->activated) ? 1u : 0u, gPcie.wifiNetStarted ? 1u : 0u,
             sta ? wifiConnStateName(sta->conn_state) : "OFF",
             sta ? static_cast<unsigned>(sta->conn_channel) : 0u,
             sta ? static_cast<unsigned>(sta->conn_aid) : 0u,
             (sta && sta->conn_ptk_installed) ? 1u : 0u,
             (sta && sta->conn_gtk_installed) ? 1u : 0u,
             sta ? sta->conn_last_result : 0,
             sta ? sta->scans_started : 0u, sta ? sta->scans_done : 0u, sta ? sta->bss_count : 0u,
             ws.tx0_pkts, sta ? sta->tx_mgmt_sent : 0u,
             sta ? sta->tx_eapol_sent : 0u, sta ? sta->rx_frames_eapol : 0u,
             sta ? sta->tx_data_sent : 0u, sta ? sta->rx_frames_eth_delivered : 0u,
             ws.rx4_pkts, ws.rx5_pkts, ws.rx6_pkts, ws.rx7_pkts);
}

extern "C" int xring_wifi_trigger_scan(void)
{
    return nw_wifi_scan(nullptr, 0u);
}

extern "C" int xring_wifi_join(const char *ssid, const char *pass)
{
    if (!ssid || ssid[0] == '\0') return -EINVAL;
    size_t slen = strlen(ssid);
    size_t plen = (pass && pass[0] != '\0') ? strlen(pass) : 0u;
    return nw_wifi_connect(reinterpret_cast<const uint8_t *>(ssid), slen, nullptr,
                           plen > 0u ? pass : nullptr, plen);
}

extern "C" int xring_wifi_join_open(const char *ssid, const uint8_t bssid[6])
{
    if (!gPcie.wifiLock || !gPcie.wifiSta || !gPcie.wifiSta->activated) return -ENODEV;
    const auto *name = reinterpret_cast<const uint8_t *>(ssid);
    size_t len = strlen(ssid);
    if (len == 0u || len > 32u) return -EINVAL;
    lck_mtx_lock(gPcie.wifiLock);
    const auto *e = mt6639_sta_find_bss(gPcie.wifiSta, nullptr, 0u, bssid, true);
    const bool found = e && e->ssid_len == len && memcmp(e->ssid, name, len) == 0 && e->sec_flags == 0u;
    if (found) {
        unsigned htPrimary = 0u, htSco = 0u, ht40 = 0u, vhtWidth = 0u, vhtSeg1 = 0u, vhtSeg2 = 0u;
        for (size_t offset = 0u; offset + 2u <= e->ie_len;) {
            const uint8_t *ie = e->ie + offset;
            const size_t size = 2u + ie[1];
            if (size > e->ie_len - offset) break;
            if (ie[0] == 61u && ie[1] >= 22u) {
                htPrimary = ie[2];
                htSco = ie[3] & 3u;
                ht40 = (ie[3] >> 2u) & 1u;
            }
            if (ie[0] == 192u && ie[1] >= 5u) {
                vhtWidth = ie[2];
                vhtSeg1 = ie[3];
                vhtSeg2 = ie[4];
            }
            offset += size;
        }
        kprintf("[XRING_MT6639] open target ch=%u band=%u ht_primary=%u ht_sco=%u ht_40=%u vht_width=%u vht_s1=%u vht_s2=%u\n",
                e->channel, e->band, htPrimary, htSco, ht40, vhtWidth, vhtSeg1, vhtSeg2);
        kprintf("[XRING_MT6639] open target probe_to_sta_seq=%u last_scan_done_seq=%u\n",
                e->last_direct_probe_scan, gPcie.wifiSta->last_scan_done_seq);
    }
    lck_mtx_unlock(gPcie.wifiLock);
    if (!found) return -ENOENT;
    return nw_wifi_connect(name, len, bssid, nullptr, 0u);
}

extern "C" void xring_wifi_leave(void)
{
    nw_wifi_disconnect();
}

extern "C" void xring_wifi_format_list(char *buf, size_t cap)
{
    if (!buf || cap == 0u) return;
    if (!gPcie.wifiLock || !gPcie.wifiSta || !gPcie.wifiSta->activated) {
        snprintf(buf, cap, "[VIOLIN_USB_CMD] wifi not active (stg=%u err=%d)\r\n",
                 gPcie.wifiState.stage, gPcie.wifiState.last_error);
        return;
    }
    uint64_t now = wifiNowMs();
    lck_mtx_lock(gPcie.wifiLock);
    const auto &sta = *gPcie.wifiSta;
    const auto &hw = gPcie.wifiState;
    size_t pos = static_cast<size_t>(snprintf(
        buf, cap,
        "[VIOLIN_USB_CMD] wifi.list bss=%u scanning=%u scans=%u/%u rx4=%u rx5=%u rx6=%u bcn=%u prb=%u\r\n",
        sta.bss_count, sta.scanning ? 1u : 0u, sta.scans_started, sta.scans_done,
        hw.rx4_pkts, hw.rx5_pkts, hw.rx6_pkts, sta.rx_frames_beacons, sta.rx_frames_probes));
    for (uint32_t i = 0u; i < sta.bss_count && pos + 96u < cap; ++i) {
        const auto &e = sta.bss[i];
        char ssidStr[36];
        uint32_t n = (e.ssid_len < 32u) ? e.ssid_len : 32u;
        for (uint32_t k = 0u; k < n; ++k) {
            uint8_t c = e.ssid[k];
            ssidStr[k] = (c >= 0x20u && c <= 0x7Eu) ? static_cast<char>(c) : '?';
        }
        ssidStr[n] = '\0';
        const char *sec = (e.sec_flags & MT6639_SEC_WPA3) ? "WPA3" :
                          (e.sec_flags & MT6639_SEC_WPA2) ? "WPA2" :
                          (e.sec_flags & MT6639_SEC_WPA)  ? "WPA"  :
                          (e.sec_flags & MT6639_SEC_PRIVACY) ? "WEP" : "OPEN";
        uint32_t ageMs = (now >= e.last_seen_ms) ? static_cast<uint32_t>(now - e.last_seen_ms) : 0u;
        int w = snprintf(buf + pos, cap - pos,
                         "  [%02u] %02x:%02x:%02x:%02x:%02x:%02x ch=%-3u %4uMHz %4ddBm %-4s age=%us \"%s\"\r\n",
                         i, e.bssid[0], e.bssid[1], e.bssid[2], e.bssid[3], e.bssid[4], e.bssid[5],
                         static_cast<unsigned>(e.channel), e.freq_mhz,
                         static_cast<int>(e.signal_dbm), sec, ageMs / 1000u,
                         n > 0u ? ssidStr : "<hidden>");
        if (w <= 0) break;
        pos += static_cast<size_t>(w);
    }
    lck_mtx_unlock(gPcie.wifiLock);
}

/* =========================================================================
 * UniXNU nw_abi.h & XringWifiNet.cpp Backend Implementation
 * ========================================================================= */
extern "C" void native_wifi_logf(int level, const char *fmt, ...)
{
    (void)level;
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    kprintf("[XRING_WIFI] %s\n", line);
}

extern "C" int sheng_wifi_file(const char *name, const uint8_t **data, size_t *size)
{
    (void)name;
    if (data) *data = nullptr;
    if (size) *size = 0u;
    return -1;
}

extern "C" void sheng_wifi_wake(void)
{
    __atomic_store_n(&gPcie.wifiWakeFlag, 1u, __ATOMIC_SEQ_CST);
    if (gPcie.wifiWakeLock && __atomic_load_n(&gPcie.wifiSleeping, __ATOMIC_SEQ_CST) != 0u) {
        IOLockLock(gPcie.wifiWakeLock);
        IOLockWakeup(gPcie.wifiWakeLock, &gPcie.wifiWakeEvent, true);
        IOLockUnlock(gPcie.wifiWakeLock);
    }
}

extern "C" int boot_kthread_report(const char *name, char *out, unsigned size)
{
    (void)name;
    if (out && size > 0u) out[0] = '\0';
    return -1;
}

extern "C" unsigned boot_cpu_kick(char *out, unsigned size)
{
    if (out && size > 0u) out[0] = '\0';
    return 0u;
}

extern "C" void nw_wifi_set_events(const struct nw_wifi_events *ev)
{
    if (!gPcie.wifiLock) {
        if (ev) { gPcie.wifiEvents = *ev; gPcie.wifiHaveEvents = true; }
        else { memset(&gPcie.wifiEvents, 0, sizeof(gPcie.wifiEvents)); gPcie.wifiHaveEvents = false; }
        return;
    }
    lck_mtx_lock(gPcie.wifiLock);
    if (ev) { gPcie.wifiEvents = *ev; gPcie.wifiHaveEvents = true; }
    else { memset(&gPcie.wifiEvents, 0, sizeof(gPcie.wifiEvents)); gPcie.wifiHaveEvents = false; }
    lck_mtx_unlock(gPcie.wifiLock);
}

extern "C" int nw_wifi_scan_frequencies(const uint8_t *ssid, size_t len, const uint32_t *mhz, size_t count)
{
    if (count > NW_WIFI_SCAN_FREQUENCIES_MAX) return -EINVAL;
    if (!gPcie.wifiLock || !gPcie.wifiSta || !gPcie.wifiSta->activated) return -ENODEV;
    lck_mtx_lock(gPcie.wifiLock);
    gPcie.reqScanSsidLen = (ssid && len > 0u && len <= 32u) ? static_cast<uint8_t>(len) : 0u;
    if (gPcie.reqScanSsidLen > 0u) memcpy(gPcie.reqScanSsid, ssid, gPcie.reqScanSsidLen);
    gPcie.reqScanFreqCount = (mhz && count > 0u) ? static_cast<uint32_t>(count) : 0u;
    if (gPcie.reqScanFreqCount > 0u) memcpy(gPcie.reqScanFreqs, mhz, gPcie.reqScanFreqCount * sizeof(uint32_t));
    gPcie.reqScan = true;
    lck_mtx_unlock(gPcie.wifiLock);
    sheng_wifi_wake();
    return 0;
}

extern "C" int nw_wifi_scan(const uint8_t *ssid, size_t len)
{
    return nw_wifi_scan_frequencies(ssid, len, nullptr, 0u);
}

extern "C" int nw_wifi_bss_count(void)
{
    if (!gPcie.wifiLock || !gPcie.wifiSta) return 0;
    lck_mtx_lock(gPcie.wifiLock);
    int n = static_cast<int>(gPcie.wifiSta->bss_count);
    lck_mtx_unlock(gPcie.wifiLock);
    return n;
}

extern "C" int nw_wifi_bss_get(int i, struct nw_bss_info *out)
{
    if (!out || i < 0 || !gPcie.wifiLock || !gPcie.wifiSta) return -EINVAL;
    uint64_t now = wifiNowMs();
    lck_mtx_lock(gPcie.wifiLock);
    if (static_cast<uint32_t>(i) >= gPcie.wifiSta->bss_count || !gPcie.wifiSta->bss[i].valid) {
        lck_mtx_unlock(gPcie.wifiLock);
        return -ENOENT;
    }
    const auto &e = gPcie.wifiSta->bss[i];
    memset(out, 0, sizeof(*out));
    memcpy(out->bssid, e.bssid, 6u);
    out->ssid_len = e.ssid_len;
    if (e.ssid_len > 0u) memcpy(out->ssid, e.ssid, e.ssid_len);
    out->freq_mhz = e.freq_mhz;
    out->signal_dbm = e.signal_dbm;
    out->caps = e.caps;
    out->beacon_int = e.beacon_int;
    out->age_ms = (now >= e.last_seen_ms) ? static_cast<uint32_t>(now - e.last_seen_ms) : 0u;
    if (gPcie.wifiSta->conn_state >= MT6639_CONN_ASSOC_SENT &&
        memcmp(e.bssid, gPcie.wifiSta->conn_bssid, 6u) == 0) {
        out->age_ms = 0u;
    }
    out->ie_len = (e.ie_len <= sizeof(out->ie)) ? e.ie_len : static_cast<uint16_t>(sizeof(out->ie));
    if (out->ie_len > 0u) memcpy(out->ie, e.ie, out->ie_len);
    lck_mtx_unlock(gPcie.wifiLock);
    return 0;
}

extern "C" int nw_wifi_connect(const uint8_t *ssid, size_t len, const uint8_t *bssid, const char *pass, size_t plen)
{
    if (!gPcie.wifiLock || !gPcie.wifiSta || !gPcie.wifiSta->activated) return -ENODEV;
    if (len > 32u || plen > 64u) return -EINVAL;
    if (len == 0u && (!bssid || mt6639_mac_is_zero(bssid))) return -EINVAL;

    lck_mtx_lock(gPcie.wifiLock);
    gPcie.reqConnSsidLen = static_cast<uint8_t>(len);
    memset(gPcie.reqConnSsid, 0, sizeof(gPcie.reqConnSsid));
    if (ssid && len > 0u) memcpy(gPcie.reqConnSsid, ssid, len);
    gPcie.reqConnHasBssid = (bssid && !mt6639_mac_is_zero(bssid));
    if (gPcie.reqConnHasBssid) memcpy(gPcie.reqConnBssid, bssid, 6u);
    else memset(gPcie.reqConnBssid, 0, 6u);
    gPcie.reqConnPassLen = static_cast<uint8_t>(plen);
    memset(gPcie.reqConnPass, 0, sizeof(gPcie.reqConnPass));
    if (pass && plen > 0u) memcpy(gPcie.reqConnPass, pass, plen);
    gPcie.reqDisconnect = false;
    gPcie.reqConnect = true;
    lck_mtx_unlock(gPcie.wifiLock);
    sheng_wifi_wake();
    return 0;
}

extern "C" void nw_wifi_disconnect(void)
{
    if (!gPcie.wifiLock) return;
    lck_mtx_lock(gPcie.wifiLock);
    gPcie.reqConnect = false;
    gPcie.reqDisconnect = true;
    lck_mtx_unlock(gPcie.wifiLock);
    sheng_wifi_wake();
}

extern "C" void nw_wifi_power(int enabled)
{
    if (!gPcie.wifiLock) return;
    lck_mtx_lock(gPcie.wifiLock);
    gPcie.reqPowerChange = true;
    gPcie.reqPowerVal = (enabled != 0);
    lck_mtx_unlock(gPcie.wifiLock);
    sheng_wifi_wake();
}

extern "C" int nw_wifi_tx(const uint8_t *eth, size_t len)
{
    if (!eth || len < 14u || len > kWifiMaxEthLen) return -EINVAL;
    if (!gPcie.wifiTxLock || !gPcie.wifiTxQ || __atomic_load_n(&gPcie.wifiLinkUp, __ATOMIC_ACQUIRE) == 0u) {
        return -ENETDOWN;
    }
    void *copyBuf = IOMalloc(len);
    if (!copyBuf) return -ENOBUFS;
    memcpy(copyBuf, eth, len);

    lck_mtx_lock(gPcie.wifiTxLock);
    if (__atomic_load_n(&gPcie.wifiLinkUp, __ATOMIC_ACQUIRE) == 0u) {
        lck_mtx_unlock(gPcie.wifiTxLock);
        IOFree(copyBuf, len);
        return -ENETDOWN;
    }
    uint32_t next = (gPcie.wifiTxQ->head + 1u) % kWifiTxQueueCap;
    if (next == gPcie.wifiTxQ->tail) {
        gPcie.wifiTxQ->dropped++;
        lck_mtx_unlock(gPcie.wifiTxLock);
        IOFree(copyBuf, len);
        return -ENOBUFS;
    }
    WifiTxSlot &sl = gPcie.wifiTxQ->slots[gPcie.wifiTxQ->head];
    sl.ctx = copyBuf;
    sl.reader = nullptr;
    sl.releaseFn = nullptr;
    sl.len = static_cast<uint16_t>(len);
    gPcie.wifiTxQ->head = next;
    lck_mtx_unlock(gPcie.wifiTxLock);
    sheng_wifi_wake();
    return 0;
}

extern "C" int nw_wifi_tx_packet(void *context, size_t length, nw_packet_reader reader, void (*release)(void *))
{
    if (!reader || length < 14u || length > kWifiMaxEthLen) return -EINVAL;
    if (!gPcie.wifiTxLock || !gPcie.wifiTxQ || __atomic_load_n(&gPcie.wifiLinkUp, __ATOMIC_ACQUIRE) == 0u) {
        return -ENETDOWN;
    }

    lck_mtx_lock(gPcie.wifiTxLock);
    if (__atomic_load_n(&gPcie.wifiLinkUp, __ATOMIC_ACQUIRE) == 0u) {
        lck_mtx_unlock(gPcie.wifiTxLock);
        return -ENETDOWN;
    }
    uint32_t next = (gPcie.wifiTxQ->head + 1u) % kWifiTxQueueCap;
    if (next == gPcie.wifiTxQ->tail) {
        gPcie.wifiTxQ->dropped++;
        lck_mtx_unlock(gPcie.wifiTxLock);
        return -ENOBUFS;
    }
    WifiTxSlot &sl = gPcie.wifiTxQ->slots[gPcie.wifiTxQ->head];
    sl.ctx = context;
    sl.reader = reader;
    sl.releaseFn = release;
    sl.len = static_cast<uint16_t>(length);
    gPcie.wifiTxQ->head = next;
    lck_mtx_unlock(gPcie.wifiTxLock);
    sheng_wifi_wake();
    return 0;
}

extern "C" void nw_wifi_status_get(struct nw_wifi_status *st)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    memcpy(st->mac, gPcie.wifiMac, 6u);
    st->channels = mt6639_has_6g_rf_path(&gPcie.wifiState) ? 37u : 22u;
    if (!gPcie.wifiLock || !gPcie.wifiSta) {
        st->state = NW_STA_OFF;
        return;
    }
    lck_mtx_lock(gPcie.wifiLock);
    const auto &s = *gPcie.wifiSta;
    st->result = s.conn_last_result;
    if (!s.activated || !s.radio_on) {
        st->state = NW_STA_OFF;
    } else if (s.conn_state == MT6639_CONN_UP) {
        st->state = NW_STA_UP;
        memcpy(st->bssid, s.conn_bssid, 6u);
        st->ssid_len = s.conn_ssid_len;
        if (s.conn_ssid_len > 0u) memcpy(st->ssid, s.conn_ssid, s.conn_ssid_len);
        st->freq_mhz = s.conn_freq_mhz;
        st->signal_dbm = s.conn_signal_dbm;
        st->tx_rate_100kbps = s.conn_tx_rate_100kbps ? s.conn_tx_rate_100kbps : 650u;
        st->phy_mode = s.conn_phy_mode;
        st->bw_mhz = s.conn_bw_mhz ? s.conn_bw_mhz : 20u;
        st->auth_upper = s.conn_use_sae ? NW_WIFI_AUTH_WPA3_SAE
                                        : (s.conn_is_wpa2 ? NW_WIFI_AUTH_WPA2_PSK : NW_WIFI_AUTH_NONE);
    } else if (s.conn_state == MT6639_CONN_EAPOL_M1 || s.conn_state == MT6639_CONN_EAPOL_M3) {
        st->state = NW_STA_KEYS;
        memcpy(st->bssid, s.conn_bssid, 6u);
        st->ssid_len = s.conn_ssid_len;
        if (s.conn_ssid_len > 0u) memcpy(st->ssid, s.conn_ssid, s.conn_ssid_len);
        st->freq_mhz = s.conn_freq_mhz;
        st->signal_dbm = s.conn_signal_dbm;
    } else if (s.conn_state == MT6639_CONN_ASSOC_SENT) {
        st->state = NW_STA_ASSOC;
        memcpy(st->bssid, s.conn_bssid, 6u);
        st->ssid_len = s.conn_ssid_len;
        if (s.conn_ssid_len > 0u) memcpy(st->ssid, s.conn_ssid, s.conn_ssid_len);
        st->freq_mhz = s.conn_freq_mhz;
        st->signal_dbm = s.conn_signal_dbm;
    } else if (s.conn_state == MT6639_CONN_AUTH_SENT ||
               s.conn_state == MT6639_CONN_SAE_COMMIT ||
               s.conn_state == MT6639_CONN_SAE_CONFIRM) {
        st->state = NW_STA_AUTH;
        memcpy(st->bssid, s.conn_bssid, 6u);
        st->freq_mhz = s.conn_freq_mhz;
    } else if (s.scanning || s.conn_state == MT6639_CONN_SCANNING_TARGET ||
               s.conn_state == MT6639_CONN_WAIT_CH_GRANT) {
        st->state = NW_STA_SCANNING;
    } else {
        st->state = NW_STA_IDLE;
    }
    lck_mtx_unlock(gPcie.wifiLock);
}

extern "C" void nw_wifi_tx_reasons(char *text, int size)
{
    if (!text || size <= 0) return;
    const Mt6639StaState *sta = gPcie.wifiSta;
    snprintf(text, static_cast<size_t>(size), "tx0=%u data=%u err=%u drop=%u rx4=%u eth=%u fast=%u k=%u/%u sp=%u",
             gPcie.wifiState.tx0_pkts, sta ? sta->tx_data_sent : 0u, sta ? sta->tx_data_err : 0u,
             gPcie.wifiTxQ ? gPcie.wifiTxQ->dropped : 0u,
             gPcie.wifiState.rx4_pkts, sta ? sta->rx_frames_eth_delivered : 0u,
             gPcie.wifiRxFastEth, gPcie.wifiTxKicks, gPcie.wifiRxKicks,
             gPcie.wifiSplitDma ? 1u : 0u);
}

extern "C" void nw_wifi_link_state(char *text, int size)
{
    if (!text || size <= 0) return;
    const Mt6639StaState *sta = gPcie.wifiSta;
    snprintf(text, static_cast<size_t>(size), "mt6639 %s ch=%u aid=%u ptk=%u gtk=%u",
             sta ? wifiConnStateName(sta->conn_state) : "OFF",
             sta ? static_cast<unsigned>(sta->conn_channel) : 0u,
             sta ? static_cast<unsigned>(sta->conn_aid) : 0u,
             (sta && sta->conn_ptk_installed) ? 1u : 0u,
             (sta && sta->conn_gtk_installed) ? 1u : 0u);
}

extern "C" void nw_wifi_buffer_stats_get(struct nw_buffer_stats *out)
{
    if (out) memset(out, 0, sizeof(*out));
}

extern "C" void nw_wifi_control_stats_get(struct nw_control_stats *stats)
{
    if (stats) memset(stats, 0, sizeof(*stats));
}
