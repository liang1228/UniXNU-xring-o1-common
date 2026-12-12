// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringBtUart.cpp — XNU RELEASE arm64e Kernel Driver for MT6639 Bluetooth
 * over XRING O1 dwuart3@EC118000 (UART3_4) with connv3 Wi-Fi 7 Co-Existence
 * Arbiter and iPadOS 27 (24A446) `com.apple.uart.sk.bluetooth` Control Socket.
 *
 * Hard Constraints & Red Lines Respected:
 *   - ZERO new OSMetaClass subclasses (+0 bytes __DATA_CONST, 0 new PAC vtables,
 *     0 __mod_init_func entries, preserves __DATA_CONST <= 97 pages ceiling).
 *   - Runtime-gated via `violin_knob_bt_enable` (default 0) + `violin_qemu=1`
 *     standby bypass -> ZERO boot-time MMIO writes on either QEMU or hardware.
 *   - HARD RED LINE: NEVER writes or toggles PAD_GPIO_114 (BT_RST), PAD_GPIO_115
 *     (EP_PMIC_EN), PAD_GPIO_113 (WF_RST), or clk_32k_o2 while PCIe1 Wi-Fi 7 is
 *     bringing up or active (live-synced against xring_pcie1_stats & EXT_PORTA).
 *   - PERI_CRG (0xEC001000), PERI_IOM (0xEC130000), PERIR_IOC (0xEC139000)
 *     mappings are strictly capped to 0x0800 (non-secure EL1 window only).
 *   - Direct physical dw_gpio4@EC128080 bank+bit addressing (avoids XringGpio's
 *     32-pins/bank assumption broken by 17-pin gpio2@E000C100).
 */

#include "XringConnv3ArbiterCore.h"
#include "XringBtUartCore.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <stdint.h>
#include <stddef.h>

extern "C" {
void kprintf(const char *fmt, ...);
int xring_pmic_enable_clk32k_o2(uint8_t *outBefore, uint8_t *outAfter);
extern volatile uint32_t xring_pcie1_stats[4];

/* Plugin exports (violin-driver-plugin-v1) */
volatile uint32_t violin_knob_bt_enable = 0u;
volatile uint32_t xring_bt_selftest_ok = 0u;

int    xring_bt_boot_init(void);
int    xring_bt_selftest(uint32_t *passed_out);
int    xring_bt_apply_runtime_knob(void);
size_t xring_bt_format_diag(char *out, size_t cap);

/* Shared connv3 Wi-Fi/BT Co-Existence Arbiter C API */
int      xring_connv3_wifi_notify_state(uint32_t wifi_state);
int      xring_connv3_bt_acquire_safe(void);
int      xring_connv3_bt_release_safe(void);
uint32_t xring_connv3_get_state(uint32_t *out_ref_mask, uint32_t *out_gpio_writes);
}

namespace {

enum XrBtMmioBlk : uint32_t {
    kBlkPeriCrg = 0u,
    kBlkPeriIom = 1u,
    kBlkPerirIoc = 2u,
    kBlkDwUart3 = 3u,
    kBlkGpioPage = 4u,
    kBlkCount = 5u,
};

struct XringBtDriverCtx {
    IOLock          *lock;
    IOMemoryMap     *maps[kBlkCount];
    uintptr_t        bases[kBlkCount];
    uint64_t         sizes[kBlkCount];
    uintptr_t        gpio4Base;

    XrConnv3Arbiter  arbiter;
    XrBtH4Parser     h4Parser;
    XrBtH4Frame      rxFrame;
    XrBtH4Parser     selftestH4;
    XrBtH4Frame      selftestFrame;
    XrBtUartIrqStats irqStats;

    kern_ctl_ref     ctlRef;
    uint32_t         ctlUnit;
    bool             ctlConnected;
    bool             ctlRegistered;

