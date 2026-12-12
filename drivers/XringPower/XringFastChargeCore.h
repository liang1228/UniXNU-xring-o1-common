/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringFastChargeCore.h — Pure C11 Freestanding Fast-Charge Hardware Constants,
 * Stage 0 Read-Only Probe Decoders, HV Isolation Interlock & Diagnostics Formatter.
 *
 * Verified verbatim against MiCode violin-v-oss (commit 99a9aff00a2856f065954672660bd0fe0ad0a064):
 *   - SC660X TCPC PHY (I2C6 @ 0x62): std_tcpci_v10.h + tcpc_sc660x.c (VID=0x311C, PID=0x6600)
 *   - SC6601A Buck Charger (I2C6 @ 0x61): subpmic.h + subpmic_sc6601a_driver.c
 *   - Dual SC8585 Charge Pumps (I2C20 @ 0x6E Master, I2C9 @ 0x6F Slave): sc8581_reg.h + sc8581.c
 *   - Non-uniform O81A GPIO & non-secure PERI_IOM (< 0x800): pinctrl-o1.c + xring_o1_pinctrl.dtsi
 */
#ifndef XRING_FAST_CHARGE_CORE_H
#define XRING_FAST_CHARGE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "XringBatteryCore.h"
#include "XringBatteryV2FixCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. O81A Non-Uniform GPIO Coordinates & Non-Secure PERI_IOM Pinmux Offsets
 * ========================================================================= */
#define XRING_FC_GPIO_TCPC_INT_BANK       2u  /* PAD_GPIO_071 = dw_gpio2[7] */
#define XRING_FC_GPIO_TCPC_INT_BIT        7u
#define XRING_FC_GPIO_SC6601A_INT_BANK    2u  /* PAD_GPIO_072 = dw_gpio2[8] */
#define XRING_FC_GPIO_SC6601A_INT_BIT     8u
#define XRING_FC_GPIO_CP_M_INT_BANK       1u  /* PAD_GPIO_047 = dw_gpio1[15] */
#define XRING_FC_GPIO_CP_M_INT_BIT        15u
#define XRING_FC_GPIO_CP_S_INT_BANK       0u  /* PAD_GPIO_002 = dw_gpio0[2] */
#define XRING_FC_GPIO_CP_S_INT_BIT        2u

#define XRING_FC_GPIO_CP_M_NLPM_BANK      3u  /* PAD_GPIO_107 = dw_gpio3[26] */
#define XRING_FC_GPIO_CP_M_NLPM_BIT       26u
#define XRING_FC_PERI_IOM_GPIO107_MUX     0x0BCu /* 188 < 0x800 NON-SECURE, func 0 = GPIO */

#define XRING_FC_GPIO_CP_S_NLPM_BANK      4u  /* PAD_GPIO_119 = dw_gpio4[6] */
#define XRING_FC_GPIO_CP_S_NLPM_BIT       6u
#define XRING_FC_PERI_IOM_GPIO119_MUX     0x0E4u /* 228 < 0x800 NON-SECURE, func 0 = GPIO */

#define XRING_FC_GPIO_VBUSP_BANK          6u  /* PAD_GPIO_212 = dw_gpio6[29] */
#define XRING_FC_GPIO_VBUSP_BIT           29u
#define XRING_FC_PERI_IOM_GPIO212_MUX     0x1A4u /* 420 < 0x800 NON-SECURE, func 0 = GPIO */

#define XRING_FC_VBUSP_CONNECTED          0u  /* RESUME_BUCK_VBUS_GPIO_VAL */
#define XRING_FC_VBUSP_HV_ISOLATED        1u  /* CUTOFF_BUCK_VBUS_GPIO_VAL */

/* =========================================================================
 * 2. SC660X USB-PD 3.0 TCPC PHY (I2C6 @ 0x62)
 * ========================================================================= */
#define XRING_SC660X_TCPC_ADDR7           0x62u
#define XRING_SC660X_TCPC_VID             0x311Cu
#define XRING_SC660X_TCPC_PID             0x6600u

#define XRING_TCPCI_REG_VID               0x00u
#define XRING_TCPCI_REG_PID               0x02u
#define XRING_TCPCI_REG_DID               0x04u
#define XRING_TCPCI_REG_TYPEC_REV         0x06u
#define XRING_TCPCI_REG_PD_REV            0x08u
#define XRING_TCPCI_REG_ALERT             0x10u
#define XRING_TCPCI_REG_ALERT_MASK        0x12u
#define XRING_TCPCI_REG_TCPC_CTRL         0x19u
#define XRING_TCPCI_REG_ROLE_CTRL         0x1Au
#define XRING_TCPCI_REG_FAULT_CTRL        0x1Bu
#define XRING_TCPCI_REG_POWER_CTRL        0x1Cu
#define XRING_TCPCI_REG_CC_STATUS         0x1Du
#define XRING_TCPCI_REG_POWER_STATUS      0x1Eu
#define XRING_TCPCI_REG_FAULT_STATUS      0x1Fu
#define XRING_TCPCI_REG_COMMAND           0x23u
#define XRING_TCPCI_REG_MSG_HDR_INFO      0x2Eu
#define XRING_TCPCI_REG_RX_DETECT         0x2Fu
#define XRING_TCPCI_REG_RX_BYTE_CNT       0x30u
#define XRING_TCPCI_REG_RX_BUF_FRAME_TYPE 0x31u
#define XRING_TCPCI_REG_RX_HDR            0x32u
#define XRING_TCPCI_REG_RX_DATA           0x34u
#define XRING_TCPCI_REG_TRANSMIT          0x50u
#define XRING_TCPCI_REG_TX_BYTE_CNT       0x51u

