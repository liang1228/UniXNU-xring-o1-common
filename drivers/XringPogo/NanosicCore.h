/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * NanosicCore.h — Pure C11 Nanosic 8030 Pogo Keyboard/Touchpad Protocol Decoder
 *
 * Verified verbatim against references/violin-v-oss/xiaomi-modules/keyboard_driver/:
 *   - nano_i2c.c (Nanosic_i2c_parse, Nanosic_i2c_specified_packets_detect)
 *   - nano_input.h (HID descriptors: 0x05 Keyboard, 0x06 Consumer, 0x02 Mouse,
 *     0x19 3-finger Precision Touchpad 3683x2175, 0x22/0x23 Vendor/Attach/Hall)
 *
 * Host-side XNU safety invariants (per UniXNU docs/zh/porting/input.md):
 *   - Touchpad contacts with Tip=0 OR TouchValid=0 are sanitized as lifted (tip=0, valid=0)
 *     to prevent stuck pointer/palm gestures in iPadOS IOHIDEventDriver.
 *   - All packet lengths are bounds-checked before reading; malformed packets stop cleanly.
 */
#ifndef NANOSIC_CORE_H
#define NANOSIC_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NANOSIC_I2C_ADDR7              0x4Cu
#define NANOSIC_FRAME_LEN_DEFAULT      66u
#define NANOSIC_TOUCHPAD_MAX_X         3683u
#define NANOSIC_TOUCHPAD_MAX_Y         2175u
#define NANOSIC_TOUCHPAD_MAX_CONTACTS  3u

/* Report IDs from nano_i2c.c:450-549 */
#define NANOSIC_RPT_MOUSE              0x02u /* 8 bytes */
#define NANOSIC_RPT_KEYBOARD           0x05u /* 9 bytes */
#define NANOSIC_RPT_CONSUMER           0x06u /* 5 bytes */
#define NANOSIC_RPT_TOUCHPAD           0x19u /* 27 bytes */
#define NANOSIC_RPT_VENDOR_16          0x22u /* 16 bytes */
#define NANOSIC_RPT_VENDOR_32          0x23u /* 32 bytes */

typedef enum {
    NANOSIC_EVT_NONE = 0,
    NANOSIC_EVT_KEYBOARD,
    NANOSIC_EVT_CONSUMER,
    NANOSIC_EVT_MOUSE,
    NANOSIC_EVT_TOUCHPAD,
    NANOSIC_EVT_ATTACH_STATUS,
    NANOSIC_EVT_HALL_HOLSTER
} nanosic_evt_type_t;

typedef struct {
    uint8_t modifiers;
    uint8_t keys[6];
} nanosic_keyboard_t;

typedef struct {
    uint16_t usage0;
    uint16_t usage1;
} nanosic_consumer_t;

typedef struct {
    uint8_t buttons;
    int16_t dx;
    int16_t dy;
    int16_t wheel;
} nanosic_mouse_t;

typedef struct {
    bool tip;
    bool in_range;
    bool touch_valid;
    uint8_t contact_id;
    uint16_t pressure;
    uint16_t x;
    uint16_t y;
} nanosic_tp_contact_t;

typedef struct {
    uint8_t buttons; /* bit0=left, bit1=right */
    uint8_t contact_count;
    nanosic_tp_contact_t contacts[NANOSIC_TOUCHPAD_MAX_CONTACTS];
} nanosic_touchpad_t;

typedef struct {
    bool connected;
    bool power_ok;
    bool pogo_pin_error;
} nanosic_attach_t;

typedef struct {
    bool holster_near;
} nanosic_hall_t;

typedef struct {
    nanosic_evt_type_t type;
    union {
        nanosic_keyboard_t kbd;
        nanosic_consumer_t consumer;
        nanosic_mouse_t mouse;
        nanosic_touchpad_t touchpad;
        nanosic_attach_t attach;
        nanosic_hall_t hall;
    } u;
} nanosic_event_t;

static inline uint16_t
nanosic_rd_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline int16_t
nanosic_rd_s16_le(const uint8_t *p)
{
    return (int16_t)nanosic_rd_u16_le(p);
}

static inline bool
nanosic_header_valid(const uint8_t *frame, size_t len)
{
    if (frame == NULL || len < 4u) {
        return false;
    }
    if (frame[0] != 0x57u && frame[0] != 0xD7u) {
        return false;
    }
    uint8_t tag = frame[2];
    return (tag == 0x39u || tag == 0x4Au || tag == 0x5Bu || tag == 0x6Cu);
}

/*
 * Parse a Nanosic 8030 I2C frame into up to max_events decoded events.
 * Returns number of decoded events (>= 0), or -1 on invalid frame header.
 */