    bool             bootInited;
    bool             isQemu;
    bool             pcieBootEnabled;
    bool             mmioMapped;
    bool             uartReady;
    bool             active;
    uint32_t         operBaud;
    uint32_t         chipDetectedBaud;
    int32_t          lastError;
};

/* Strictly zero-initialized POD global -> ZERO __DATA,__mod_init_func entries */
static XringBtDriverCtx gBt = {};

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

bool mapSingleWindow(XrBtMmioBlk blk, uint64_t pa, uint64_t sz)
{
    if (gBt.maps[blk] != nullptr && gBt.bases[blk] != 0u) {
        return true;
    }
    IODeviceMemory *mem = IODeviceMemory::withRange(pa, sz);
    if (!mem) {
        return false;
    }
    IOMemoryMap *map = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    if (!map || !map->getVirtualAddress() || map->getLength() < sz) {
        OSSafeReleaseNULL(map);
        return false;
    }
    gBt.maps[blk] = map;
    gBt.bases[blk] = static_cast<uintptr_t>(map->getVirtualAddress());
    gBt.sizes[blk] = sz;
    return true;
}

bool ensureMmioMapped()
{
    if (gBt.mmioMapped) {
        return true;
    }
    /* Cap PERI_CRG, PERI_IOM, PERIR_IOC strictly to 0x0800 (NS window only) */
    if (!mapSingleWindow(kBlkPeriCrg,  XR_BT_PERI_CRG_PA,      XR_BT_NS_REG_LIMIT) ||
        !mapSingleWindow(kBlkPeriIom,  XR_BT_PERI_IOM_PA,      XR_BT_NS_REG_LIMIT) ||
        !mapSingleWindow(kBlkPerirIoc, XR_BT_PERIR_IOC_PA,     XR_BT_NS_REG_LIMIT) ||
        !mapSingleWindow(kBlkDwUart3,  XR_BT_UART_PA,          XR_BT_UART_SIZE)    ||
        !mapSingleWindow(kBlkGpioPage, XR_CONNV3_GPIO_PAGE_PA, 0x1000ULL)) {
        return false;
    }

    uintptr_t g4 = gBt.bases[kBlkGpioPage] + XR_CONNV3_GPIO4_PAGE_OFF;
    uint32_t ver = mmioRd32(g4 + XR_GPIO_REG_VER_ID);
    if (ver != XR_GPIO_VER_215A && ver != XR_GPIO_VER_214A) {
        kprintf("[XRING_BT] FAIL: unexpected dw_gpio4 ver=0x%08x\n", ver);
        return false;
    }
    gBt.gpio4Base = g4;
    gBt.mmioMapped = true;
    return true;
}

bool resolvePadToGpio4Bit(uint16_t padGpio, uint32_t *outBit)
{
    if (!outBit || gBt.gpio4Base == 0u) {
        return false;
    }
    switch (padGpio) {
    case XR_PAD_GPIO_WF_RST:     *outBit = XR_GPIO4_BIT_WF_RST;     return true;
    case XR_PAD_GPIO_BT_RST:     *outBit = XR_GPIO4_BIT_BT_RST;     return true;
    case XR_PAD_GPIO_EP_PMIC_EN: *outBit = XR_GPIO4_BIT_EP_PMIC_EN; return true;
    default:                     return false;
    }
}

bool hwGpioReadPin(void *, uint16_t padGpio, uint32_t *outVal)
{
    uint32_t bit = 0u;
    if (!outVal || !resolvePadToGpio4Bit(padGpio, &bit)) {
        return false;
    }
    *outVal = (mmioRd32(gBt.gpio4Base + XR_GPIO_REG_EXT_PORTA) >> bit) & 1u;
    return true;
}

bool hwGpioSetOutput(void *, uint16_t padGpio, bool high)
{
    uint32_t bit = 0u, drOff = 0u, drVal = 0u;
    if (!resolvePadToGpio4Bit(padGpio, &bit) ||
        !xr_connv3_encode_dw_gpio_dr(bit, high, &drOff, &drVal)) {
        return false;
    }
    mmioWr32(gBt.gpio4Base + drOff, drVal);
    uint32_t ddr = mmioRd32(gBt.gpio4Base + XR_GPIO_REG_DDR);
    mmioWr32(gBt.gpio4Base + XR_GPIO_REG_DDR, ddr | (1u << bit));
    return true;
}

bool hwGpioSetInputPd(void *, uint16_t padGpio)
{
    uint32_t bit = 0u, drOff = 0u, drVal = 0u;
    if (!resolvePadToGpio4Bit(padGpio, &bit) ||
        !xr_connv3_encode_dw_gpio_dr(bit, false, &drOff, &drVal)) {
        return false;
    }
    mmioWr32(gBt.gpio4Base + drOff, drVal);
    uint32_t ddr = mmioRd32(gBt.gpio4Base + XR_GPIO_REG_DDR);
    mmioWr32(gBt.gpio4Base + XR_GPIO_REG_DDR, ddr & ~(1u << bit));
    return true;
}

int hwClk32kSet(void *, bool enable)
{
    if (!enable) {
        /* Safe no-op on standalone release until explicit PMIC off path is needed */
        return 0;
    }
    uint8_t before = 0u, after = 0u;
    return xring_pmic_enable_clk32k_o2(&before, &after);
}

void hwDelayUs(void *, uint32_t us)
{
    if (us >= 2000u) {
        IOSleep(us / 1000u);
        uint32_t rem = us % 1000u;
        if (rem > 0u) IODelay(rem);
    } else if (us > 0u) {
        IODelay(us);
    }
}

XrConnv3WifiState probeLiveWifiState()
{
    uint32_t s0 = __atomic_load_n(&xring_pcie1_stats[0], __ATOMIC_ACQUIRE);
    uint32_t s1 = __atomic_load_n(&xring_pcie1_stats[1], __ATOMIC_ACQUIRE);

    bool hwSampled = false;
    bool wfRst = false;
    bool pmicEn = false;
    if (!gBt.isQemu && gBt.mmioMapped && gBt.gpio4Base != 0u) {
        uint32_t ext = mmioRd32(gBt.gpio4Base + XR_GPIO_REG_EXT_PORTA);
        wfRst = ((ext >> XR_GPIO4_BIT_WF_RST) & 1u) != 0u;
        pmicEn = ((ext >> XR_GPIO4_BIT_EP_PMIC_EN) & 1u) != 0u;
        hwSampled = true;
    }
    return xr_connv3_classify_pcie1_wifi_state(
        gBt.pcieBootEnabled,
        gBt.isQemu,
        s0,
        s1,
        hwSampled,
        wfRst,
        pmicEn,
        gBt.arbiter.wifi_state);
}

bool hwQueryWifiState(void *, XrConnv3WifiState *outState)
{
    if (!outState) return false;
    *outState = probeLiveWifiState();
    return true;
}

XrConnv3HwOps makeConnv3Ops()
{
    XrConnv3HwOps ops = {};
    ops.ctx = &gBt;
    ops.gpio_set_output = hwGpioSetOutput;
    ops.gpio_set_input_pd = hwGpioSetInputPd;
    ops.gpio_read_pin = hwGpioReadPin;
    ops.clk32k_set = hwClk32kSet;
    ops.delay_us = hwDelayUs;
    ops.query_wifi_state = hwQueryWifiState;
    return ops;
}

uint32_t cbBlkRd32(XrBtMmioBlk blk, uint32_t off)
{
    if (gBt.bases[blk] == 0u || (static_cast<uint64_t>(off) + 4u) > gBt.sizes[blk]) {
        return 0xFFFFFFFFu;
    }
    return mmioRd32(gBt.bases[blk] + off);
}

void cbBlkWr32(XrBtMmioBlk blk, uint32_t off, uint32_t val)
{
    if (gBt.bases[blk] == 0u || (static_cast<uint64_t>(off) + 4u) > gBt.sizes[blk]) {
        return;
    }
    mmioWr32(gBt.bases[blk] + off, val);
}

uint32_t cbCrgRd32(void *, uint32_t off)  { return cbBlkRd32(kBlkPeriCrg, off); }
void     cbCrgWr32(void *, uint32_t off, uint32_t v) { cbBlkWr32(kBlkPeriCrg, off, v); }
uint32_t cbIomRd32(void *, uint32_t off)  { return cbBlkRd32(kBlkPeriIom, off); }
void     cbIomWr32(void *, uint32_t off, uint32_t v) { cbBlkWr32(kBlkPeriIom, off, v); }
uint32_t cbIocRd32(void *, uint32_t off)  { return cbBlkRd32(kBlkPerirIoc, off); }
void     cbIocWr32(void *, uint32_t off, uint32_t v) { cbBlkWr32(kBlkPerirIoc, off, v); }
uint32_t cbUartRd32(void *, uint32_t off) { return cbBlkRd32(kBlkDwUart3, off); }
void     cbUartWr32(void *, uint32_t off, uint32_t v) { cbBlkWr32(kBlkDwUart3, off, v); }

XrBtUartHwOps makeUartOps()
{
    XrBtUartHwOps ops = {};
    ops.ctx = &gBt;
    ops.crg_read32 = cbCrgRd32;
    ops.crg_write32 = cbCrgWr32;
    ops.iom_read32 = cbIomRd32;
    ops.iom_write32 = cbIomWr32;
    ops.ioc_read32 = cbIocRd32;
    ops.ioc_write32 = cbIocWr32;
    ops.uart_read32 = cbUartRd32;
    ops.uart_write32 = cbUartWr32;
    ops.delay_us = hwDelayUs;
    return ops;
}

/* ============================================================================
 * iPadOS 27 (24A446) `com.apple.uart.sk.bluetooth` Kernel Control Bridge
 * (Only registered on explicit `bt.enable=1` on real silicon, 0 OSMetaClass!)
 * ============================================================================ */

errno_t btCtlConnect(kern_ctl_ref, struct sockaddr_ctl *sac, void **unitinfo)
{
    if (gBt.lock) IOLockLock(gBt.lock);
    gBt.ctlUnit = sac ? sac->sc_unit : 0u;
    gBt.ctlConnected = true;
    if (unitinfo) *unitinfo = &gBt;
    if (gBt.lock) IOLockUnlock(gBt.lock);
    return 0;
}

errno_t btCtlDisconnect(kern_ctl_ref, u_int32_t, void *)
{
    if (gBt.lock) IOLockLock(gBt.lock);
    gBt.ctlConnected = false;
    gBt.ctlUnit = 0u;
    if (gBt.lock) IOLockUnlock(gBt.lock);
    return 0;
}

errno_t btCtlSend(kern_ctl_ref, u_int32_t, void *, mbuf_t m, int)
{
    if (!m) return EINVAL;
    size_t len = mbuf_pkthdr_len(m);
    if (len == 0u || len > 512u) {
        mbuf_freem(m);
        return EMSGSIZE;
    }
    uint8_t txBuf[512];
    int rc = mbuf_copydata(m, 0u, len, txBuf);
    mbuf_freem(m);
    if (rc != 0) {
        return rc;
    }

    if (gBt.lock) IOLockLock(gBt.lock);
    int txRc = ENXIO;
    if (gBt.uartReady && !gBt.isQemu) {
        XrBtUartHwOps uops = makeUartOps();
        txRc = (xr_bt_uart_tx_poll(&uops, txBuf, len, 4096u) == XR_BT_OK) ? 0 : EIO;
    }
    if (gBt.lock) IOLockUnlock(gBt.lock);
    return txRc;
}

errno_t registerBtKernelControlUnlocked(kern_ctl_ref *outRef)
{
    if (!outRef) {
        return EINVAL;
    }
    *outRef = nullptr;
    struct kern_ctl_reg reg = {};
    strlcpy(reg.ctl_name, "com.apple.uart.sk.bluetooth", sizeof(reg.ctl_name));
    reg.ctl_flags = CTL_FLAG_PRIVILEGED | CTL_FLAG_REG_SOCK_STREAM;
    reg.ctl_sendsize = 16384u;
    reg.ctl_recvsize = 16384u;
    reg.ctl_connect = btCtlConnect;
    reg.ctl_disconnect = btCtlDisconnect;
    reg.ctl_send = btCtlSend;
    errno_t err = ctl_register(&reg, outRef);
    if (err != 0) {
        *outRef = nullptr;
        kprintf("[XRING_BT] WARN: ctl_register(com.apple.uart.sk.bluetooth) err=%d\n", err);
    }
    return err;
}

void deregisterBtKernelControlUnlocked(kern_ctl_ref ref)
{
    if (!ref) {
        return;
    }
    errno_t err = ctl_deregister(ref);
    if (err != 0) {
        kprintf("[XRING_BT] WARN: ctl_deregister(com.apple.uart.sk.bluetooth) err=%d\n", err);
    }
}

void ensureBootInited()
{
    if (!__atomic_load_n(&gBt.lock, __ATOMIC_ACQUIRE)) {
        IOLock *fresh = IOLockAlloc();
        IOLock *expected = nullptr;
        if (!__atomic_compare_exchange_n(&gBt.lock, &expected, fresh, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            if (fresh) IOLockFree(fresh);
        }
    }
    IOLock *lk = __atomic_load_n(&gBt.lock, __ATOMIC_ACQUIRE);
    if (lk) IOLockLock(lk);
    if (!gBt.bootInited) {
        uint32_t isQemu = 0u;
        uint32_t pcieEn = 0u;
        (void)PE_parse_boot_argn("violin_qemu", &isQemu, sizeof(isQemu));
        (void)PE_parse_boot_argn("xring-pcie", &pcieEn, sizeof(pcieEn));
        gBt.isQemu = (isQemu != 0u);
        gBt.pcieBootEnabled = (pcieEn != 0u);
        xr_connv3_init(&gBt.arbiter, gBt.isQemu);
        xr_bt_h4_parser_init(&gBt.h4Parser);
        gBt.operBaud = 0u;
        gBt.bootInited = true;

        if (!gBt.isQemu) {
            xr_connv3_sync_external_wifi(&gBt.arbiter, probeLiveWifiState());
        }
    }
    if (lk) IOLockUnlock(lk);
}

int bringUpBt()
{
    IOLock *lk = __atomic_load_n(&gBt.lock, __ATOMIC_ACQUIRE);
    if (lk) IOLockLock(lk);
    if (gBt.isQemu || gBt.active) {
        if (lk) IOLockUnlock(lk);
        return 0;
    }
    if (!ensureMmioMapped()) {
        gBt.lastError = XR_BT_ERR_CLK_RST;
        if (lk) IOLockUnlock(lk);
        return -1;
    }

    XrConnv3HwOps cops = makeConnv3Ops();
    XrConnv3Status crc = xr_connv3_bt_acquire(&gBt.arbiter, &cops);
    if (crc != XR_CONNV3_OK) {
        gBt.lastError = static_cast<int32_t>(crc);
        unsigned wf = static_cast<unsigned>(gBt.arbiter.wifi_state);
        uint32_t refMask = gBt.arbiter.ref_mask;
        uint32_t g114w = gBt.arbiter.gpio114_writes;
        uint32_t g115w = gBt.arbiter.gpio115_writes;
        if (lk) IOLockUnlock(lk);
        kprintf("[XRING_BT] connv3 acquire deferred/denied rc=%d wf=%u ref=%u g114w=%u g115w=%u\n",
                static_cast<int>(crc), wf, refMask, g114w, g115w);
        return static_cast<int>(crc);
    }

    XrBtUartHwOps uops = makeUartOps();
    int rc = xr_bt_uart_enable_clks_and_reset(&uops);
    if (rc != XR_BT_OK) {
        gBt.lastError = rc;
        (void)xr_connv3_bt_release(&gBt.arbiter, &cops);
        if (lk) IOLockUnlock(lk);
        kprintf("[XRING_BT] FAIL: dwuart3 clk/rst rc=%d\n", rc);
        return rc;
    }

    rc = xr_bt_uart_config_pinmux(&uops, true);
    if (rc != XR_BT_OK) {
        gBt.lastError = rc;
        (void)xr_connv3_bt_release(&gBt.arbiter, &cops);
        if (lk) IOLockUnlock(lk);
        return rc;
    }

    rc = xr_bt_uart_set_baud_and_line(&uops, XR_BT_UART_CLK_HZ, XR_BT_BAUD_INIT, false);
    if (rc != XR_BT_OK) {
        gBt.lastError = rc;
        (void)xr_connv3_bt_release(&gBt.arbiter, &cops);
        if (lk) IOLockUnlock(lk);
        return rc;
    }

    gBt.uartReady = true;
    gBt.operBaud = XR_BT_BAUD_INIT;
    xr_bt_h4_parser_init(&gBt.h4Parser);

    /* Non-destructive WMT GETBAUD probe to verify MT6639 BT UART link */
    uint8_t cmd[16];
    int cmdLen = xr_mt6639_bt_encode_wmt_getbaud(cmd, sizeof(cmd));
    if (cmdLen > 0 &&
        xr_bt_uart_tx_poll(&uops, cmd, static_cast<size_t>(cmdLen), 4096u) == XR_BT_OK) {
        uint8_t rxTmp[64];
        for (uint32_t poll = 0u; poll < 50u; ++poll) {
            int got = xr_bt_uart_handle_irq(&uops, rxTmp, sizeof(rxTmp), &gBt.irqStats);
            if (got > 0) {
                bool matched = false;
                for (int i = 0; i < got; ++i) {
                    if (xr_bt_h4_parser_push_byte(&gBt.h4Parser, rxTmp[i], &gBt.rxFrame) == 1) {
                        XrMt6639WmtEvent ev;
                        if (xr_mt6639_bt_parse_wmt_event(gBt.rxFrame.data, gBt.rxFrame.len, &ev) == XR_BT_OK &&
                            ev.wmt_opcode == XR_MT6639_WMT_OP_UART && ev.status == 0u) {
                            gBt.chipDetectedBaud = ev.u32_value;
                            matched = true;
                            break;
                        }
                    }
                }
                if (matched) break;
            }
            IOSleep(1u);
        }
    }

    gBt.active = true;
    gBt.lastError = 0;
    bool needCtlReg = !gBt.ctlRegistered;
    if (lk) IOLockUnlock(lk);

    /* Always call ctl_register() outside gBt.lock to avoid ctl_mtx lock-order inversion */
    kern_ctl_ref newRef = nullptr;
    kern_ctl_ref staleRef = nullptr;
    if (needCtlReg && registerBtKernelControlUnlocked(&newRef) == 0 && newRef != nullptr) {
        if (lk) IOLockLock(lk);
        if (gBt.active && !gBt.ctlRegistered) {
            gBt.ctlRef = newRef;
            gBt.ctlRegistered = true;
        } else {
            staleRef = newRef;
        }
        if (lk) IOLockUnlock(lk);
    }
    if (staleRef != nullptr) {
        deregisterBtKernelControlUnlocked(staleRef);
    }

    if (lk) IOLockLock(lk);
    unsigned wf = static_cast<unsigned>(gBt.arbiter.wifi_state);
    uint32_t refMask = gBt.arbiter.ref_mask;
    uint32_t g114w = gBt.arbiter.gpio114_writes;
    uint32_t g115w = gBt.arbiter.gpio115_writes;
    uint32_t operBaud = gBt.operBaud;
    uint32_t chipBaud = gBt.chipDetectedBaud;
    uint32_t ctlReg = gBt.ctlRegistered ? 1u : 0u;
    if (lk) IOLockUnlock(lk);

    kprintf("[XRING_BT] READY: wf=%u ref=%u g114w=%u g115w=%u uart_baud=%u chip_baud=%u ctl=%u\n",
            wf, refMask, g114w, g115w, operBaud, chipBaud, ctlReg);
    return 0;
}

int tearDownBt()
{
    IOLock *lk = __atomic_load_n(&gBt.lock, __ATOMIC_ACQUIRE);
    if (lk) IOLockLock(lk);
    if (!gBt.active) {
        if (lk) IOLockUnlock(lk);
        return 0;
    }
    if (gBt.uartReady && gBt.mmioMapped) {
        uint8_t pwrOff[16];
        int n = xr_mt6639_bt_encode_wmt_power(pwrOff, sizeof(pwrOff), false);
        if (n > 0) {
            XrBtUartHwOps uops = makeUartOps();
            (void)xr_bt_uart_tx_poll(&uops, pwrOff, static_cast<size_t>(n), 1024u);
        }
    }
    kern_ctl_ref deregRef = gBt.ctlRegistered ? gBt.ctlRef : nullptr;
    gBt.ctlRegistered = false;
    gBt.ctlConnected = false;
    gBt.ctlRef = nullptr;
    gBt.uartReady = false;
    gBt.active = false;

    XrConnv3HwOps cops = makeConnv3Ops();
    (void)xr_connv3_bt_release(&gBt.arbiter, &cops);

    unsigned wf = static_cast<unsigned>(gBt.arbiter.wifi_state);
    uint32_t refMask = gBt.arbiter.ref_mask;
    uint32_t g114w = gBt.arbiter.gpio114_writes;
    uint32_t g115w = gBt.arbiter.gpio115_writes;
    if (lk) IOLockUnlock(lk);

    /* Always call ctl_deregister() outside gBt.lock to avoid ctl_mtx lock-order inversion */
    if (deregRef != nullptr) {
        deregisterBtKernelControlUnlocked(deregRef);
    }

    kprintf("[XRING_BT] OFF: wf=%u ref=%u g114w=%u g115w=%u\n",
            wf, refMask, g114w, g115w);
    return 0;
}

} // namespace

extern "C" {

int xring_bt_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;
    int rc = xr_bt_run_selftest_with_scratch(&passed, &gBt.selftestH4, &gBt.selftestFrame);
    uint32_t ok = (rc == 0 && passed == XR_BT_SELFTEST_EXPECTED_COUNT) ? 1u : 0u;
    __atomic_store_n(&xring_bt_selftest_ok, ok, __ATOMIC_RELEASE);
    if (passed_out) {
        *passed_out = passed;
    }
    return rc;
}

int xring_bt_boot_init(void)
{
    ensureBootInited();

    IOLock *lk = __atomic_load_n(&gBt.lock, __ATOMIC_ACQUIRE);
    if (lk) IOLockLock(lk);
    bool qemu = gBt.isQemu;
    uint32_t wf = static_cast<uint32_t>(gBt.arbiter.wifi_state);
    if (lk) IOLockUnlock(lk);

    if (qemu) {
        kprintf("[XRING_BT] qemu-standby (bt.enable=0, zero MMIO)\n");
        return 0;
    }
    if (__atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE) != 0u) {
        return xring_bt_apply_runtime_knob();
    }
    kprintf("[XRING_BT] boot-standby (bt.enable=0, wf=%u, zero MMIO)\n", wf);
    return 0;
}