/* CC_STATUS bit decoding (TCPCI v1.0) */
#define XRING_TCPCI_CC_STAT_TOGGLING      (1u << 5)
#define XRING_TCPCI_CC_STAT_TERM_RD       (1u << 4) /* 1 = Sink Rd presented */
#define XRING_TCPCI_CC_STATE_OPEN         0u
#define XRING_TCPCI_CC_STATE_SNK_DEF      1u /* 500 mA USB Default Rp */
#define XRING_TCPCI_CC_STATE_SNK_1P5A     2u /* 1.5 A Rp */
#define XRING_TCPCI_CC_STATE_SNK_3P0A     3u /* 3.0 A Rp */

/* =========================================================================
 * 3. SC6601A Buck Charger Extended Registers (I2C6 @ 0x61)
 * ========================================================================= */
#define XRING_SC_REG_VAC_VBUS_OVP         0x04u
#define XRING_SC_REG_HK_CTRL              0x07u
#define XRING_SC_REG_HK_CTRL2             0x08u
#define XRING_SC_REG_HK_FLT_STAT          0x0Cu
#define XRING_SC_REG_HK_ADC_CTRL          0x0Fu /* 2 bytes: 0x0F (EN/FREEZE), 0x10 (CH_DIS) */
#define XRING_SC_REG_VSYS_MIN             0x30u
#define XRING_SC_REG_VBAT                 0x31u
#define XRING_SC_REG_ICHG_CC              0x32u
#define XRING_SC_REG_VINDPM               0x33u
#define XRING_SC_REG_IINDPM               0x34u
#define XRING_SC_REG_CHG_CTRL             0x3Cu
#define XRING_SC_REG_CHG_FLT_STAT         0x50u

/* =========================================================================
 * 4. Dual SC8585 Charge Pumps (Master I2C20 @ 0x6E, Slave I2C9 @ 0x6F)
 * ========================================================================= */
#define XRING_SC8585_MASTER_ADDR7         0x6Eu
#define XRING_SC8585_SLAVE_ADDR7          0x6Fu
#define XRING_SC8585_DEV_ID               0x85u
#define XRING_SC8581_DEV_ID               0x81u
#define XRING_SC8561_DEV_ID               0x61u

#define XRING_CP_REG_BAT_OVP              0x01u
#define XRING_CP_REG_BAT_OCP              0x02u
#define XRING_CP_REG_USB_OVP              0x03u
#define XRING_CP_REG_BUS_OVP              0x05u
#define XRING_CP_REG_BUS_OCP              0x06u
#define XRING_CP_REG_BUS_UCP              0x07u
#define XRING_CP_REG_PMID2OUT_OVP         0x08u
#define XRING_CP_REG_PMID2OUT_UVP         0x09u
#define XRING_CP_REG_STAT0                0x0Au
#define XRING_CP_REG_CTRL0                0x0Bu
#define XRING_CP_REG_FSW                  0x0Cu
#define XRING_CP_REG_WDT_SS               0x0Du
#define XRING_CP_REG_MODE                 0x0Eu
#define XRING_CP_REG_OVPGATE_STAT         0x0Fu
#define XRING_CP_REG_INSERT_STAT          0x10u
#define XRING_CP_REG_FLT_FLAG             0x13u
#define XRING_CP_REG_ADC_CTRL             0x15u
#define XRING_CP_REG_ADC_IBUS_H           0x17u
#define XRING_CP_REG_ADC_VBUS_H           0x19u
#define XRING_CP_REG_ADC_VUSB_H           0x1Bu
#define XRING_CP_REG_ADC_VOUT_H           0x1Fu
#define XRING_CP_REG_ADC_VBAT_H           0x21u
#define XRING_CP_REG_ADC_IBAT_H           0x23u
#define XRING_CP_REG_ADC_TDIE_H           0x27u
#define XRING_CP_REG_RESONANCE            0x42u
#define XRING_CP_REG_DEV_ID               0x6Eu

#define XRING_CP_MODE_4_1                 0u
#define XRING_CP_MODE_2_1                 1u
#define XRING_CP_MODE_1_1                 2u

/* Hardware safety limits (enforced across all stages) */
#define XRING_FC_HV_INTERLOCK_REQ_MV      12500u /* MUST isolate vbusp=1 before requesting > 12.5V */
#define XRING_FC_HV_INTERLOCK_RELEASE_MV  12000u /* MUST NOT clear vbusp=0 while VBUS >= 12.0V */

/* =========================================================================
 * 5. Stage 0 Read-Only Probe Snapshots
 * ========================================================================= */
typedef struct {
    bool     valid;
    uint16_t vid;
    uint16_t pid;
    uint16_t did;
    uint16_t typec_rev;
    uint16_t pd_rev;
    uint16_t alert;
    uint16_t alert_mask;
    uint8_t  tcpc_ctrl;
    uint8_t  role_ctrl;
    uint8_t  power_ctrl;
    uint8_t  cc_status;
    uint8_t  power_status;
    uint8_t  fault_status;
    uint8_t  msg_hdr_info;
    uint8_t  rx_detect;
} xring_fc_tcpc_ro_t;

typedef struct {
    bool     valid;
    uint8_t  addr7;
    uint8_t  dev_id;
    uint8_t  reg01_bat_ovp;
    uint8_t  reg03_usb_ovp;
    uint8_t  reg05_bus_ovp;
    uint8_t  reg06_bus_ocp;
    uint8_t  reg0a_stat0;
    uint8_t  reg0b_ctrl0;
    uint8_t  reg0c_fsw;
    uint8_t  reg0d_wdt;
    uint8_t  reg0e_mode;
    uint8_t  reg0f_ovpgate;
    uint8_t  reg10_insert;
    uint8_t  reg13_flt;
    uint8_t  reg15_adc_ctrl;
    uint16_t raw_ibus_be;
    uint16_t raw_vbus_be;
    uint16_t raw_vusb_be;
    uint16_t raw_vbat_be;
    uint16_t raw_tdie_be;
} xring_fc_cp_ro_t;

