// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef VIOLIN_WIFI_CHANNELS_H
#define VIOLIN_WIFI_CHANNELS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Frequencies advertised to Apple80211 in the US domain. The 6 GHz part
// contains preferred scanning channels and requires firmware 6 GHz support.
static const uint16_t violin_wifi_frequencies[] = {
    2412, 2417, 2422, 2427, 2432, 2437, 2442, 2447, 2452, 2457, 2462,
    5180, 5200, 5220, 5240, 5745, 5765, 5785, 5805, 5825,
    5975, 6055, 6135, 6215, 6295, 6375, 6455, 6535, 6615, 6695, 6775, 6855,
    6935, 7015, 7095,
};

static inline uint16_t violin_wifi_frequency_count(bool allow_6g)
{
    return allow_6g ? sizeof(violin_wifi_frequencies) / sizeof(violin_wifi_frequencies[0]) : 20u;
}

static inline uint32_t violin_wifi_channel_number(uint32_t mhz)
{
    if (mhz >= 5935) return mhz == 5935 ? 2 : (mhz - 5950) / 5;
    if (mhz >= 4900) return (mhz - 5000) / 5;
    return mhz == 2484 ? 14 : (mhz - 2407) / 5;
}

// IO80211 24A446 request 207 reads a 16-bit count and parallel 400-entry
// arrays. The band marker distinguishes 6 GHz from the channel-number ranges.
// Leave optional channel metadata zero until the board supplies it.
#define VIOLIN_WIFI_CHANNEL_INFO_SIZE 0x2720u
#define VIOLIN_WIFI_CHANNEL_INFO_COUNT 0x0cu
#define VIOLIN_WIFI_CHANNEL_INFO_NUMBERS 0x32eu
#define VIOLIN_WIFI_CHANNEL_INFO_6GHZ 0x1aa0u

static inline void violin_wifi_fill_channel_info(uint8_t out[VIOLIN_WIFI_CHANNEL_INFO_SIZE], bool allow_6g)
{
    const uint32_t version = 1;
    const uint16_t count = violin_wifi_frequency_count(allow_6g);
    memset(out, 0, VIOLIN_WIFI_CHANNEL_INFO_SIZE);
    memcpy(out, &version, sizeof(version));
    memcpy(out + VIOLIN_WIFI_CHANNEL_INFO_COUNT, &count, sizeof(count));
    for (uint16_t i = 0; i < count; ++i) {
        const uint16_t mhz = violin_wifi_frequencies[i];
        out[VIOLIN_WIFI_CHANNEL_INFO_NUMBERS + i] = (uint8_t)violin_wifi_channel_number(mhz);
        out[VIOLIN_WIFI_CHANNEL_INFO_6GHZ + i] = mhz >= 5935;
    }
}

#endif
