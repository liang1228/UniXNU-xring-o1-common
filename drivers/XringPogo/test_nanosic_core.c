/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan TDD for NanosicCore.h (Nanosic 8030 Pogo protocol decoder) */

#include "NanosicCore.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_header_validation(void)
{
    uint8_t bad1[8] = { 0x00u, 0x01u, 0x39u, 0x05u, 0, 0, 0, 0 };
    uint8_t bad2[8] = { 0x57u, 0x01u, 0x00u, 0x05u, 0, 0, 0, 0 };
    uint8_t bad3[8] = { 0x57u, 0x01u, 0x99u, 0x05u, 0, 0, 0, 0 };
    uint8_t ok1[8]  = { 0x57u, 0x01u, 0x39u, 0x00u, 0, 0, 0, 0 };
    uint8_t ok2[8]  = { 0xD7u, 0x02u, 0x6Cu, 0x00u, 0, 0, 0, 0 };
    nanosic_event_t ev[4];

    assert(nanosic_parse_frame(bad1, sizeof(bad1), ev, 4u) == -1);
    assert(nanosic_parse_frame(bad2, sizeof(bad2), ev, 4u) == -1);
    assert(nanosic_parse_frame(bad3, sizeof(bad3), ev, 4u) == -1);
    assert(nanosic_parse_frame(ok1, 3u, ev, 4u) == -1);
    assert(nanosic_parse_frame(ok1, sizeof(ok1), ev, 4u) == 0);
    assert(nanosic_parse_frame(ok2, sizeof(ok2), ev, 4u) == 0);
}

static void test_keyboard_and_consumer_chained(void)
{
    uint8_t frame[3u + 9u + 5u] = {
        0x57u, 0x10u, 0x39u,
        /* Report 0x05 Keyboard: Left Shift (0x02), Up Arrow (0x52) */
        0x05u, 0x02u, 0x00u, 0x52u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
        /* Report 0x06 Consumer: Volume Up (0x00E9) */
        0x06u, 0xE9u, 0x00u, 0x00u, 0x00u,
    };
    nanosic_event_t ev[4];
    int n = nanosic_parse_frame(frame, sizeof(frame), ev, 4u);
    assert(n == 2);
    assert(ev[0].type == NANOSIC_EVT_KEYBOARD);
    assert(ev[0].u.kbd.modifiers == 0x02u);
    assert(ev[0].u.kbd.keys[0] == 0x52u);
    assert(ev[1].type == NANOSIC_EVT_CONSUMER);
    assert(ev[1].u.consumer.usage0 == 0x00E9u);
    assert(ev[1].u.consumer.usage1 == 0x0000u);
}

static void test_mouse_signed_deltas(void)
{
    uint8_t frame[3u + 8u] = {
        0x57u, 0x11u, 0x4Au,
        0x02u, 0x01u, 0xF6u, 0xFFu, /* dx = -10 */
        0x14u, 0x00u,               /* dy = +20 */
        0xFFu, 0xFFu,               /* wheel = -1 */
    };
    nanosic_event_t ev[2];
    int n = nanosic_parse_frame(frame, sizeof(frame), ev, 2u);
    assert(n == 1);
    assert(ev[0].type == NANOSIC_EVT_MOUSE);
    assert(ev[0].u.mouse.buttons == 1u);
    assert(ev[0].u.mouse.dx == -10);
    assert(ev[0].u.mouse.dy == 20);
    assert(ev[0].u.mouse.wheel == -1);
}

