/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringPmicKeyCore.h — Pure C11 XRING O1 PMIC Button & Hardware RTC Decoder
 *
 * Register definitions verified against platform/O1/pmic/top_reg.h & pmic_rtc.c:
 *   - TOP_REG_RTC_TIME_0   (0x0228..0x022B): 32-bit LE UNIX epoch seconds
 *   - TOP_REG_PCTRL_STATUS3 (0x0E04):
 *       bit 3 (0x08) VOL_MINU  (active-LOW: 0=pressed, 1=released)
 *       bit 4 (0x10) VOL_PLUS  (active-LOW: 0=pressed, 1=released)
 *       bit 5 (0x20) POW_KEY   (active-LOW: 0=pressed, 1=released)
 *       bit 6 (0x40) CHG_DET   (active-HIGH: 1=VBUS present)
 */
#ifndef XRING_PMIC_KEY_CORE_H
#define XRING_PMIC_KEY_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_PMIC_REG_RTC_TIME_0      0x0228u
#define XRING_PMIC_REG_SW_RTC_CNT_EN   0x0244u
#define XRING_PMIC_REG_PCTRL_STATUS3   0x0E04u

#define XRING_PMIC_STAT3_RSTIN_MASK    (1u << 0)
#define XRING_PMIC_STAT3_VOL_MINU_MASK (1u << 3)
#define XRING_PMIC_STAT3_VOL_PLUS_MASK (1u << 4)
#define XRING_PMIC_STAT3_POW_KEY_MASK  (1u << 5)
#define XRING_PMIC_STAT3_CHG_DET_MASK  (1u << 6)

/* HID Report ID 2 bitmask matching ViolinHidInput.cpp kButtonsDescriptor */
#define XRING_HID_BTN_MENU             (1u << 0) /* 0x0C / 0x40 */
#define XRING_HID_BTN_POWER            (1u << 1) /* 0x0C / 0x30 */
#define XRING_HID_BTN_VOL_UP           (1u << 2) /* 0x0C / 0xE9 */
#define XRING_HID_BTN_VOL_DN           (1u << 3) /* 0x0C / 0xEA */

/* Valid RTC UNIX epoch range: 2023-11-14 .. 2099-12-03 */
#define XRING_PMIC_RTC_MIN_EPOCH       1700000000u
#define XRING_PMIC_RTC_MAX_EPOCH       4100000000u

/*
 * Decode raw TOP_REG_PCTRL_STATUS3 byte into HID Consumer button bitmask and CHG_DET.
 * Rejects 0x00 and 0xFF bus glitch values so SPMI errors never synthesize phantom presses.
 */
static inline bool
xring_pmic_decode_status3(uint8_t status3, uint8_t *out_hid_mask, bool *out_chg_det)
{
    if (status3 == 0x00u || status3 == 0xFFu) {
        return false;
    }
    uint8_t mask = 0u;
    if ((status3 & XRING_PMIC_STAT3_POW_KEY_MASK) == 0u) {
        mask |= XRING_HID_BTN_POWER;
    }
    if ((status3 & XRING_PMIC_STAT3_VOL_PLUS_MASK) == 0u) {
        mask |= XRING_HID_BTN_VOL_UP;
    }
    if ((status3 & XRING_PMIC_STAT3_VOL_MINU_MASK) == 0u) {
        mask |= XRING_HID_BTN_VOL_DN;
    }
    if (out_hid_mask != NULL) {
        *out_hid_mask = mask;
    }
    if (out_chg_det != NULL) {
        *out_chg_det = (status3 & XRING_PMIC_STAT3_CHG_DET_MASK) != 0u;
    }
    return true;
}

/* 2-sample debouncer: requires two consecutive identical raw masks before committing. */
typedef struct {
    uint8_t stable_mask;
    uint8_t pending_mask;
    uint8_t pending_count;
    bool initialized;
} xring_pmic_debouncer_t;

static inline void
xring_pmic_debouncer_init(xring_pmic_debouncer_t *db)
{
    if (db == NULL) {
        return;
    }
    db->stable_mask = 0u;
    db->pending_mask = 0u;
    db->pending_count = 0u;
    db->initialized = false;
}

/* Returns true if stable_mask changed and should be dispatched to HID. */
static inline bool
xring_pmic_debouncer_feed(xring_pmic_debouncer_t *db, uint8_t sample_mask, uint8_t *out_stable)
{
    if (db == NULL) {
        return false;
    }
    sample_mask &= 0x0Fu;
    if (!db->initialized) {
        db->initialized = true;
        db->stable_mask = sample_mask;
        db->pending_mask = sample_mask;
        db->pending_count = 2u;
        if (out_stable != NULL) {
            *out_stable = db->stable_mask;
        }
        return false;
    }
    if (sample_mask == db->stable_mask) {
        db->pending_mask = sample_mask;
        db->pending_count = 0u;
        if (out_stable != NULL) {
            *out_stable = db->stable_mask;
        }
        return false;
    }
    if (sample_mask == db->pending_mask) {
        if (db->pending_count < 2u) {
            db->pending_count++;
        }
        if (db->pending_count >= 2u) {
            db->stable_mask = sample_mask;
            db->pending_count = 0u;
            if (out_stable != NULL) {
                *out_stable = db->stable_mask;
            }
            return true;
        }
    } else {
        db->pending_mask = sample_mask;
        db->pending_count = 1u;
    }
    if (out_stable != NULL) {
        *out_stable = db->stable_mask;
    }
    return false;
}

/* Decode 4-byte LE PMIC RTC epoch and verify it lies within [2023-11 .. 2099-12]. */
static inline bool
xring_pmic_decode_rtc_epoch(const uint8_t raw4[4], uint32_t *out_epoch)
{
    if (raw4 == NULL || out_epoch == NULL) {
        return false;
    }
    uint32_t secs = (uint32_t)raw4[0]
                  | ((uint32_t)raw4[1] << 8)
                  | ((uint32_t)raw4[2] << 16)
                  | ((uint32_t)raw4[3] << 24);
    if (secs < XRING_PMIC_RTC_MIN_EPOCH || secs > XRING_PMIC_RTC_MAX_EPOCH) {
        return false;
    }
    *out_epoch = secs;
    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_PMIC_KEY_CORE_H */
