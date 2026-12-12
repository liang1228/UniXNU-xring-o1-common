/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding AArch64 / x86_64 zero-import verification translation unit.
 * Must compile with -ffreestanding -fno-builtin -mgeneral-regs-only (on aarch64)
 * and produce ZERO undefined symbols (nm -u == empty).
 */
#include "XringDualCdcCore.h"
#include "XringHotdProtoCore.h"

int freestanding_entry_selftest(uint32_t *passed)
{
    return xring_hotd_core_selftest(passed);
}

size_t freestanding_entry_diag(char *buf, size_t cap, const XringHotdDiagSnapshot *snap)
{
    return xr_hotd_format_diag_line(buf, cap, snap);
}

bool freestanding_entry_dual_poll(XringDualCdc *cdc, uint32_t max_evts)
{
    return xring_dual_cdc_poll(cdc, max_evts) > 0u;
}