typedef struct {
    bool    valid;
    uint8_t reg04_ovp;
    uint8_t reg07_hk_ctrl;
    uint8_t reg08_hk_ctrl2;
    uint8_t reg0c_hk_flt;
    uint8_t reg0f_adc_ctrl0;
    uint8_t reg10_adc_ctrl1;
    uint8_t reg31_vbat;
    uint8_t reg32_ichg;
    uint8_t reg33_vindpm;
    uint8_t reg34_iindpm;
    uint8_t reg3c_chg_ctrl;
    uint8_t reg50_chg_flt;
} xring_fc_sc6601a_cfg_ro_t;

typedef struct {
    uint32_t banks_ready_count;
    uint32_t banks_ready_mask;
    uint32_t valid_bits_mask; /* bit0=g107, bit1=g119, bit2=g212, bit3=g71, bit4=g72, bit5=g47, bit6=g2 */
    uint8_t  g107_cp_m_nlpm;
    uint8_t  g119_cp_s_nlpm;
    uint8_t  g212_vbusp;
    uint8_t  g071_tcpc_int;
    uint8_t  g072_sc_int;
    uint8_t  g047_cp_m_int;
    uint8_t  g002_cp_s_int;
    uint32_t g6_ddr;
    uint32_t g6_ext;
    uint32_t mux_valid_mask; /* bit0=g107, bit1=g119, bit2=g212 */
    uint32_t mux_g107;
    uint32_t mux_g119;
    uint32_t mux_g212;
} xring_fc_gpio_ro_t;

typedef struct {
    uint32_t                 fc_stage_cfg;
    uint32_t                 selftest_ok;
    uint32_t                 probe_count;
    xring_fc_tcpc_ro_t       tcpc;
    xring_fc_cp_ro_t         cp_master;
    xring_fc_cp_ro_t         cp_slave;
    xring_fc_sc6601a_cfg_ro_t sc_cfg;
    xring_fc_gpio_ro_t       gpio;
} xring_fc_stage0_probe_t;

/* =========================================================================
 * 6. Pure C11 Decoders & Hardware Safety Interlocks
 * ========================================================================= */
static inline bool
xring_fc_tcpc_id_valid(uint16_t vid, uint16_t pid)
{
    return (vid == XRING_SC660X_TCPC_VID) && (pid == XRING_SC660X_TCPC_PID);
}

static inline uint8_t
xring_fc_tcpc_cc1_state(uint8_t cc_status)
{
    return (uint8_t)(cc_status & 0x03u);
}

static inline uint8_t
xring_fc_tcpc_cc2_state(uint8_t cc_status)
{
    return (uint8_t)((cc_status >> 2) & 0x03u);
}

/* Returns true if CC_STATUS indicates a Sink-side Rp attachment on CC1 or CC2 (not toggling). */
static inline bool
xring_fc_tcpc_sink_attached(uint8_t cc_status)
{
    if ((cc_status & XRING_TCPCI_CC_STAT_TOGGLING) != 0u) {
        return false;
    }
    if ((cc_status & XRING_TCPCI_CC_STAT_TERM_RD) == 0u) {
        return false;
    }
    uint8_t cc1 = xring_fc_tcpc_cc1_state(cc_status);
    uint8_t cc2 = xring_fc_tcpc_cc2_state(cc_status);
    return (cc1 != XRING_TCPCI_CC_STATE_OPEN) || (cc2 != XRING_TCPCI_CC_STATE_OPEN);
}

/* Returns 0=none, 1=CC1, 2=CC2 (prefers active Rp CC pin; falls back to TCPC_CTRL bit0). */
static inline uint8_t
xring_fc_tcpc_polarity(uint8_t cc_status, uint8_t tcpc_ctrl)
{
    uint8_t cc1 = xring_fc_tcpc_cc1_state(cc_status);
    uint8_t cc2 = xring_fc_tcpc_cc2_state(cc_status);
    if (cc1 != 0u && cc2 == 0u) return 1u;
    if (cc2 != 0u && cc1 == 0u) return 2u;
    if (cc1 != 0u && cc2 != 0u) return ((tcpc_ctrl & 1u) != 0u) ? 2u : 1u;
    return 0u;
}

/* USB Type-C Rp advertised sink current (mA): 0, 500, 1500, or 3000 mA. */
static inline uint32_t
xring_fc_tcpc_rp_current_ma(uint8_t cc_status)
{
    if (!xring_fc_tcpc_sink_attached(cc_status)) {
        return 0u;
    }
    uint8_t cc1 = xring_fc_tcpc_cc1_state(cc_status);
    uint8_t cc2 = xring_fc_tcpc_cc2_state(cc_status);
    uint8_t active = (cc1 >= cc2) ? cc1 : cc2;
    switch (active) {
        case XRING_TCPCI_CC_STATE_SNK_DEF:  return 500u;
        case XRING_TCPCI_CC_STATE_SNK_1P5A: return 1500u;
        case XRING_TCPCI_CC_STATE_SNK_3P0A: return 3000u;
        default:                            return 0u;
    }
}

static inline bool
xring_fc_cp_id_valid(uint8_t dev_id)
{
    return (dev_id == XRING_SC8585_DEV_ID) ||
           (dev_id == XRING_SC8581_DEV_ID) ||
           (dev_id == XRING_SC8561_DEV_ID);
}

