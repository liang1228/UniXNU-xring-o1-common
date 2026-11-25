// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringGpio — XRING O1 Custom DW APB GPIO Helper
 *
 * XRING O1 custom register offsets (verified against platform/O1/DW_apb_gpio_header.h
 * and live Stage-7A probe across all 6 banks GPIO0..5 with VER_ID_CODE=0x3231352a):
 *   +0x04  GPIO_SWPORTA_DDR      (direction: 1=output, 0=input)
 *   +0x08  GPIO_SWPORTA_DR0      (pins  0..15 data, hiword bits 31..16 = write mask)
 *   +0x0C  GPIO_SWPORTA_DR1      (pins 16..31 data, hiword bits 31..16 = write mask)
 *   +0x30  GPIO_INTEN
 *   +0x50  GPIO_EXT_PORTA        (live external pin state)
 *   +0x6C  GPIO_VER_ID_CODE      (0x3231352a = v2.15a)
 */
#ifndef XRING_GPIO_H
#define XRING_GPIO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

extern volatile uint32_t xring_gpio_banks_ready;

/* Discover /arm-io/gpio0..5 from ADT, verify VER_ID_CODE, and log board GPIO snapshot (read-only). */
uint32_t xring_gpio_probe_all(void);

/* Read live pin level (0 or 1) from EXT_PORTA for global GPIO index 0..191. */
bool xring_gpio_read_pin(uint32_t gpio, uint32_t *outVal);

/* Drive global GPIO index 0..191 as output (sets hiword-masked DR0/DR1 before DDR). */
bool xring_gpio_set_output(uint32_t gpio, bool high);

#ifdef __cplusplus
}
#endif

#endif /* XRING_GPIO_H */
