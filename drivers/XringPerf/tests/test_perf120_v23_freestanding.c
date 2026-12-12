/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding compilation check for perf-120hz v2.3 pure-C11 core (nm -u == 0).
 */
#include "PlanCDvfsPolicyV92Core.h"

int fs_v92_selftest(uint32_t *passed_out)
{
    return planc_pm_v92_run_selftest(passed_out);
}

bool fs_v92_therm_bo(const PlanCV92ThermalState *th)
{
    return planc_v92_thermal_backoff_active(th);
}

uint32_t fs_v92_step(PlanCV91DeadlineHold *h, PlanCV92SustainState *s, uint32_t raw,
                     bool mali_c, bool disp_on, bool knob_on, bool touch, const PlanCV92ThermalState *th)
{
    return planc_v92_hold_step(h, s, raw, mali_c, disp_on, knob_on, touch, th);
}

bool fs_v92_apply(PlanCV91DeadlineHold *h, PlanCV92SustainState *s, xring_dvfs_v2_state_t *st,
                  xring_dvfs_decision_t *out, bool screen_off, bool knob_on, const PlanCV92ThermalState *th)
{
    return planc_v92_apply_hold_floors(h, s, st, out, screen_off, knob_on, th);
}
