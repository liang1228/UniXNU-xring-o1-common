/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Freestanding compilation unit proving ZERO libc / FP / heap dependencies in FastCharge v2.2 cores. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringFastChargeCore.h"
#include "XringBuckCtrlCore.h"
#include "XringPdSinkCore.h"
#include "XringChargePumpCore.h"

int fc22_freestanding_probe(uint32_t vbat_mv, uint32_t rp_ma, bool usb_opt, uint32_t *out_passed)
{
    xring_buck_target_t t;
    xring_buck_compute_policy_ex(true, vbat_mv, 3000, false, 0u, 0u, rp_ma, 0u, false, usb_opt, &t);
    uint32_t v = xring_buck_v22_apply_vindpm_hyst(vbat_mv, t.vindpm_mv, 4400u);
    uint8_t r33 = xring_sc6601a_encode_vindpm(v, 0x20u);
    uint32_t dec = xring_sc6601a_decode_vindpm_mv(r33);
    if (dec < 4300u) return -99;
    return xring_buck_v22_run_selftest(out_passed);
}
