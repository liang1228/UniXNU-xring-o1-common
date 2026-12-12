// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include "wifi/WifiChannels.h"

static void check_channel_info(bool allow_6g)
{
    static const uint8_t expected[] = {
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
        36, 40, 44, 48, 149, 153, 157, 161, 165,
        5, 21, 37, 53, 69, 85, 101, 117, 133, 149, 165, 181, 197, 213, 229,
    };
    const uint8_t count = allow_6g ? sizeof(expected) : 20;
    uint8_t reply[1 + 10016 + 1];
    uint8_t *const payload = reply + 1;
    memset(reply, 0xa5, sizeof(reply));
    violin_wifi_fill_channel_info(payload, allow_6g);

    // Offsets come from the stock 24A446 IO80211 decoder, independently
    // of the production constants. Check padding and both buffer boundaries.
    assert(reply[0] == 0xa5 && reply[sizeof(reply) - 1] == 0xa5);
    assert(payload[0] == 1);
    assert(payload[12] == count && payload[13] == 0);
    for (uint8_t i = 0; i < count; ++i) {
        assert(payload[0x32e + i] == expected[i]);
        assert(payload[0x1aa0 + i] == (i >= 20));
    }
    assert(payload[0x32e + count] == 0);
    assert(payload[0x1aa0 + count] == 0);
    assert(payload[0x12d0] == 0 && payload[10015] == 0);
}

int main(void)
{
    check_channel_info(false);
    check_channel_info(true);
    puts("PASS: 24A446 channel information and 6 GHz gating");
    return 0;
}