static inline uint32_t
xring_fc_cp_ibus_ma(uint8_t dev_id, uint16_t raw_be16)
{
    uint32_t v = (uint32_t)(raw_be16 & 0x0FFFu);
    if (dev_id == XRING_SC8585_DEV_ID) {
        return (v * 1875u) / 1000u; /* 1.875 mA/LSB (sc8581.c:767) */
    }
    return (v * 15625u) / 10000u;   /* 1.5625 mA/LSB (sc8581.c:769) */
}

static inline uint32_t
xring_fc_cp_vbus_mv(uint16_t raw_be16)
{
    uint32_t v = (uint32_t)(raw_be16 & 0x0FFFu);
    return (v * 625u) / 100u; /* 6.25 mV/LSB (sc8581.c:772) */
}

static inline uint32_t
xring_fc_cp_vbat_mv(uint16_t raw_be16)
{
    uint32_t v = (uint32_t)(raw_be16 & 0x0FFFu);
    return (v * 125u) / 100u; /* 1.25 mV/LSB (sc8581.c:784) */
}

/* Returns die temperature in 0.1 degC (0.5 degC/LSB per sc8581.c:1322). */
static inline uint32_t
xring_fc_cp_tdie_deci_c(uint16_t raw_be16)
{
    uint32_t v = (uint32_t)(raw_be16 & 0x01FFu);
    return v * 5u;
}

static inline uint32_t
xring_fc_cp_bus_ovp_mv(uint8_t dev_id, uint8_t reg05, uint8_t mode)
{
    if (dev_id == XRING_SC8585_DEV_ID) {
        uint32_t idx = (uint32_t)((reg05 & 0x3Cu) >> 2);
        if (mode == XRING_CP_MODE_4_1) return 15000u + idx * 800u;
        if (mode == XRING_CP_MODE_2_1) return 7500u + idx * 400u;
        return 3750u + idx * 200u;
    } else {
        uint32_t idx = (uint32_t)((reg05 & 0xFCu) >> 2);
        if (mode == XRING_CP_MODE_4_1) return 14000u + idx * 200u;
        if (mode == XRING_CP_MODE_2_1) return 7000u + idx * 100u;
        return 3500u + idx * 50u;
    }
}

static inline uint32_t
xring_fc_cp_bus_ocp_ma(uint8_t dev_id, uint8_t reg06)
{
    uint32_t idx = (uint32_t)(reg06 & 0x1Fu);
    if (dev_id == XRING_SC8585_DEV_ID) {
        return 2100u + idx * 150u;
    }
    return 2500u + idx * 125u;
}

static inline uint32_t
xring_fc_sc6601a_vac_ovp_mv(uint8_t reg04)
{
    static const uint16_t kVacTbl[8] = {
        6500u, 11000u, 12000u, 13000u, 14000u, 15000u, 16000u, 17000u,
    };
    uint32_t idx = (uint32_t)((reg04 >> 4) & 0x07u);
    return kVacTbl[idx];
}

static inline uint32_t
xring_fc_sc6601a_vbus_ovp_mv(uint8_t reg04)
{
    static const uint16_t kVbusTbl[4] = {
        6000u, 10000u, 12000u, 14000u,
    };
    uint32_t idx = (uint32_t)(reg04 & 0x03u);
    return kVbusTbl[idx];
}

static inline uint32_t
xring_fc_sc6601a_wdt_ms(uint8_t reg07)
{
    static const uint32_t kWdTbl[8] = {
        0u, 500u, 1000u, 2000u, 20000u, 40000u, 80000u, 160000u,
    };
    return kWdTbl[reg07 & 0x07u];
}

static inline uint32_t
xring_fc_sc6601a_vbat_reg_mv(uint8_t reg31)
{
    return 3840u + (uint32_t)(reg31 & 0x7Fu) * 8u;
}

static inline uint32_t
xring_fc_sc6601a_ichg_ma(uint8_t reg32)
{
    uint32_t ma = (uint32_t)(reg32 & 0x7Fu) * 50u;
    return (ma > 3600u) ? 3600u : ma;
}

static inline uint32_t
xring_fc_sc6601a_iindpm_ma(uint8_t reg34)
{
    uint32_t ma = 100u + (uint32_t)(reg34 & 0x3Fu) * 50u;
    return (ma > 3250u) ? 3250u : ma;
}

/*
 * Mandatory Hardware Safety Interlocks (used in Stage 1..3; unit-tested starting Stage 0):
 *   1. High-voltage (> 12.5V) or 4:1 CP entry REQUIRES vbusp-gpio (dw_gpio6[29])
 *      readback == 1 (physically disconnected from SC6601A Buck 14V max rail).
 *   2. Clearing vbusp-gpio back to 0 (reconnecting Buck) REQUIRES VBUS < 12.0V
 *      AND both charge pumps disabled.
 */
static inline bool
xring_fc_hv_entry_allowed(uint32_t target_vbus_mv, bool mode_4_1,
                          bool gpio6_ready, bool vbusp_readback_high)
{
    if (target_vbus_mv > XRING_FC_HV_INTERLOCK_REQ_MV || mode_4_1) {
        return gpio6_ready && vbusp_readback_high;
    }
    return true;
}

static inline bool
xring_fc_vbusp_reconnect_allowed(uint32_t live_vbus_mv, bool cp_master_en, bool cp_slave_en)
{
    if (cp_master_en || cp_slave_en) {
        return false;
    }
    return (live_vbus_mv < XRING_FC_HV_INTERLOCK_RELEASE_MV);
}

