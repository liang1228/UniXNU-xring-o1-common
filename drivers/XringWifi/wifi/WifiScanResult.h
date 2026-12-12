// SPDX-License-Identifier: BSD-2-Clause-Patent
// IO80211 26C5035r scan results use a 0x8e8-byte record, 2048 information-element bytes at 0x8c,
// and a continuous-clock timestamp at 0x8d0. CoreWiFi uses the timestamp to age results.
// Short requests receive the record prefix and the information elements that fit.
#ifndef SHENG_WIFI_SCAN_RESULT_H
#define SHENG_WIFI_SCAN_RESULT_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SHENG_WIFI_SCAN_RESULT_BYTES 0x8e8u
#define SHENG_WIFI_SCAN_ELEMENTS 0x8cu          // where the elements start
#define SHENG_WIFI_SCAN_ELEMENTS_BYTES 2048u
#define SHENG_WIFI_SCAN_TIMESTAMP 0x8d0u

struct sheng_wifi_channel { uint32_t version, channel, flags; };
struct sheng_wifi_scan_result {
    uint32_t version; struct sheng_wifi_channel ch; uint16_t noise_known; int16_t noise, snr, rssi; uint16_t beacon_interval, capability;
    uint8_t bssid[6]; uint8_t rate_count, unused0; uint32_t rates[15]; uint8_t ssid_length, ssid[32], unused1[3]; uint32_t age_ms;
    uint8_t flags, unused2; uint16_t elements_length; uint8_t elements[SHENG_WIFI_SCAN_ELEMENTS_BYTES];
    uint8_t unused3[68];
    uint64_t timestamp;
    uint8_t unused4[16];
};

// When a network heard age_ms ago was heard; now_ns is the clock that counts sleep, read at the hand-out.
static inline uint64_t sheng_wifi_scan_timestamp(uint64_t now_ns, uint32_t age_ms)
{
    const uint64_t age_ns = (uint64_t)age_ms * 1000000u;
    return now_ns > age_ns ? now_ns - age_ns : 0;
}

// The elements a request of request_bytes has room for.
static inline uint16_t sheng_wifi_scan_elements_room(uint32_t request_bytes)
{
    if (request_bytes <= SHENG_WIFI_SCAN_ELEMENTS) return 0;
    const uint32_t room = request_bytes - SHENG_WIFI_SCAN_ELEMENTS;
    return (uint16_t)(room < SHENG_WIFI_SCAN_ELEMENTS_BYTES ? room : SHENG_WIFI_SCAN_ELEMENTS_BYTES);
}

static inline uint16_t sheng_wifi_complete_ie_length(const uint8_t *elements, size_t length, size_t room)
{
    const size_t limit = length < room ? length : room;
    size_t off = 0;
    while (limit - off >= 2u) {
        size_t next = 2u + elements[off + 1u];
        if (next > limit - off) break;
        off += next;
    }
    return (uint16_t)off;
}

// The part of a record that depends on the hand-out: the age and the time heard, and the elements the request has room for.
static inline void sheng_wifi_scan_result_stamp(struct sheng_wifi_scan_result *r, const uint8_t *elements, size_t length, uint32_t age_ms,
                                                uint64_t now_ns, uint32_t request_bytes)
{
    const uint16_t room = sheng_wifi_scan_elements_room(request_bytes);
    r->age_ms = age_ms;
    r->timestamp = sheng_wifi_scan_timestamp(now_ns, age_ms);
    r->elements_length = sheng_wifi_complete_ie_length(elements, length, room);
    if (r->elements_length) memcpy(r->elements, elements, r->elements_length);
}

// IO80211 24A446 Apple80211CopyValue request 106 (APPLE80211_IOC_RSSI_BOUNDS) passes a 16-byte
// struct initialized to {1, 0, 0, 0} and decodes three signed 32-bit dBm values:
//   +0x04 -> RSSI_MIN, +0x08 -> RSSI_MAX, +0x0c -> RSSI_THRESHOLD.
// WiFiDeviceOpen caches RSSI_THRESHOLD in WiFiDevice+0xf8 (otherwise left at WiFiDeviceCreate's
// legacy +7 default), which __WiFiDeviceManagerUnifiedAutoJoinAllowJoinCandidate enforces against
// every candidate's negative dBm RSSI.
#define VIOLIN_WIFI_RSSI_BOUNDS_BYTES 16u
#define VIOLIN_WIFI_RSSI_MIN_DBM (-100)
#define VIOLIN_WIFI_RSSI_MAX_DBM 0
#define VIOLIN_WIFI_RSSI_THRESHOLD_DBM (-80)

struct violin_wifi_rssi_bounds {
    uint32_t version;
    int32_t min_dbm;
    int32_t max_dbm;
    int32_t threshold_dbm;
};

static inline void violin_wifi_fill_rssi_bounds(struct violin_wifi_rssi_bounds *out)
{
    out->version = 1u;
    out->min_dbm = VIOLIN_WIFI_RSSI_MIN_DBM;
    out->max_dbm = VIOLIN_WIFI_RSSI_MAX_DBM;
    out->threshold_dbm = VIOLIN_WIFI_RSSI_THRESHOLD_DBM;
}

// IO80211 24A446 Apple80211FilterMonitoringEvent (0x2c844..0x2c958) issues SIOCSA80211 type 564
// (0x234 = APPLE80211_IOC_FILTER_MONITOR_EVENTS, val=0, len=33): 1-byte flags + 32-byte 256-bit
// event mask. Returning EOPNOTSUPP causes WiFiDeviceScheduleWithQueue to abort before calling
// SCDynamicStoreCreate/SCDynamicStoreSetNotificationKeys, leaving WiFiDevice IPv4/IPv6 routable
// state permanently 0 and triggering Not Primary Interface (1005) disconnects every 60 seconds.
#define VIOLIN_WIFI_FILTER_MONITOR_EVENTS_IOC 564u
#define VIOLIN_WIFI_FILTER_MONITOR_EVENTS_BYTES 33u

struct violin_wifi_filter_monitor_events {
    uint8_t flags;
    uint8_t event_mask[32];
};

static inline int violin_wifi_filter_monitor_events_len_ok(uint32_t req_len)
{
    return req_len >= VIOLIN_WIFI_FILTER_MONITOR_EVENTS_BYTES;
}
#endif