static void test_touchpad_and_palm_lift_guard(void)
{
    uint8_t frame[3u + 27u];
    memset(frame, 0, sizeof(frame));
    frame[0] = 0x57u;
    frame[1] = 0x20u;
    frame[2] = 0x5Bu;
    uint8_t *p = frame + 3u;
    p[0] = 0x19u;
    p[1] = 0x01u; /* left button */

    /* Contact 0: active valid finger (Tip=1, InRange=1, Valid=1 = 0x07), X=1800, Y=1000 */
    p[2 + 0] = 0x07u;
    p[2 + 1] = 1u;
    p[2 + 2] = 0x50u; p[2 + 3] = 0x00u;
    p[2 + 4] = (uint8_t)(1800u & 0xFFu); p[2 + 5] = (uint8_t)(1800u >> 8);
    p[2 + 6] = (uint8_t)(1000u & 0xFFu); p[2 + 7] = (uint8_t)(1000u >> 8);

    /* Contact 1: PALM REJECTION case (Tip=1, InRange=1, TouchValid=0 = 0x03) -> MUST sanitize to lifted! */
    p[10 + 0] = 0x03u;
    p[10 + 1] = 2u;
    p[10 + 4] = 0xFFu; p[10 + 5] = 0x1Fu; /* out-of-range X -> clamped to 3683 */
    p[10 + 6] = 0xFFu; p[10 + 7] = 0x1Fu; /* out-of-range Y -> clamped to 2175 */

    p[26] = 2u;

    nanosic_event_t ev[2];
    int n = nanosic_parse_frame(frame, sizeof(frame), ev, 2u);
    assert(n == 1);
    assert(ev[0].type == NANOSIC_EVT_TOUCHPAD);
    assert(ev[0].u.touchpad.buttons == 1u);
    assert(ev[0].u.touchpad.contact_count == 2u);
    assert(ev[0].u.touchpad.contacts[0].tip == true);
    assert(ev[0].u.touchpad.contacts[0].touch_valid == true);
    assert(ev[0].u.touchpad.contacts[0].x == 1800u);
    assert(ev[0].u.touchpad.contacts[0].y == 1000u);
    /* Contact 1 sanitized cleanly for iPadOS (Tip=0, TouchValid=0) and clamped */
    assert(ev[0].u.touchpad.contacts[1].tip == false);
    assert(ev[0].u.touchpad.contacts[1].touch_valid == false);
    assert(ev[0].u.touchpad.contacts[1].x == NANOSIC_TOUCHPAD_MAX_X);
    assert(ev[0].u.touchpad.contacts[1].y == NANOSIC_TOUCHPAD_MAX_Y);
}

static void test_vendor_attach_and_hall(void)
{
    uint8_t frame[3u + 16u + 16u];
    memset(frame, 0, sizeof(frame));
    frame[0] = 0xD7u;
    frame[1] = 0x33u;
    frame[2] = 0x6Cu;

    /* Vendor 0x22 #1: command 0xA2 (connected=1, power=1, pogo_err=0 -> 0x03 at p[9]) */
    uint8_t *v1 = frame + 3u;
    v1[0] = 0x22u;
    v1[4] = 0xA2u;
    v1[9] = 0x03u;

    /* Vendor 0x22 #2: command 0xA4 (holster_near=1 at p[8]) */
    uint8_t *v2 = frame + 3u + 16u;
    v2[0] = 0x22u;
    v2[4] = 0xA4u;
    v2[8] = 0x01u;

    nanosic_event_t ev[4];
    int n = nanosic_parse_frame(frame, sizeof(frame), ev, 4u);
    assert(n == 2);
    assert(ev[0].type == NANOSIC_EVT_ATTACH_STATUS);
    assert(ev[0].u.attach.connected && ev[0].u.attach.power_ok && !ev[0].u.attach.pogo_pin_error);
    assert(ev[1].type == NANOSIC_EVT_HALL_HOLSTER);
    assert(ev[1].u.hall.holster_near == true);
}

int main(void)
{
    test_header_validation();
    test_keyboard_and_consumer_chained();
    test_mouse_signed_deltas();
    test_touchpad_and_palm_lift_guard();
    test_vendor_attach_and_hall();
    printf("PASS: test_nanosic_core (5/5 suites)\n");
    return 0;
}
