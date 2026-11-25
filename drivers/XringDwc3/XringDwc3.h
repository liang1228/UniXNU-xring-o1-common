// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringDwc3 — XRING O1 Synopsys DWC_usb31 v2.00a USB2-HS Device Mode Driver
 */
#ifndef XRING_DWC3_H
#define XRING_DWC3_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Telemetry counters (mirrors upstream native_usb_stats convention):
 *   [0] = bring-up stage (0..9)
 *   [1] = DWC3 USB31_VER_NUMBER (expected 0x3230302a)
 *   [2] = PTN3222 CHIPID (expected 0x00113222)
 *   [3] = last XringDwc3Status cast to uint32_t (0 = OK)
 */
extern volatile uint32_t xring_dwc3_stats[4];

/*
 * Probe ADT (/arm-io/{hss1-crg,lpis-actrl,usb-sctrl,dwc3,i2c12}) and bring up
 * DWC3 in USB2-HS Device mode when boot-arg `xring-dwc3=1` is present.
 * Gracefully skips on QEMU or when ADT nodes are absent.
 */
bool xring_dwc3_boot_init(void);

/* Halt Device controller (clear RUN_STOP, wait DEVCTRLHLT=1) & mask Event Buffer IRQ. */
bool xring_dwc3_quiesce_device(void);

/* Non-coherent DMA Event Buffer 0 physical address & byte length (0 if not initialized). */
uint64_t xring_dwc3_event_buffer_pa(void);
uint32_t xring_dwc3_event_buffer_size(void);

#ifdef __cplusplus
}
#endif

#endif /* XRING_DWC3_H */
