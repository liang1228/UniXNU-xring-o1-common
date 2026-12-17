/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Freestanding translation unit for PlanCDvfsPolicyV95Core.h +
 * ViolinMaliFaultRecoveryCoreV26b.h.
 * Compiled with -ffreestanding -fno-builtin -nostdlib -mgeneral-regs-only
 * -Wframe-larger-than=2048 and audited with nm -u == 0.
 */
#include "PlanCDvfsPolicyV95Core.h"
#include "ViolinMaliFaultRecoveryCoreV26b.h"

int wave30h_v27_freestanding_entry(uint32_t *out_pm95, uint32_t *out_pm94, uint32_t *out_mali26b)
{
    int rc0 = planc_pm_v95_run_selftest(out_pm95);
    int rc1 = planc_pm_v94_run_selftest(out_pm94);
    int rc2 = violin_mali_v26b_selftest(out_mali26b);
    if (rc0 != 0) return rc0;
    return (rc1 != 0) ? rc1 : rc2;
}
