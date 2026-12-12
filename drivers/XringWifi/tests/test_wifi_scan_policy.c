#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "wifi/WifiScan.h"
#include "wifi/WifiScanPolicy.h"

static void test_scan_type_3_always_schedules_event_or_air(void)
{
    struct sheng_wifi_air air;
    memset(&air, 0, sizeof(air));
    uint32_t delay_ms = 9999u;

    /* Boot 3/4 live scenario #1 (t=35s): disconnected, initial_scan was 30s ago (gAir untouched),
     * wifid sends scan_type=3 (APPLE80211_SCAN_TYPE_FAST). Must go on air (never silent return 0). */
    enum sheng_wifi_scan_action act = sheng_wifi_scan_decide(
        &air, ShengWifiLinkNone, 0u, true, NULL, 0u, 35000u,
        SHENG_WIFI_SCAN_TYPE_CACHED, &delay_ms);
    assert(act == ShengWifiScanOnAir);

    /* Boot 3 live scenario #2 (t=145s, after Wi-Fi OFF->ON): all 62 held BSSes are >60s stale
     * (has_fresh_held=false). Even if gAir had a mark, stale cache MUST force on-air scan. */
    uint32_t ch5g[] = {5180u, 5220u};
    sheng_wifi_air_mark(&air, ch5g, 2u, 140000u);
    act = sheng_wifi_scan_decide(
        &air, ShengWifiLinkNone, 0u, false, ch5g, 2u, 145000u,
        SHENG_WIFI_SCAN_TYPE_CACHED, &delay_ms);
    assert(act == ShengWifiScanOnAir);

    /* Disconnected, fresh held networks AND those exact channels were JUST scanned on air 5s ago:
     * scan_type=3 answers from fresh cache WITH an async scan-done event (event 10) after short delay! */
    delay_ms = 0u;
    act = sheng_wifi_scan_decide(
        &air, ShengWifiLinkNone, 0u, true, ch5g, 2u, 145000u,
        SHENG_WIFI_SCAN_TYPE_CACHED, &delay_ms);
    assert(act == ShengWifiScanCachedEvent);
    assert(delay_ms > 0u && delay_ms <= 250u);

    /* Disconnected, scan_type=1 (ACTIVE) always goes on air even if scanned 5s ago. */
    act = sheng_wifi_scan_decide(
        &air, ShengWifiLinkNone, 0u, true, ch5g, 2u, 145000u,
        1u, &delay_ms);
    assert(act == ShengWifiScanOnAir);

    /* Disconnected, scan_type=3 on a channel NOT recently scanned must go on air. */
    uint32_t ch2g[] = {2412u, 2437u};
    act = sheng_wifi_scan_decide(
        &air, ShengWifiLinkNone, 0u, true, ch2g, 2u, 145000u,
        SHENG_WIFI_SCAN_TYPE_CACHED, &delay_ms);
    assert(act == ShengWifiScanOnAir);

    /* Disconnected, scan_type=3 after SHENG_WIFI_RESCAN_MS (20s) must refresh on air. */
    act = sheng_wifi_scan_decide(
        &air, ShengWifiLinkNone, 0u, true, ch5g, 2u, 160000u,
        SHENG_WIFI_SCAN_TYPE_CACHED, &delay_ms);
    assert(act == ShengWifiScanOnAir);
}

static void test_joined_and_joining_policy_preserved(void)
{
    struct sheng_wifi_air air;
    memset(&air, 0, sizeof(air));
    uint32_t ch[] = {5220u};
    uint32_t delay_ms = 0u;

    /* Joining with fresh held networks: cached event (2000 ms), keep channel for EAPOL/DHCP. */
    enum sheng_wifi_scan_action act = sheng_wifi_scan_decide(
        &air, ShengWifiLinkJoining, 0u, true, ch, 1u, 50000u, 1u, &delay_ms);
    assert(act == ShengWifiScanCachedEvent);
    assert(delay_ms == 2000u);

    /* Newly UP (<15s) with fresh held networks: cached event (2000 ms) for both type 1 and type 3. */
    act = sheng_wifi_scan_decide(
        &air, ShengWifiLinkUp, 5000u, true, ch, 1u, 55000u,
        SHENG_WIFI_SCAN_TYPE_CACHED, &delay_ms);
    assert(act == ShengWifiScanCachedEvent);
    assert(delay_ms == 2000u);

    /* Settled UP (>=15s), channel not recently scanned: on-air scan. */
    act = sheng_wifi_scan_decide(
        &air, ShengWifiLinkUp, 20000u, true, ch, 1u, 70000u, 1u, &delay_ms);
    assert(act == ShengWifiScanOnAir);

    /* Settled UP (>=15s), channel scanned 5s ago: cached event (2000 ms). */
    sheng_wifi_air_mark(&air, ch, 1u, 70000u);
    act = sheng_wifi_scan_decide(
        &air, ShengWifiLinkUp, 25000u, true, ch, 1u, 75000u, 1u, &delay_ms);
    assert(act == ShengWifiScanCachedEvent);
    assert(delay_ms == 2000u);

    /* Even while joining, if there are NO fresh held networks at all, must scan on air. */
    act = sheng_wifi_scan_decide(
        &air, ShengWifiLinkUp, 5000u, false, ch, 1u, 55000u, 1u, &delay_ms);
    assert(act == ShengWifiScanOnAir);
}

static void test_stale_age_boundary(void)
{
    assert(!sheng_wifi_held_stale(0u));
    assert(!sheng_wifi_held_stale(SHENG_WIFI_HELD_MS));
    assert(sheng_wifi_held_stale(SHENG_WIFI_HELD_MS + 1u));
}

int main(void)
{
    test_scan_type_3_always_schedules_event_or_air();
    test_joined_and_joining_policy_preserved();
    test_stale_age_boundary();
    printf("PASS: test_wifi_scan_policy (all scan_type=3, stale-cache, and joined-policy invariants)\n");
    return 0;
}
