// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wifi/WifiScanResult.h"

static void check_rssi_bounds_wire_layout(void)
{
    uint8_t guarded[1 + 16 + 1];
    memset(guarded, 0xa5, sizeof(guarded));

    struct violin_wifi_rssi_bounds bounds;
    memset(&bounds, 0x5a, sizeof(bounds));
    violin_wifi_fill_rssi_bounds(&bounds);

    assert(sizeof(bounds) == 16u);
    assert(offsetof(struct violin_wifi_rssi_bounds, version) == 0u);
    assert(offsetof(struct violin_wifi_rssi_bounds, min_dbm) == 4u);
    assert(offsetof(struct violin_wifi_rssi_bounds, max_dbm) == 8u);
    assert(offsetof(struct violin_wifi_rssi_bounds, threshold_dbm) == 12u);

    memcpy(guarded + 1, &bounds, sizeof(bounds));
    assert(guarded[0] == 0xa5 && guarded[sizeof(guarded) - 1] == 0xa5);

    uint32_t version = 0;
    int32_t rssi_min = 0, rssi_max = 0, rssi_threshold = 0;
    memcpy(&version, guarded + 1 + 0, sizeof(version));
    memcpy(&rssi_min, guarded + 1 + 4, sizeof(rssi_min));
    memcpy(&rssi_max, guarded + 1 + 8, sizeof(rssi_max));
    memcpy(&rssi_threshold, guarded + 1 + 12, sizeof(rssi_threshold));

    // Exact 24A446 IO80211 Apple80211CopyValue case 0x6a (106) contract:
    // +0x00 version == 1, +0x04 RSSI_MIN, +0x08 RSSI_MAX, +0x0c RSSI_THRESHOLD.
    assert(version == 1u);
    assert(rssi_min < rssi_threshold);
    assert(rssi_threshold < rssi_max);
    assert(rssi_max <= 0);
    assert(rssi_min != rssi_max);
    assert(rssi_min == -100);
    assert(rssi_max == 0);
    assert(rssi_threshold == -80);

    // Reproduces the live 24A446 wifid __WiFiDeviceManagerUnifiedAutoJoinAllowJoinCandidate check:
    // candidate_rssi < threshold_dbm -> rejected as LowRSSI (previously failed because default was +7).
    const int32_t live_known_rssis[] = { -31, -34, -39, -41, -70, -80 };
    for (size_t i = 0; i < sizeof(live_known_rssis) / sizeof(live_known_rssis[0]); ++i) {
        assert(live_known_rssis[i] >= rssi_threshold);
    }
    assert(-81 < rssi_threshold);
    assert(-95 < rssi_threshold);
}

int main(void)
{
    check_rssi_bounds_wire_layout();
    puts("PASS: 24A446 APPLE80211_IOC_RSSI_BOUNDS (ioctl 106) layout and auto-join threshold");
    return 0;
}
