/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan TDD for XringBatteryCore.h (Dual bq27z561 + SC6601A combiner) */

#include "XringBatteryCore.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_peri_iom_ns_fence(void)
{
    assert(xring_peri_iom_offset_is_ns_safe(XRING_PERI_IOM_GPIO205_MUX));
    assert(xring_peri_iom_offset_is_ns_safe(XRING_PERI_IOM_GPIO206_MUX));
    assert(!xring_peri_iom_offset_is_ns_safe(0x800u));
    assert(!xring_peri_iom_offset_is_ns_safe(0x824u)); /* HSS2_IOM I2C20 secure boundary! */
    assert(!xring_peri_iom_offset_is_ns_safe(0x191u)); /* unaligned */
}

static void test_dual_fg_parallel_full_matching_android(void)
{
    /* Mirrors live Android capture: 100%, 4428 mV, 23.2 C, 10610 mAh design, USB online */
    xring_fg_sample_t m = {
        .valid = true, .raw_temp_0p1k = 2962u, .voltage_mv = 4428u,
        .current_ma = 0, .flags = XRING_BQ_FLAG_FC,
        .rm_mah = 5022u, .fcc_mah = 5069u, .dc_mah = 5305u,
        .cycle_count = 45u, .rsoc_pct = 100u, .tte_min = 0xFFFFu, .ttf_min = 0xFFFFu,
    };
    xring_fg_sample_t s = {
        .valid = true, .raw_temp_0p1k = 2955u, .voltage_mv = 4425u,
        .current_ma = 0, .flags = XRING_BQ_FLAG_FC,
        .rm_mah = 5023u, .fcc_mah = 5070u, .dc_mah = 5305u,
        .cycle_count = 44u, .rsoc_pct = 100u, .tte_min = 0xFFFFu, .ttf_min = 0xFFFFu,
    };
    xring_sc6601a_sample_t sc = {
        .valid = true, .dev_id = 0x62u,
        .hk_int_stat = XRING_SC_HK_VBUS_PRESENT,
        .chg_stat0 = XRING_SC_CHG_VBUS_GOOD,
        .chg_stat1 = (uint8_t)(XRING_SC_CHG_STATE_TERM << 5),
        .vbus_adc_be = 1323u, /* 1323 * 3.75 mV = 4961 mV */
        .ibus_adc_be = 84u,   /* 84 * 2.5 mA = 210 mA */
        .vbat_adc_be = 3542u, /* 3542 * 1.25 mV = 4427 mV */
    };

    xring_battery_snapshot_t snap;
    xring_battery_combine(&m, &s, &sc, true, &snap);
    assert(snap.fg_mask == 0x3u);
    assert(snap.charger_ic_present);
    assert(snap.soc_pct == 100u);
    assert(snap.raw_rm_mah == 10045u);
    assert(snap.raw_fcc_mah == 10139u);
    assert(snap.design_cap_mah == 10610u);
    assert(snap.voltage_mv == 4428u);
    assert(snap.current_ma == 0);
    assert(snap.temp_centi_c == 2320); /* 23.20 C */
    assert(snap.cycle_count == 45u);
    assert(snap.external_connected);
    assert(snap.fully_charged);
    assert(!snap.is_charging);
    assert(snap.adapter_mv == 4961u);
}

