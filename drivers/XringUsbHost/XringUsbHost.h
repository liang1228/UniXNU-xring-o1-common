// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringUsbHost.h — Wave 2 Pluggable `extern "C"` Contract for XRING O1 USB-C Host
 *                  (DWC_usb31 xHCI v1.20 + SC660X TCPC/DRP + PTN3222 + HL7603 + FSA4480)
 *
 * Compatible with `@packer` `violin-driver-plugin-v1` schema (`usbhost.plugin.json`).
 * Default boot strictly preserves `usb.host=0` (USB2-HS Device mode COM4 CDC + USB Mirror
 * and `fastcharge-v1` 100% untouched).
 */
#ifndef XRING_USBHOST_H
#define XRING_USBHOST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Telemetry counters:
 *   [0] = current role (0=dev_safe, 1=drp_wait, 2=host_src, 3=fault_lockout) | (host_active << 8)
 *   [1] = xHCI CAPLENGTH/HCIVERSION raw readback (expected 0x01200030 on O81A)
 *   [2] = last VBUS-collision interlock deny_mask
 *   [3] = last XringUsbHostStatus cast to uint32_t (0 = OK)
 */
extern volatile uint32_t xring_usbhost_stats[4];

/* Set to 1 when the 15-check pure-C11 in-kernel selftest passes */
extern volatile uint32_t xring_usbhost_selftest_ok;

/* Runtime COM4 knob `usb.host` (min=0, max=1, default=0 -> Device/FastCharge untouched!) */
extern volatile uint32_t violin_knob_usb_host;

/* Boot-time zero-MMIO passive initializer (QEMU-safe & pre-DWC3-clock safe). */
int xring_usbhost_boot_init(void);

/* Deterministic 15-check pure-C11 selftest (runs cleanly even under QEMU). */
int xring_usbhost_selftest(uint32_t *passed_out);

/* Read-only COM4 `diag.usbhost` single-line telemetry formatter (<= 512 B, no heap). */
size_t xring_usbhost_format_diag(char *out, size_t cap);

/* Runtime knob callback invoked by COM4 `knob.set usb.host <0|1>`. */
int xring_usbhost_apply_runtime_knob(void);

/* Returns current XringUsbHostTargetRole (0=dev, 1=drp_wait, 2=host_src, 3=fault). */
uint32_t xring_usbhost_get_mode(void);

/* Emergency/shutdown hook: always cuts 5V OTG boost & restores Device/Sink defaults. */
int xring_usbhost_prepare_reboot(void);

#ifdef __cplusplus
}
#endif

#endif /* XRING_USBHOST_H */