int xring_bt_apply_runtime_knob(void)
{
    ensureBootInited();
    if (gBt.isQemu) {
        return 0;
    }
    uint32_t knob = __atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE);
    return (knob != 0u) ? bringUpBt() : tearDownBt();
}

size_t xring_bt_format_diag(char *out, size_t cap)
{
    if (!out || cap == 0u) {
        return 0u;
    }
    ensureBootInited();
    uint32_t stOk = __atomic_load_n(&xring_bt_selftest_ok, __ATOMIC_ACQUIRE);
    uint32_t knob = __atomic_load_n(&violin_knob_bt_enable, __ATOMIC_ACQUIRE);
    uint32_t wf = 0u, refMask = 0u, g114w = 0u, g115w = 0u, uartRdy = 0u, baud = 0u, flt = 0u;

    IOLock *lk = __atomic_load_n(&gBt.lock, __ATOMIC_ACQUIRE);
    if (lk) IOLockLock(lk);
    if (!gBt.isQemu) {
        xr_connv3_sync_external_wifi(&gBt.arbiter, probeLiveWifiState());
    }
    wf      = static_cast<uint32_t>(gBt.arbiter.wifi_state);
    refMask = gBt.arbiter.ref_mask;
    g114w   = gBt.arbiter.gpio114_writes;
    g115w   = gBt.arbiter.gpio115_writes;
    uartRdy = gBt.uartReady ? 1u : 0u;
    baud    = gBt.operBaud;
    flt     = gBt.arbiter.fault_latched ? 1u : 0u;
    if (lk) IOLockUnlock(lk);

    return xr_bt_format_diag_core(out, cap, stOk, knob, wf, refMask, g114w, g115w, uartRdy, baud, flt);
}

