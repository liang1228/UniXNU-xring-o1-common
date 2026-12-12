// SPDX-License-Identifier: BSD-2-Clause-Patent
// What WifiNet.cpp does with the networks the Wi-Fi module holds and with a scan request while a network is joined. Host-tested by
// tests/wifi_scan_policy_host.c.
// - The module holds the networks of its last scan, each with the time since it was last heard (nw_wifi_bss_get). The system's list
//   of networks shows what a scan hands it, of any age, so a held network not heard for SHENG_WIFI_HELD_MS is not handed out: one
//   whose access point went out of range leaves the list. The joined network reads an age of 0 while its link is up.
// - While a join is under way, and for SHENG_WIFI_LINK_SETTLE_MS after the link came up, a scan is answered from the held networks:
//   off the channel the access point's handshake frames and the DHCP answers are missed.
// - On a settled link a scan goes on the air; the firmware returns to the access point's channel between the channels it visits.
//   The system asks for the channels in batches and several of its clients ask in turn, about every 7 s in all, so a request whose
//   channels were all on the air within SHENG_WIFI_RESCAN_MS is answered from the held networks.
#ifndef SHENG_WIFI_SCAN_POLICY_H
#define SHENG_WIFI_SCAN_POLICY_H
#include <stddef.h>
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#define SHENG_WIFI_HELD_MS 60000u
#define SHENG_WIFI_LINK_SETTLE_MS 15000u
#define SHENG_WIFI_RESCAN_MS 20000u
#define SHENG_WIFI_AIR_CHANNELS 64u
#define SHENG_WIFI_FAST_CACHE_EVENT_MS 100u
#define SHENG_WIFI_JOINED_CACHE_EVENT_MS 2000u

// When each channel was last scanned on the air, in ms of a clock that starts above 0; 0: not yet. Zero-initialised.
struct sheng_wifi_air {
    uint64_t every_ms;                           // a scan that named no channel: every channel
    uint32_t mhz[SHENG_WIFI_AIR_CHANNELS];
    uint64_t at_ms[SHENG_WIFI_AIR_CHANNELS];
};
enum sheng_wifi_link {ShengWifiLinkNone, ShengWifiLinkJoining, ShengWifiLinkUp};
enum sheng_wifi_scan_action {ShengWifiScanOnAir = 0, ShengWifiScanCachedEvent = 1};

static inline bool sheng_wifi_held_stale(uint32_t age_ms) {return age_ms > SHENG_WIFI_HELD_MS;}

// A scan of these channels (count 0: of every channel) went on the air at now_ms. A channel beyond the places takes the oldest one.
static inline void sheng_wifi_air_mark(struct sheng_wifi_air *air, const uint32_t *mhz, size_t count, uint64_t now_ms)
{
    if (!count) {
        air->every_ms = now_ms;
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        size_t place = 0;
        for (size_t slot = 0; slot < SHENG_WIFI_AIR_CHANNELS; ++slot) {
            if (air->mhz[slot] == mhz[i]) {
                place = slot;
                break;
            }
            if (air->at_ms[slot] < air->at_ms[place]) place = slot;   // an empty place is the oldest
        }
        air->mhz[place] = mhz[i];
        air->at_ms[place] = now_ms;
    }
}

static inline bool sheng_wifi_air_recent(uint64_t at_ms, uint64_t now_ms)
{
    return at_ms && now_ms >= at_ms && now_ms - at_ms < SHENG_WIFI_RESCAN_MS;
}

static inline bool sheng_wifi_air_channels_recent(const struct sheng_wifi_air *air, const uint32_t *mhz, size_t count, uint64_t now_ms)
{
    if (sheng_wifi_air_recent(air->every_ms, now_ms)) return true;
    if (!count) return false;
    for (size_t i = 0; i < count; ++i) {
        size_t slot = 0;
        while (slot < SHENG_WIFI_AIR_CHANNELS && air->mhz[slot] != mhz[i]) ++slot;
        if (slot == SHENG_WIFI_AIR_CHANNELS || !sheng_wifi_air_recent(air->at_ms[slot], now_ms)) return false;
    }
    return true;
}

// Whether a scan request goes on the air. link_ms: how long the link has been up; held: there are held networks to answer with;
// mhz, count: the channels asked for (count 0: every channel).
static inline bool sheng_wifi_scan_on_air(const struct sheng_wifi_air *air, enum sheng_wifi_link link, uint64_t link_ms, bool held,
                                          const uint32_t *mhz, size_t count, uint64_t now_ms)
{
    if (link == ShengWifiLinkNone || !held) return true;
    if (link == ShengWifiLinkJoining || link_ms < SHENG_WIFI_LINK_SETTLE_MS) return false;
    return !sheng_wifi_air_channels_recent(air, mhz, count, now_ms);
}

// Unified scan dispatch for iPadOS 27 (24A446): every accepted scan request (including scan_type=3
// APPLE80211_SCAN_TYPE_FAST / cached) MUST end with kEvScanDone (event 10) because card cap bit 46
// (SHENG_WIFI_CAP_SCAN_DONE_EVENT) is advertised. Never answer from a 100%-stale cache.
static inline enum sheng_wifi_scan_action sheng_wifi_scan_decide(
    const struct sheng_wifi_air *air, enum sheng_wifi_link link, uint64_t link_ms,
    bool has_fresh_held, const uint32_t *mhz, size_t count, uint64_t now_ms,
    uint32_t scan_type, uint32_t *cache_delay_ms)
{
    if (cache_delay_ms) *cache_delay_ms = 0u;
    if (!has_fresh_held) return ShengWifiScanOnAir;
    if (link == ShengWifiLinkNone) {
        if (scan_type == 3u && sheng_wifi_air_channels_recent(air, mhz, count, now_ms)) {
            if (cache_delay_ms) *cache_delay_ms = SHENG_WIFI_FAST_CACHE_EVENT_MS;
            return ShengWifiScanCachedEvent;
        }
        return ShengWifiScanOnAir;
    }
    if (sheng_wifi_scan_on_air(air, link, link_ms, has_fresh_held, mhz, count, now_ms)) {
        return ShengWifiScanOnAir;
    }
    if (cache_delay_ms) *cache_delay_ms = SHENG_WIFI_JOINED_CACHE_EVENT_MS;
    return ShengWifiScanCachedEvent;
}
#endif