/* =========================================================================
 * 7. Stage 0 Diagnostics Formatter (appends cleanly to kern.unixnu_charger_diag)
 * ========================================================================= */
static inline size_t
xring_fc_stage0_append_text(const xring_fc_stage0_probe_t *p, char *out, size_t cap, size_t pos)
{
    if (out == NULL || cap < 2u || pos >= cap) {
        return pos;
    }
    if (p == NULL) {
        out[pos] = '\0';
        return pos;
    }

    xring_cdiag_puts(out, cap, &pos, "fc0: stage=");
    xring_cdiag_putu(out, cap, &pos, p->fc_stage_cfg);
    xring_cdiag_puts(out, cap, &pos, " st=");
    xring_cdiag_putu(out, cap, &pos, p->selftest_ok);
    xring_cdiag_puts(out, cap, &pos, " probes=");
    xring_cdiag_putu(out, cap, &pos, p->probe_count);

    xring_cdiag_puts(out, cap, &pos, "\nfc0_tcpc: ok=");
    xring_cdiag_putu(out, cap, &pos, p->tcpc.valid ? 1u : 0u);
    xring_cdiag_puts(out, cap, &pos, " vid=0x");
    xring_cdiag_putx(out, cap, &pos, p->tcpc.vid);
    xring_cdiag_puts(out, cap, &pos, " pid=0x");
    xring_cdiag_putx(out, cap, &pos, p->tcpc.pid);
    xring_cdiag_puts(out, cap, &pos, " did=0x");
    xring_cdiag_putx(out, cap, &pos, p->tcpc.did);
    xring_cdiag_puts(out, cap, &pos, " cc=0x");
    xring_cdiag_putx(out, cap, &pos, p->tcpc.cc_status);
    xring_cdiag_puts(out, cap, &pos, " pwr=0x");
    xring_cdiag_putx(out, cap, &pos, p->tcpc.power_status);
    xring_cdiag_puts(out, cap, &pos, " role=0x");
    xring_cdiag_putx(out, cap, &pos, p->tcpc.role_ctrl);
    xring_cdiag_puts(out, cap, &pos, " ctrl=0x");
    xring_cdiag_putx(out, cap, &pos, p->tcpc.tcpc_ctrl);
    xring_cdiag_puts(out, cap, &pos, " flt=0x");
    xring_cdiag_putx(out, cap, &pos, p->tcpc.fault_status);
    xring_cdiag_puts(out, cap, &pos, " alert=0x");
    xring_cdiag_putx(out, cap, &pos, p->tcpc.alert);
    xring_cdiag_puts(out, cap, &pos, " hdr=0x");
    xring_cdiag_putx(out, cap, &pos, p->tcpc.msg_hdr_info);
    xring_cdiag_puts(out, cap, &pos, " rxd=0x");
    xring_cdiag_putx(out, cap, &pos, p->tcpc.rx_detect);
    xring_cdiag_puts(out, cap, &pos, " pol=");
    xring_cdiag_putu(out, cap, &pos, xring_fc_tcpc_polarity(p->tcpc.cc_status, p->tcpc.tcpc_ctrl));
    xring_cdiag_puts(out, cap, &pos, " rp_ma=");
    xring_cdiag_putu(out, cap, &pos, xring_fc_tcpc_rp_current_ma(p->tcpc.cc_status));

    const xring_fc_cp_ro_t *cps[2] = { &p->cp_master, &p->cp_slave };
    const char *cp_tags[2] = { "\nfc0_cp_m: ok=", "\nfc0_cp_s: ok=" };
    for (uint32_t i = 0u; i < 2u; ++i) {
        const xring_fc_cp_ro_t *cp = cps[i];
        uint8_t mode = (uint8_t)(cp->reg0e_mode & 0x07u);
        xring_cdiag_puts(out, cap, &pos, cp_tags[i]);
        xring_cdiag_putu(out, cap, &pos, cp->valid ? 1u : 0u);
        xring_cdiag_puts(out, cap, &pos, " id=0x");
        xring_cdiag_putx(out, cap, &pos, cp->dev_id);
        xring_cdiag_puts(out, cap, &pos, " mode=");
        xring_cdiag_putu(out, cap, &pos, mode);
        xring_cdiag_puts(out, cap, &pos, " stat=0x");
        xring_cdiag_putx(out, cap, &pos, cp->reg0a_stat0);
        xring_cdiag_puts(out, cap, &pos, " ctrl=0x");
        xring_cdiag_putx(out, cap, &pos, cp->reg0b_ctrl0);
        xring_cdiag_puts(out, cap, &pos, " ovpg=0x");
        xring_cdiag_putx(out, cap, &pos, cp->reg0f_ovpgate);
        xring_cdiag_puts(out, cap, &pos, " ins=0x");
        xring_cdiag_putx(out, cap, &pos, cp->reg10_insert);
        xring_cdiag_puts(out, cap, &pos, " flt=0x");
        xring_cdiag_putx(out, cap, &pos, cp->reg13_flt);
        xring_cdiag_puts(out, cap, &pos, " wdt=0x");
        xring_cdiag_putx(out, cap, &pos, cp->reg0d_wdt);
        xring_cdiag_puts(out, cap, &pos, " uovp=0x");
        xring_cdiag_putx(out, cap, &pos, cp->reg03_usb_ovp);
        xring_cdiag_puts(out, cap, &pos, " bovp_mv=");
        xring_cdiag_putu(out, cap, &pos, cp->valid ? xring_fc_cp_bus_ovp_mv(cp->dev_id, cp->reg05_bus_ovp, mode) : 0u);
        xring_cdiag_puts(out, cap, &pos, " bocp_ma=");
        xring_cdiag_putu(out, cap, &pos, cp->valid ? xring_fc_cp_bus_ocp_ma(cp->dev_id, cp->reg06_bus_ocp) : 0u);
        xring_cdiag_puts(out, cap, &pos, " adc_en=");
        xring_cdiag_putu(out, cap, &pos, (cp->reg15_adc_ctrl >> 7) & 1u);
        xring_cdiag_puts(out, cap, &pos, " vb=");
        xring_cdiag_putu(out, cap, &pos, cp->valid ? xring_fc_cp_vbus_mv(cp->raw_vbus_be) : 0u);
        xring_cdiag_puts(out, cap, &pos, " ib=");
        xring_cdiag_putu(out, cap, &pos, cp->valid ? xring_fc_cp_ibus_ma(cp->dev_id, cp->raw_ibus_be) : 0u);
        xring_cdiag_puts(out, cap, &pos, " tdie_dC=");
        xring_cdiag_putu(out, cap, &pos, cp->valid ? xring_fc_cp_tdie_deci_c(cp->raw_tdie_be) : 0u);
    }

    xring_cdiag_puts(out, cap, &pos, "\nfc0_sc_cfg: ok=");
    xring_cdiag_putu(out, cap, &pos, p->sc_cfg.valid ? 1u : 0u);
    xring_cdiag_puts(out, cap, &pos, " vac_ovp=");
    xring_cdiag_putu(out, cap, &pos, p->sc_cfg.valid ? xring_fc_sc6601a_vac_ovp_mv(p->sc_cfg.reg04_ovp) : 0u);
    xring_cdiag_puts(out, cap, &pos, " vbus_ovp=");
    xring_cdiag_putu(out, cap, &pos, p->sc_cfg.valid ? xring_fc_sc6601a_vbus_ovp_mv(p->sc_cfg.reg04_ovp) : 0u);
    xring_cdiag_puts(out, cap, &pos, " wdt_ms=");
    xring_cdiag_putu(out, cap, &pos, p->sc_cfg.valid ? xring_fc_sc6601a_wdt_ms(p->sc_cfg.reg07_hk_ctrl) : 0u);
    xring_cdiag_puts(out, cap, &pos, " adc=0x");
    xring_cdiag_putx(out, cap, &pos, p->sc_cfg.reg0f_adc_ctrl0);
    xring_cdiag_puts(out, cap, &pos, "/0x");
    xring_cdiag_putx(out, cap, &pos, p->sc_cfg.reg10_adc_ctrl1);
    xring_cdiag_puts(out, cap, &pos, " vbat_reg=");
    xring_cdiag_putu(out, cap, &pos, p->sc_cfg.valid ? xring_fc_sc6601a_vbat_reg_mv(p->sc_cfg.reg31_vbat) : 0u);
    xring_cdiag_puts(out, cap, &pos, " ichg=");
    xring_cdiag_putu(out, cap, &pos, p->sc_cfg.valid ? xring_fc_sc6601a_ichg_ma(p->sc_cfg.reg32_ichg) : 0u);
    xring_cdiag_puts(out, cap, &pos, " iin=");
    xring_cdiag_putu(out, cap, &pos, p->sc_cfg.valid ? xring_fc_sc6601a_iindpm_ma(p->sc_cfg.reg34_iindpm) : 0u);
    xring_cdiag_puts(out, cap, &pos, " cctrl=0x");
    xring_cdiag_putx(out, cap, &pos, p->sc_cfg.reg3c_chg_ctrl);
    xring_cdiag_puts(out, cap, &pos, " flt=0x");
    xring_cdiag_putx(out, cap, &pos, p->sc_cfg.reg0c_hk_flt);
    xring_cdiag_puts(out, cap, &pos, "/0x");
    xring_cdiag_putx(out, cap, &pos, p->sc_cfg.reg50_chg_flt);

    xring_cdiag_puts(out, cap, &pos, "\nfc0_gpio: banks=");
    xring_cdiag_putu(out, cap, &pos, p->gpio.banks_ready_count);
    xring_cdiag_puts(out, cap, &pos, "(0x");
    xring_cdiag_putx(out, cap, &pos, p->gpio.banks_ready_mask);
    xring_cdiag_puts(out, cap, &pos, ") ok=0x");
    xring_cdiag_putx(out, cap, &pos, p->gpio.valid_bits_mask);
    xring_cdiag_puts(out, cap, &pos, " g107=");
    xring_cdiag_putu(out, cap, &pos, p->gpio.g107_cp_m_nlpm);
    xring_cdiag_puts(out, cap, &pos, " g119=");
    xring_cdiag_putu(out, cap, &pos, p->gpio.g119_cp_s_nlpm);
    xring_cdiag_puts(out, cap, &pos, " g212=");
    xring_cdiag_putu(out, cap, &pos, p->gpio.g212_vbusp);
    xring_cdiag_puts(out, cap, &pos, " irq=(71:");
    xring_cdiag_putu(out, cap, &pos, p->gpio.g071_tcpc_int);
    xring_cdiag_puts(out, cap, &pos, ",72:");
    xring_cdiag_putu(out, cap, &pos, p->gpio.g072_sc_int);
    xring_cdiag_puts(out, cap, &pos, ",47:");
    xring_cdiag_putu(out, cap, &pos, p->gpio.g047_cp_m_int);
    xring_cdiag_puts(out, cap, &pos, ",2:");
    xring_cdiag_putu(out, cap, &pos, p->gpio.g002_cp_s_int);
    xring_cdiag_puts(out, cap, &pos, ") mux_ok=0x");
    xring_cdiag_putx(out, cap, &pos, p->gpio.mux_valid_mask);
    xring_cdiag_puts(out, cap, &pos, " mux=(0x");
    xring_cdiag_putx(out, cap, &pos, p->gpio.mux_g107);
    xring_cdiag_puts(out, cap, &pos, ",0x");
    xring_cdiag_putx(out, cap, &pos, p->gpio.mux_g119);
    xring_cdiag_puts(out, cap, &pos, ",0x");
    xring_cdiag_putx(out, cap, &pos, p->gpio.mux_g212);
    xring_cdiag_puts(out, cap, &pos, ")\n");

    out[pos] = '\0';
    return pos;
}