int xring_connv3_wifi_notify_state(uint32_t wifi_state)
{
    if (wifi_state > static_cast<uint32_t>(XR_CONNV3_WIFI_ACTIVE)) {
        return static_cast<int>(XR_CONNV3_ERR_ARG);
    }
    ensureBootInited();
    IOLock *lk = __atomic_load_n(&gBt.lock, __ATOMIC_ACQUIRE);
    if (lk) IOLockLock(lk);
    xr_connv3_sync_external_wifi(&gBt.arbiter, static_cast<XrConnv3WifiState>(wifi_state));
    if (lk) IOLockUnlock(lk);
    return 0;
}

int xring_connv3_bt_acquire_safe(void)
{
    ensureBootInited();
    IOLock *lk = __atomic_load_n(&gBt.lock, __ATOMIC_ACQUIRE);
    if (lk) IOLockLock(lk);
    int rc = static_cast<int>(XR_CONNV3_ERR_QEMU_BYPASS);
    if (!gBt.isQemu) {
        if (ensureMmioMapped()) {
            XrConnv3HwOps cops = makeConnv3Ops();
            rc = static_cast<int>(xr_connv3_bt_acquire(&gBt.arbiter, &cops));
        } else {
            rc = static_cast<int>(XR_CONNV3_ERR_HW_OP_FAILED);
        }
    }
    if (lk) IOLockUnlock(lk);
    return rc;
}

