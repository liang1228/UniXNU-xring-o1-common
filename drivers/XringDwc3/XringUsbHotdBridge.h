/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Kernel-to-userspace bridge contract for XRING O1 Dual-CDC Port 1 (/dev/violin-usb).
 * Pure extern "C" ABI — zero OSMetaClass, zero C++ vtables, zero XNU source patches.
 */
#ifndef XRING_USB_HOTD_BRIDGE_H
#define XRING_USB_HOTD_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Plugin knob & selftest state exported for violin-driver-plugin-v1 */
extern volatile uint32_t violin_knob_usb_dual_cdc;
extern volatile uint32_t xring_hotd_selftest_ok;

/* violin-driver-plugin-v1 lifecycle & COM4 telemetry hooks */
int xring_hotd_boot_init(void);
int xring_hotd_selftest(uint32_t *passed_out);
int xring_hotd_apply_runtime_knob(void);
size_t xring_hotd_format_diag(char *out, size_t cap);

/* DWC3 cdcPollThread <-> /dev/violin-usb lock-free cross-CPU SPSC hooks */
typedef void (*xring_hotd_wake_cb_t)(void);

void xring_hotd_set_worker_wake_cb(xring_hotd_wake_cb_t wake_cb);
size_t xring_hotd_dwc3_rx_free(void);
size_t xring_hotd_dwc3_rx_push(const uint8_t *data, size_t len);
size_t xring_hotd_dwc3_tx_pop(uint8_t *dst, size_t max_len);
size_t xring_hotd_dwc3_tx_pending(void);
void xring_hotd_dwc3_on_state_change(uint32_t dual_active, uint32_t data_ready, uint32_t generation);
void xring_hotd_dwc3_update_stats(uint32_t dual_active, uint32_t data_ready, uint32_t generation,
                                  uint64_t rx_bytes, uint64_t tx_bytes, uint64_t tx_zlp,
                                  uint64_t rx_errors, uint64_t tx_errors, uint32_t clear_stalls);
bool xring_hotd_take_reconfig_request(uint32_t *want_dual_out);

#ifdef __cplusplus
}
#endif

#endif /* XRING_USB_HOTD_BRIDGE_H */