/* =========================================================================
 * 7b. Hardware-Verified Active-LOW PMIC CHG_DET (0x0E04[6]) & Unified Charging Status
 *
 * Verified verbatim on Xiaomi Pad 7S Pro (O81A / XRING O1) console-ramoops-0 (3 cycles):
 *   - Unplugged: SC6601A hk=0x4c s0=0x00 s1=0x00 vb=7mV  ib=5mA   | 0x0E04[6] = 1 (stat3=0x79)
 *   - Plugged:   SC6601A hk=0x4f s0=0x01 s1=0x64 vb=5025mV ib=485mA | 0x0E04[6] = 0 (stat3=0x39)
 * Therefore TOP_REG_PCTRL_STATUS3 (0x0E04) bit 6 (0x40) is ACTIVE-LOW (0 = VBUS present),
 * matching bits 3/4/5 (VOL_MINU/VOL_PLUS/POW_KEY) in the exact same register!
 * ========================================================================= */
#define XRING_FC_PMIC_STAT3_CHG_DET_BIT   (1u << 6)

static inline bool
xring_pmic_stat3_chg_det_active_low(uint8_t status3, bool *out_chg_det)
{
    if (status3 == 0x00u || status3 == 0xFFu) {
        return false;
    }
    if (out_chg_det != NULL) {
        *out_chg_det = ((status3 & XRING_FC_PMIC_STAT3_CHG_DET_BIT) == 0u);
    }
    return true;
}