int xring_connv3_bt_release_safe(void)
{
    ensureBootInited();
    IOLock *lk = __atomic_load_n(&gBt.lock, __ATOMIC_ACQUIRE);
    if (lk) IOLockLock(lk);
    int rc = static_cast<int>(XR_CONNV3_ERR_QEMU_BYPASS);
    if (!gBt.isQemu) {
        XrConnv3HwOps cops = makeConnv3Ops();
        rc = static_cast<int>(xr_connv3_bt_release(&gBt.arbiter, &cops));
    }
    if (lk) IOLockUnlock(lk);
    return rc;
}

uint32_t xring_connv3_get_state(uint32_t *out_ref_mask, uint32_t *out_gpio_writes)
{
    ensureBootInited();
    uint32_t wf = 0u;
    IOLock *lk = __atomic_load_n(&gBt.lock, __ATOMIC_ACQUIRE);
    if (lk) IOLockLock(lk);
    if (!gBt.isQemu) {
        xr_connv3_sync_external_wifi(&gBt.arbiter, probeLiveWifiState());
    }
    wf = static_cast<uint32_t>(gBt.arbiter.wifi_state);
    if (out_ref_mask) {
        *out_ref_mask = gBt.arbiter.ref_mask;
    }
    if (out_gpio_writes) {
        *out_gpio_writes = gBt.arbiter.gpio113_writes +
                           gBt.arbiter.gpio114_writes +
                           gBt.arbiter.gpio115_writes;
    }
    if (lk) IOLockUnlock(lk);
    return wf;
}

} // extern "C"
