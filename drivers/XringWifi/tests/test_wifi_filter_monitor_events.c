// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wifi/WifiScanResult.h"

static void check_filter_monitor_events_wire_layout(void)
{
    assert(VIOLIN_WIFI_FILTER_MONITOR_EVENTS_IOC == 564u);
    assert(VIOLIN_WIFI_FILTER_MONITOR_EVENTS_BYTES == 33u);
    assert(sizeof(struct violin_wifi_filter_monitor_events) == 33u);
    assert(offsetof(struct violin_wifi_filter_monitor_events, flags) == 0u);
    assert(offsetof(struct violin_wifi_filter_monitor_events, event_mask) == 1u);

    // Exact 24A446 IO80211 Apple80211FilterMonitoringEvent (0x2c844..0x2c958) contract:
    // SIOCSA80211 type=564 (0x234), val=0, len=33 (0x21): 1-byte flags + 32-byte 256-bit mask.
    assert(!violin_wifi_filter_monitor_events_len_ok(0u));
    assert(!violin_wifi_filter_monitor_events_len_ok(32u));
    assert(violin_wifi_filter_monitor_events_len_ok(33u));
    assert(violin_wifi_filter_monitor_events_len_ok(64u));

    uint8_t wire[33];
    memset(wire, 0, sizeof(wire));
    wire[0] = 1u;
    wire[1] = 0x1Eu; /* link/ssid/bssid/power bits */
    wire[2] = 0x06u; /* assoc/scan bits */

    struct violin_wifi_filter_monitor_events parsed;
    memset(&parsed, 0xA5, sizeof(parsed));
    memcpy(&parsed, wire, sizeof(parsed));
    assert(parsed.flags == 1u);
    assert(parsed.event_mask[0] == 0x1Eu);
    assert(parsed.event_mask[1] == 0x06u);
    assert(parsed.event_mask[31] == 0u);
}

int main(void)
{
    check_filter_monitor_events_wire_layout();
    puts("PASS: 24A446 APPLE80211_IOC_FILTER_MONITOR_EVENTS (ioctl 564) layout and length contract");
    return 0;
}
