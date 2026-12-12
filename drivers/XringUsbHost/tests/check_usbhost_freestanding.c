// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * check_usbhost_freestanding.c — Freestanding Zero-Undef & AArch64 Stack-Usage Verification
 */
#include "XringUsbHostCore.h"

int usbhost_freestanding_entry(char *out, size_t cap, uint32_t *passed_out)
{
    uint32_t passed = 0u;
    int rc = xring_usbhost_core_selftest(&passed);
    if (passed_out != (uint32_t *)0) {
        *passed_out = passed;
    }
    XringUsbHostDiagSnapshot snap;
    xring_usbhost_memzero(&snap, sizeof(snap));
    snap.selftest_passed = passed;
    (void)xring_usbhost_format_diag_snapshot(&snap, out, cap);
    return rc;
}
