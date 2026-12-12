/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Freestanding compilation check for XringLowBatGuardCore.h.
 * Compiled with -ffreestanding -fno-builtin -nostdlib (-mgeneral-regs-only on aarch64)
 * and verified with `nm -u` == 0 undefined symbols.
 */
#include "XringLowBatGuardCore.h"

int xlbg_freestanding_entry(uint32_t *passed_out, char *out, size_t cap)
{
    xring_lowbat_diag_snapshot_t snap;
    snap.guard_enabled = 1U;
    snap.qemu = 0U;
    snap.selftest_ok = 1U;
    snap.stage = 0U;
    snap.vbat_mv = 3800U;
    snap.soc_pct = 50U;
    snap.ibat_ma = -250;
    snap.warn_ms = 0U;
    snap.crit_ms = 0U;
    snap.dimmed = 0U;
    snap.invalid_samples = 0U;
    (void)xring_lowbat_format_diag_line(out, cap, &snap);
    return xring_lowbat_core_selftest(passed_out);
}