static inline void
xring_fc_refine_battery_status(const xring_sc6601a_sample_t *chg,
                               bool pmic_chg_det,
                               bool tcpc_vbus_present,
                               bool pd_contract_active,
                               bool cp_regulating,
                               bool qemu_mode,
                               xring_battery_snapshot_t *snap)
{
    if (snap == NULL || qemu_mode || snap->fg_mask == 0u) {
        return;
    }

    bool sc_ok = (chg != NULL && chg->valid && xring_sc6601a_id_valid(chg->dev_id));
    bool sc_vbus = false;
    bool sc_chg = false;
    uint32_t sc_vbus_mv = 0u;
    uint32_t sc_ibus_ma = 0u;
    if (sc_ok) {
        sc_vbus = ((chg->hk_int_stat & (XRING_SC_HK_VBUS_PRESENT | XRING_SC_HK_VAC_PRESENT)) != 0u) ||
                  ((chg->chg_stat0 & XRING_SC_CHG_VBUS_GOOD) != 0u);
        uint8_t cstat = (uint8_t)((chg->chg_stat1 >> 5) & 0x7u);
        sc_chg = (cstat >= XRING_SC_CHG_STATE_TRICKLE && cstat <= XRING_SC_CHG_STATE_CV);
        sc_vbus_mv = xring_sc6601a_adc_to_mv(chg->vbus_adc_be, 3750u);
        sc_ibus_ma = xring_sc6601a_adc_to_mv(chg->ibus_adc_be, 2500u);
    }

    bool ext = pmic_chg_det || sc_vbus || tcpc_vbus_present ||
               pd_contract_active || cp_regulating || (snap->current_ma > 50);
    bool is_chg = ext && !snap->fully_charged &&
                  ((snap->current_ma > 20) || sc_chg || cp_regulating);

    snap->external_connected = ext;
    snap->external_charge_capable = ext;
    snap->is_charging = is_chg;
    snap->at_warn = (!ext) && (snap->soc_pct <= 20u);
    snap->at_critical = (!ext) && (snap->soc_pct <= 5u);

    if (!ext) {
        snap->adapter_mv = 0u;
        snap->adapter_ma = 0u;
        snap->adapter_watts = 0u;
    } else if (snap->adapter_mv == 0u) {
        snap->adapter_mv = (sc_vbus_mv >= 3800u) ? sc_vbus_mv : 5000u;
        snap->adapter_ma = (sc_ibus_ma >= 100u) ? sc_ibus_ma : 500u;
        uint32_t mw = (snap->adapter_mv * snap->adapter_ma) / 1000u;
        snap->adapter_watts = (mw >= 1000u) ? (mw / 1000u) : 5u;
    }
}

/* =========================================================================
 * 8. Deterministic In-Kernel / QEMU Selftest (8 Checks, Zero Hardware I/O)
 * ========================================================================= */