static inline int
nanosic_parse_frame(const uint8_t *frame, size_t len, nanosic_event_t *out_events, size_t max_events)
{
    if (!nanosic_header_valid(frame, len) || out_events == NULL || max_events == 0u) {
        return -1;
    }

    const uint8_t *p = frame + 3u;
    size_t left = len - 3u;
    size_t emitted = 0u;

    while (left > 0u && emitted < max_events) {
        uint8_t rpt = p[0];
        if (rpt == NANOSIC_RPT_KEYBOARD) {
            if (left < 9u) break;
            nanosic_event_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = NANOSIC_EVT_KEYBOARD;
            ev.u.kbd.modifiers = p[1];
            memcpy(ev.u.kbd.keys, p + 3u, 6u);
            out_events[emitted++] = ev;
            p += 9u;
            left -= 9u;
        } else if (rpt == NANOSIC_RPT_CONSUMER) {
            if (left < 5u) break;
            nanosic_event_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = NANOSIC_EVT_CONSUMER;
            ev.u.consumer.usage0 = nanosic_rd_u16_le(p + 1u);
            ev.u.consumer.usage1 = nanosic_rd_u16_le(p + 3u);
            out_events[emitted++] = ev;
            p += 5u;
            left -= 5u;
        } else if (rpt == NANOSIC_RPT_MOUSE) {
            if (left < 8u) break;
            nanosic_event_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = NANOSIC_EVT_MOUSE;
            ev.u.mouse.buttons = (uint8_t)(p[1] & 0x1Fu);
            ev.u.mouse.dx = nanosic_rd_s16_le(p + 2u);
            ev.u.mouse.dy = nanosic_rd_s16_le(p + 4u);
            ev.u.mouse.wheel = nanosic_rd_s16_le(p + 6u);
            out_events[emitted++] = ev;
            p += 8u;
            left -= 8u;
        } else if (rpt == NANOSIC_RPT_TOUCHPAD) {
            if (left < 27u) break;
            nanosic_event_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = NANOSIC_EVT_TOUCHPAD;
            ev.u.touchpad.buttons = (uint8_t)(p[1] & 0x03u);
            uint8_t cnt = p[26];
            if (cnt > NANOSIC_TOUCHPAD_MAX_CONTACTS) {
                cnt = NANOSIC_TOUCHPAD_MAX_CONTACTS;
            }
            ev.u.touchpad.contact_count = cnt;
            for (size_t i = 0u; i < NANOSIC_TOUCHPAD_MAX_CONTACTS; ++i) {
                const uint8_t *c = p + 2u + i * 8u;
                bool raw_tip = (c[0] & 0x01u) != 0u;
                bool raw_range = (c[0] & 0x02u) != 0u;
                bool raw_valid = (c[0] & 0x04u) != 0u;
                /* Enforce UniXNU input.md palm/lift rule: if !tip or !valid -> clean lift */
                bool active = raw_tip && raw_valid;
                ev.u.touchpad.contacts[i].tip = active;
                ev.u.touchpad.contacts[i].in_range = active && raw_range;
                ev.u.touchpad.contacts[i].touch_valid = active;
                ev.u.touchpad.contacts[i].contact_id = c[1];
                ev.u.touchpad.contacts[i].pressure = nanosic_rd_u16_le(c + 2u);
                uint16_t x = nanosic_rd_u16_le(c + 4u);
                uint16_t y = nanosic_rd_u16_le(c + 6u);
                ev.u.touchpad.contacts[i].x = (x > NANOSIC_TOUCHPAD_MAX_X) ? NANOSIC_TOUCHPAD_MAX_X : x;
                ev.u.touchpad.contacts[i].y = (y > NANOSIC_TOUCHPAD_MAX_Y) ? NANOSIC_TOUCHPAD_MAX_Y : y;
            }
            out_events[emitted++] = ev;
            p += 27u;
            left -= 27u;
        } else if (rpt == NANOSIC_RPT_VENDOR_16 || rpt == NANOSIC_RPT_VENDOR_32) {
            size_t pkt_len = (rpt == NANOSIC_RPT_VENDOR_16) ? 16u : 32u;
            if (left < pkt_len) break;
            /* nano_i2c.c:71-155: p+2 = {source, object, command, ...} */
            uint8_t cmd = p[4];
            if (cmd == 0xA2u) {
                nanosic_event_t ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = NANOSIC_EVT_ATTACH_STATUS;
                uint8_t kstat = p[9];
                ev.u.attach.connected = (kstat & 0x01u) != 0u;
                ev.u.attach.power_ok = (kstat & 0x02u) != 0u;
                ev.u.attach.pogo_pin_error = (kstat & 0x40u) != 0u;
                out_events[emitted++] = ev;
            } else if (cmd == 0xA4u) {
                nanosic_event_t ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = NANOSIC_EVT_HALL_HOLSTER;
                ev.u.hall.holster_near = (p[8] != 0u);
                out_events[emitted++] = ev;
            }
            p += pkt_len;
            left -= pkt_len;
        } else {
            break;
        }
    }

    return (int)emitted;
}

#ifdef __cplusplus
}
#endif

#endif /* NANOSIC_CORE_H */