static void test_dual_fg_charging_and_discharging(void)
{
    /* Fast charging: +1800 mA master + +1700 mA slave = +3500 mA */
    xring_fg_sample_t m = {
        .valid = true, .raw_temp_0p1k = 3030u, .voltage_mv = 4150u,
        .current_ma = 1800, .flags = 0u,
        .rm_mah = 2500u, .fcc_mah = 5000u, .dc_mah = 5305u,
        .cycle_count = 10u, .rsoc_pct = 50u, .tte_min = 0xFFFFu, .ttf_min = 45u,
    };
    xring_fg_sample_t s = {
        .valid = true, .raw_temp_0p1k = 3050u, .voltage_mv = 4140u,
        .current_ma = 1700, .flags = 0u,
        .rm_mah = 3000u, .fcc_mah = 5000u, .dc_mah = 5305u,
        .cycle_count = 12u, .rsoc_pct = 60u, .tte_min = 0xFFFFu, .ttf_min = 40u,
    };
    xring_sc6601a_sample_t sc = {
        .valid = true, .dev_id = 0x62u,
        .hk_int_stat = XRING_SC_HK_VBUS_PRESENT,
        .chg_stat0 = XRING_SC_CHG_VBUS_GOOD,
        .chg_stat1 = (uint8_t)(XRING_SC_CHG_STATE_CC << 5),
        .vbus_adc_be = 2400u, /* 9000 mV */
        .ibus_adc_be = 800u,  /* 2000 mA -> 18 W */
    };
    xring_battery_snapshot_t snap;
    xring_battery_combine(&m, &s, &sc, true, &snap);
    assert(snap.soc_pct == 55u);
    assert(snap.current_ma == 3500);
    assert(snap.temp_centi_c == 3200); /* max(30.0, 32.0) */
    assert(snap.is_charging && !snap.fully_charged && snap.external_connected);
    assert(snap.time_remaining_min == 45);
    assert(snap.adapter_watts == 18u);

    /* Discharging at low battery 4%: warn & critical set */
    m.current_ma = -600; s.current_ma = -550;
    m.rsoc_pct = 4u; s.rsoc_pct = 4u;
    m.tte_min = 25u; s.tte_min = 23u;
    sc.hk_int_stat = 0u; sc.chg_stat0 = 0u; sc.chg_stat1 = 0u;
    sc.vbus_adc_be = 0u; sc.ibus_adc_be = 0u;
    xring_battery_combine(&m, &s, &sc, false, &snap);
    assert(!snap.external_connected && !snap.is_charging);
    assert(snap.current_ma == -1150);
    assert(snap.at_warn && snap.at_critical);
    assert(snap.time_remaining_min == 24);
}

static void test_single_fg_and_sc6601a_fallbacks(void)
{
    /* Slave-only fallback (I2C20 unmuxed, I2C9 slave active) */
    xring_fg_sample_t dead = { .valid = false };
    xring_fg_sample_t slave = {
        .valid = true, .raw_temp_0p1k = 2980u, .voltage_mv = 4010u,
        .current_ma = -420, .flags = XRING_BQ_FLAG_DSG,
        .rm_mah = 3800u, .fcc_mah = 5100u, .dc_mah = 5305u,
        .cycle_count = 30u, .rsoc_pct = 74u, .tte_min = 500u, .ttf_min = 0xFFFFu,
    };
    xring_battery_snapshot_t snap;
    xring_battery_combine(&dead, &slave, NULL, false, &snap);
    assert(snap.fg_mask == 0x2u);
    assert(snap.soc_pct == 74u);
    assert(snap.voltage_mv == 4010u);
    assert(snap.current_ma == -420);
    assert(snap.temp_centi_c == 2500);
    assert(snap.time_remaining_min == 500);

    /* SC6601A-only fallback (neither FG responds) */
    xring_sc6601a_sample_t sc = {
        .valid = true, .dev_id = 0x61u,
        .hk_int_stat = XRING_SC_HK_VBUS_PRESENT,
        .chg_stat0 = XRING_SC_CHG_VBUS_GOOD,
        .chg_stat1 = (uint8_t)(XRING_SC_CHG_STATE_CC << 5),
        .vbus_adc_be = 1333u, /* ~4998 mV */
        .ibus_adc_be = 400u,  /* 1000 mA */
        .vbat_adc_be = 3100u, /* 3875 mV -> ~50% */
    };
    xring_battery_combine(&dead, &dead, &sc, true, &snap);
    assert(snap.fg_mask == 0x0u && snap.charger_ic_present);
    assert(snap.voltage_mv == 3875u);
    assert(snap.soc_pct == 50u);
    assert(snap.external_connected && snap.is_charging);

    /* QEMU synthetic snapshot */
    xring_battery_make_qemu_synthetic(&snap);
    assert(snap.soc_pct == 100u && snap.voltage_mv == 4300u && snap.fully_charged && snap.battery_installed);
}

int main(void)
{
    test_peri_iom_ns_fence();
    test_dual_fg_parallel_full_matching_android();
    test_dual_fg_charging_and_discharging();
    test_single_fg_and_sc6601a_fallbacks();
    printf("PASS: test_xring_battery_core (4/4 suites)\n");
    return 0;
}
