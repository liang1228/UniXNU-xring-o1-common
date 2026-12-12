/*
 * XringTimebase24Core.h — Freestanding C11 core for 38.4 MHz -> 24.0 MHz (5/8)
 * Mach timebase scaling (Wave 2.7, XRING O1 / Xiaomi Pad 7S Pro "violin").
 *
 * Clean-room freestanding reference & Host-TDD oracle matching the 2-file XNU
 * patch (pexpert/arm/pe_identify_machine.c + osfmk/arm64/machine_routines.c).
 */
#ifndef XRING_TIMEBASE24_CORE_H
#define XRING_TIMEBASE24_CORE_H

#include <stdbool.h>
#include <stdint.h>

#define XRING_TB24_NO_SHIFT     64u
#define XRING_TB24_TARGET_HZ    24000000u
#define XRING_TB24_VIOLIN_HZ    38400000u
#define XRING_TB24_DEC_MAX      0x7fffffffu

typedef struct {
    uint32_t num;
    uint32_t den;
    uint32_t den_shift;     /* log2(den) when den is power of 2, else 64 */
    uint64_t num_inverse;   /* ceil(2^64 / num) when num > 1, else 0 */
    uint64_t reported_hz;
} xring_tb24_state_t;

static inline uint64_t
xring_tb24_gcd64(uint64_t a, uint64_t b)
{
    while (b != 0ULL) {
        const uint64_t r = a % b;
        a = b;
        b = r;
    }
    return a;
}

/*
 * Initialize timebase scaling state from hardware frequency and optional
 * boot-arg ("timebase-hz").
 *  - If boot_arg_present && boot_arg_hz == 0: kill-switch, stay unscaled.
 *  - If boot_arg_present && boot_arg_hz != 0: scale to boot_arg_hz.
 *  - If !boot_arg_present && hw_hz == 38400000: auto-scale to 24000000 (5/8).
 *  - Otherwise (e.g. QEMU 62.5 MHz, native 24 MHz): stay unscaled (1/1).
 */
static inline void
xring_tb24_init(xring_tb24_state_t *st,
                uint64_t hw_hz,
                bool boot_arg_present,
                uint32_t boot_arg_hz)
{
    st->num = 1u;
    st->den = 1u;
    st->den_shift = 0u;
    st->num_inverse = 0ULL;
    st->reported_hz = hw_hz;

    if (hw_hz == 0ULL) {
        return;
    }

    uint32_t target = 0u;
    if (boot_arg_present) {
        if (boot_arg_hz == 0u) {
            return; /* Explicit kill-switch: timebase-hz=0 */
        }
        target = boot_arg_hz;
    } else if (hw_hz == XRING_TB24_VIOLIN_HZ) {
        target = XRING_TB24_TARGET_HZ;
    } else {
        return; /* Non-38.4 MHz hosts (e.g. QEMU 62.5 MHz) untouched by default */
    }

    if ((uint64_t)target == hw_hz) {
        return;
    }

    const uint64_t g = xring_tb24_gcd64((uint64_t)target, hw_hz);
    const uint64_t num64 = (uint64_t)target / g;
    const uint64_t den64 = hw_hz / g;
    if (num64 == 0ULL || den64 == 0ULL || num64 > 0xffffULL || den64 > 0xffffULL) {
        return;
    }

    const uint32_t num = (uint32_t)num64;
    const uint32_t den = (uint32_t)den64;
    uint32_t shift = XRING_TB24_NO_SHIFT;
    if ((den & (den - 1u)) == 0u) {
        shift = (uint32_t)__builtin_ctz(den);
    }

    st->den_shift = shift;
    st->num_inverse = (num > 1u) ? (UINT64_MAX / (uint64_t)num + 1ULL) : 0ULL;
    st->num = num;
    st->den = den;
    st->reported_hz = (uint64_t)target;
}

static inline bool
xring_tb24_is_scaled(const xring_tb24_state_t *st)
{
    return st->num != st->den;
}

/*
 * floor(counter * num / den), overflow-free across all 64-bit counters,
 * zero division when den is a power of two (8 = 1 << 3 on violin).
 */
static inline uint64_t
xring_tb24_from_counter(const xring_tb24_state_t *st, uint64_t counter)
{
    const uint64_t num = st->num;
    const uint64_t den = st->den;
    const uint32_t shift = st->den_shift;

    if (num == den) {
        return counter;
    }
    if (shift != XRING_TB24_NO_SHIFT) {
        return (counter >> shift) * num + (((counter & (den - 1ULL)) * num) >> shift);
    }
    return (counter / den) * num + ((counter % den) * num) / den;
}

/*
 * ceil(dec_value * den / num), clamped to 0x7fffffff, zero division via
 * 128-bit high-half multiply with ceil(2^64 / num).
 */
static inline uint32_t
xring_tb24_dec_to_counter(const xring_tb24_state_t *st, uint32_t dec_value)
{
    if (!xring_tb24_is_scaled(st)) {
        return dec_value;
    }

    const uint64_t num = st->num;
    const uint64_t den = st->den;
    const uint64_t inv = st->num_inverse;
    const uint64_t ticks = (uint64_t)dec_value * den + num - 1ULL;
    uint64_t out;

    if (inv != 0ULL) {
        out = (uint64_t)(((__uint128_t)ticks * (__uint128_t)inv) >> 64);
    } else {
        out = ticks / num;
    }

    if (out > XRING_TB24_DEC_MAX) {
        out = XRING_TB24_DEC_MAX;
    }
    return (uint32_t)out;
}

/*
 * Convert positive hardware TVAL back to timebase ticks; expired (negative)
 * TVAL values stay untouched.
 */
static inline uint32_t
xring_tb24_dec_from_counter(const xring_tb24_state_t *st, uint32_t raw_dec)
{
    if (xring_tb24_is_scaled(st) && (int32_t)raw_dec > 0) {
        const uint64_t ticks = xring_tb24_from_counter(st, (uint64_t)raw_dec);
        return (ticks > XRING_TB24_DEC_MAX) ? XRING_TB24_DEC_MAX : (uint32_t)ticks;
    }
    return raw_dec;
}

#endif /* XRING_TIMEBASE24_CORE_H */