static inline int
xring_fc_stage0_run_selftest(uint32_t *out_passed)
{
    uint32_t passed = 0u;

    /* 1. TCPC VID/PID validation */
    if (!xring_fc_tcpc_id_valid(0x311Cu, 0x6600u) ||
        xring_fc_tcpc_id_valid(0x0000u, 0x6600u) ||
        xring_fc_tcpc_id_valid(0x311Cu, 0x6601u)) {
        return -1;
    }
    passed++;

    /* 2. TCPC CC_STATUS attach, polarity & Rp current decoding */
    if (!xring_fc_tcpc_sink_attached(0x11u) ||
        xring_fc_tcpc_polarity(0x11u, 0x00u) != 1u ||
        xring_fc_tcpc_rp_current_ma(0x11u) != 500u ||
        !xring_fc_tcpc_sink_attached(0x1Cu) ||
        xring_fc_tcpc_polarity(0x1Cu, 0x01u) != 2u ||
        xring_fc_tcpc_rp_current_ma(0x1Cu) != 3000u ||
        xring_fc_tcpc_sink_attached(0x21u) || /* toggling */
        xring_fc_tcpc_sink_attached(0x10u)) { /* open */
        return -2;
    }
    passed++;

    /* 3. SC8585 vs SC8581 IBUS/VBUS/VBAT/TDIE ADC math */
    if (xring_fc_cp_ibus_ma(XRING_SC8585_DEV_ID, 1000u) != 1875u ||
        xring_fc_cp_ibus_ma(XRING_SC8581_DEV_ID, 1000u) != 1562u ||
        xring_fc_cp_vbus_mv(3200u) != 20000u ||
        xring_fc_cp_vbat_mv(3200u) != 4000u ||
        xring_fc_cp_tdie_deci_c(80u) != 400u) {
        return -3;
    }
    passed++;

    /* 4. SC8585 vs SC8581 BUS_OVP & BUS_OCP register scaling */
    if (xring_fc_cp_bus_ovp_mv(XRING_SC8585_DEV_ID, (7u << 2), XRING_CP_MODE_4_1) != 20600u ||
        xring_fc_cp_bus_ovp_mv(XRING_SC8585_DEV_ID, (9u << 2), XRING_CP_MODE_2_1) != 11100u ||
        xring_fc_cp_bus_ocp_ma(XRING_SC8585_DEV_ID, 10u) != 3600u ||
        xring_fc_cp_bus_ocp_ma(XRING_SC8581_DEV_ID, 10u) != 3750u) {
        return -4;
    }
    passed++;

    /* 5. SC6601A OVP/WDT/VBAT/ICHG/IINDPM decoding */
    if (xring_fc_sc6601a_vac_ovp_mv(0x43u) != 14000u ||
        xring_fc_sc6601a_vbus_ovp_mv(0x43u) != 14000u ||
        xring_fc_sc6601a_vbus_ovp_mv(0x00u) != 6000u ||
        xring_fc_sc6601a_wdt_ms(0x05u) != 40000u ||
        xring_fc_sc6601a_vbat_reg_mv(80u) != 4480u ||
        xring_fc_sc6601a_ichg_ma(72u) != 3600u ||
        xring_fc_sc6601a_iindpm_ma(38u) != 2000u) {
        return -5;
    }
    passed++;

    /* 6. Non-secure PERI_IOM bounds guard for all 3 FC control pins */
    if (!xring_peri_iom_offset_is_ns_safe(XRING_FC_PERI_IOM_GPIO107_MUX) ||
        !xring_peri_iom_offset_is_ns_safe(XRING_FC_PERI_IOM_GPIO119_MUX) ||
        !xring_peri_iom_offset_is_ns_safe(XRING_FC_PERI_IOM_GPIO212_MUX) ||
        xring_peri_iom_offset_is_ns_safe(0x800u)) {
        return -6;
    }
    passed++;

    /* 7. Mandatory 4:1 HV Isolation Interlock + Active-LOW PMIC CHG_DET truth table */
    bool cd_plug = false, cd_unplug = true;
    if (!xring_fc_hv_entry_allowed(9000u, false, false, false) ||
        xring_fc_hv_entry_allowed(15000u, false, true, false) ||
        xring_fc_hv_entry_allowed(15000u, false, false, true) ||
        xring_fc_hv_entry_allowed(9000u, true, true, false) ||
        !xring_fc_hv_entry_allowed(20000u, true, true, true) ||
        xring_fc_vbusp_reconnect_allowed(12000u, false, false) ||
        xring_fc_vbusp_reconnect_allowed(9000u, true, false) ||
        xring_fc_vbusp_reconnect_allowed(9000u, false, true) ||
        !xring_fc_vbusp_reconnect_allowed(9000u, false, false) ||
        xring_pmic_stat3_chg_det_active_low(0x00u, &cd_plug) ||
        xring_pmic_stat3_chg_det_active_low(0xFFu, &cd_plug) ||
        !xring_pmic_stat3_chg_det_active_low(0x39u, &cd_plug) || !cd_plug ||
        !xring_pmic_stat3_chg_det_active_low(0x79u, &cd_unplug) || cd_unplug) {
        return -7;
    }
    passed++;

    /* 8. Stage 0 formatter non-overflow & required fields */
    xring_fc_stage0_probe_t probe;
    memset(&probe, 0, sizeof(probe));
    probe.fc_stage_cfg = 0u;
    probe.selftest_ok = 1u;
    probe.probe_count = 1u;
    probe.tcpc.valid = true;
    probe.tcpc.vid = XRING_SC660X_TCPC_VID;
    probe.tcpc.pid = XRING_SC660X_TCPC_PID;
    probe.tcpc.cc_status = 0x11u;
    probe.cp_master.valid = true;
    probe.cp_master.dev_id = XRING_SC8585_DEV_ID;
    probe.cp_slave.valid = true;
    probe.cp_slave.dev_id = XRING_SC8585_DEV_ID;
    probe.sc_cfg.valid = true;
    probe.sc_cfg.reg04_ovp = 0x43u;
    probe.gpio.banks_ready_count = 7u;
    probe.gpio.banks_ready_mask = 0x7Fu;
    char buf[1024];
    size_t len = xring_fc_stage0_append_text(&probe, buf, sizeof(buf), 0u);
    if (len < 160u || len >= sizeof(buf) || buf[len] != '\0') {
        return -8;
    }
    passed++;

    if (out_passed != NULL) {
        *out_passed = passed;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_FAST_CHARGE_CORE_H */
