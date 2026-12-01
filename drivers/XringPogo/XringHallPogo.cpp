// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringHallPogo.cpp — XRING O1 Read-Only Hall Sensor (GPIO_4/GPIO_10) &
 * Safe Opt-In Pogo Keyboard Probe (zero writes to BL31-secure MLDO5!).
 */

#include "XringHallPogo.h"
#include "NanosicCore.h"
#include "XringGpio.h"
#include "XringI2c.h"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSharedPtr.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
void kprintf(const char *fmt, ...);

volatile uint32_t xring_hall_ready = 0u;
volatile uint32_t xring_hall_lid = 1u;   /* active-low magnet -> 1 = open/far */
volatile uint32_t xring_hall_table = 1u; /* active-low magnet -> 1 = undocked */
volatile uint32_t xring_pogo_probed = 0u;
}

namespace {

constexpr uint32_t kGpioLidHall   = 4u;   /* GPIO_4: lid_hall */
constexpr uint32_t kGpioTableHall = 10u;  /* GPIO_10: table_hall */
constexpr uint32_t kGpioPogoReset = 56u;
constexpr uint32_t kGpioPogoIrq   = 57u;
constexpr uint32_t kGpioPogoLsEn  = 88u;
constexpr uint32_t kGpioPogoSleep = 138u;
constexpr uint32_t kPeriCrgI2c10Bit = 10u;
constexpr uint32_t kHallPollMs = 500u;

struct HallState {
    IOWorkLoop *workLoop = nullptr;
    IOTimerEventSource *timer = nullptr;
    uint32_t lastLid = 0xFFFFFFFFu;
    uint32_t lastTable = 0xFFFFFFFFu;
    bool running = false;
    bool stopping = false;
};

static HallState gHall;

static void hallPollTick(OSObject *, IOTimerEventSource *src)
{
    if (__atomic_load_n(&gHall.stopping, __ATOMIC_ACQUIRE) || !gHall.running) {
        return;
    }
    uint32_t lid = 1u, tbl = 1u;
    bool ok0 = xring_gpio_read_pin(kGpioLidHall, &lid);
    bool ok1 = xring_gpio_read_pin(kGpioTableHall, &tbl);
    if (ok0 && ok1) {
        xring_hall_lid = lid;
        xring_hall_table = tbl;
        if (lid != gHall.lastLid || tbl != gHall.lastTable) {
            gHall.lastLid = lid;
            gHall.lastTable = tbl;
            kprintf("[XRING_HALL] change lid(g4)=%u table(g10)=%u\n", lid, tbl);
        }
    }
    if (!__atomic_load_n(&gHall.stopping, __ATOMIC_ACQUIRE)) {
        src->setTimeoutMS(kHallPollMs);
    }
}

static void probePogoReadOnly()
{
    /* Strictly read-only diagnostic probe: NEVER touch BL31-secure MLDO5! */
    uint32_t rst = 0u, irq = 0u, ls = 0u, slp = 0u;
    bool okR = xring_gpio_read_pin(kGpioPogoReset, &rst);
    bool okI = xring_gpio_read_pin(kGpioPogoIrq, &irq);
    bool okL = xring_gpio_read_pin(kGpioPogoLsEn, &ls);
    bool okS = xring_gpio_read_pin(kGpioPogoSleep, &slp);
    kprintf("[XRING_POGO] RO gpio snapshot rst(g56)=%u irq(g57)=%u ls_en(g88)=%u slp(g138)=%u ok=%u%u%u%u\n",
            rst, irq, ls, slp, okR ? 1u : 0u, okI ? 1u : 0u, okL ? 1u : 0u, okS ? 1u : 0u);

    /* Attempt a non-destructive read on I2C10 @ 0x4C only if bus is already clocked/muxed */
    XringI2cBus bus10;
    if (bus10.initFromAdt("/arm-io/i2c10", kPeriCrgI2c10Bit, "i2c10")) {
        uint8_t frame[16] = {};
        bool got = bus10.readBlock(NANOSIC_I2C_ADDR7, NANOSIC_I2C_ADDR7, frame, sizeof(frame));
        xring_pogo_probed = got ? 2u : 1u;
        kprintf("[XRING_POGO] I2C10@0x4c RO probe ok=%u hdr=%02x%02x%02x%02x abrt=0x%x (MLDO5=BL31_SEC)\n",
                got ? 1u : 0u, frame[0], frame[1], frame[2], frame[3], bus10.lastAbortSource());
    } else {
        xring_pogo_probed = 1u;
        kprintf("[XRING_POGO] I2C10 skipped (CRG/ADT inactive; MLDO5 requires BL31 FF-A)\n");
    }
}

} // namespace

extern "C" void xring_hall_pogo_start(IOService *)
{
    if (gHall.running) return;

    uint32_t hallEn = 0u, pogoEn = 0u;
    (void)PE_parse_boot_argn("xring-hall", &hallEn, sizeof(hallEn));
    (void)PE_parse_boot_argn("xring-pogo", &pogoEn, sizeof(pogoEn));
    if (hallEn != 1u && pogoEn != 1u) {
        return;
    }

    uint32_t isQemu = 0u;
    (void)PE_parse_boot_argn("violin_qemu", &isQemu, sizeof(isQemu));
    if (isQemu == 1u) {
        xring_hall_ready = 1u;
        xring_hall_lid = 1u;
        xring_hall_table = 1u;
        kprintf("[XRING_HALL] PASS: QEMU standby (lid=1, table=1)\n");
        return;
    }

    uint32_t banks = xring_gpio_probe_all();
    if (banks == 0u) {
        kprintf("[XRING_HALL] skipped (no GPIO banks ready)\n");
        return;
    }

    if (hallEn == 1u) {
        uint32_t lid = 1u, tbl = 1u;
        bool ok0 = xring_gpio_read_pin(kGpioLidHall, &lid);
        bool ok1 = xring_gpio_read_pin(kGpioTableHall, &tbl);
        if (ok0 && ok1) {
            xring_hall_lid = lid;
            xring_hall_table = tbl;
            gHall.lastLid = lid;
            gHall.lastTable = tbl;
            gHall.workLoop = IOWorkLoop::workLoop();
            if (gHall.workLoop) {
                gHall.timer = IOTimerEventSource::timerEventSource(gHall.workLoop, &hallPollTick);
                if (gHall.timer && gHall.workLoop->addEventSource(gHall.timer) == kIOReturnSuccess) {
                    gHall.stopping = false;
                    gHall.running = true;
                    xring_hall_ready = 1u;
                    gHall.timer->setTimeoutMS(kHallPollMs);
                    kprintf("[XRING_HALL] PASS: live lid(g4)=%u table(g10)=%u\n", lid, tbl);
                }
            }
        }
    }

    if (pogoEn == 1u) {
        probePogoReadOnly();
    }
}

extern "C" void xring_hall_pogo_prepare_reboot(void)
{
    __atomic_store_n(&gHall.stopping, true, __ATOMIC_RELEASE);
    if (gHall.timer) {
        gHall.timer->cancelTimeout();
    }
    gHall.running = false;
}
