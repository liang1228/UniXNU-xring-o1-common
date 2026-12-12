/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringMt6639Sta.h — Pure C11 Station Activation, Dual-Band Scanning,
 * Open + WPA2-PSK Association, 4-Way Handshake, Hardware CCMP Key Install,
 * and Connac3x TX0/RX4/RX5/RX6/RX7 Ethernet <-> 802.11 Bridge for MediaTek MT6639.
 *
 * Verified verbatim against references/violin-v-oss (wlan/core/gen4m):
 *   - nic/nic_uni_cmd_event.c + include/nic_uni_cmd_event.h
 *     (DEVINFO=0x01, BSSINFO=0x02, STAREC=0x03, BAND_CONFIG=0x08, SCAN_REQ=0x16, CNM=0x27)
 *   - nic/nic_txd_v3.c + include/nic/nic_connac3x_tx.h + chips/common/cmm_asic_connac3x.c
 *     (PSE_HEADER_LENGTH=16, TX_BYTE_COUNT=32+frame_len, TX0 CONNAC_APPEND=32B, TX15 MGMT)
 *   - nic/nic_rxd_v3.c + include/nic/nic_rxd_v3.h + include/nic/nic_connac3x_rx.h
 *
 * Zero XNU/IOKit/Linux dependencies; testable standalone on host with ASan + UBSan.
 */
#ifndef XRING_MT6639_STA_H
#define XRING_MT6639_STA_H

#include "XringMt6639Core.h"
#include "XringMt6639Crypto.h"
#include "wifi/WifiScanResult.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Connac3x Unified Command Tag, TXD v3 & 802.11 Constants
 * ========================================================================= */
#define MT6639_BAND_NULL                         0u
#define MT6639_BAND_2G4                          1u
#define MT6639_BAND_5G                           2u
#define MT6639_BAND_6G                           3u
#define MT6639_DBDC_BAND_ALL                     0xFEu
#define MT6639_DBDC_BAND_AUTO                    0xFFu

#define MT6639_MLD_GROUP_NONE                    0xFFu
#define MT6639_OM_REMAP_IDX_NONE                 0xFFu
#define MT6639_MLD_LINK_ID_NONE                  0xFFu
#define MT6639_MAT_OWN_MLD_ID_BASE               32u     /* gen4m include/config.h:664 */
#define MT6639_DEFAULT_HW_WMM_INDEX              3u      /* gen4m include/mgmt/cnm.h:33 */
#define MT6639_STA_REC_NOT_FOUND                 0x00FFu
#define MT6639_BMC_WLAN_IDX_NONE                 0x00FFu
#define MT6639_STA_BMC_WLAN_IDX                  1u      /* Android Activate BSS[0] BcIdx=1 */
#define MT6639_STA_AP_WLAN_IDX                   2u      /* Android STAREC AP WIDX=2 */
#define MT6639_P2P_DEV_BSS_IDX                   4u      /* O81A P2P device BSS and OMAC */
#define MT6639_UNI_CMD_OPT_SET_ACK               (MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY | MT6639_UNI_CMD_OPT_ACK)

/* nic_cmd_event.h:112-113 */
#define MT6639_CONN_INFRA_STA                    0x00010001u /* NETWORK_INFRA(BIT16) | STA_TYPE_STA(BIT0) */
#define MT6639_CONN_INFRA_AP                     0x00010002u /* NETWORK_INFRA(BIT16) | STA_TYPE_AP(BIT1) */
#define MT6639_CONN_P2P_DEV                      0x00020000u
/* wsys_cmd_handler_fw.h:2118-2119 (ENUM_PARAM_MEDIA_STATE used by UNI_CMD_BSSINFO_BASIC.ucConnectionState!)
 * NOTE: Opposite polarity from STAREC_BASIC's STATE_CONNECTED=1 (wlan_def.h:1323)! */
#define MT6639_MEDIA_STATE_CONNECTED             0u
#define MT6639_MEDIA_STATE_DISCONNECTED          1u

/* UNI_CMD tags */
#define MT6639_UNI_DEVINFO_TAG_ACTIVE            0x0000u
#define MT6639_UNI_BSSINFO_TAG_BASIC             0x0000u
#define MT6639_UNI_BSSINFO_TAG_RLM               0x0002u
#define MT6639_UNI_BSSINFO_TAG_PROTECT           0x0003u
#define MT6639_UNI_BSSINFO_TAG_BSS_COLOR         0x0004u
#define MT6639_UNI_BSSINFO_TAG_HE                0x0005u
#define MT6639_UNI_BSSINFO_TAG_RATE              0x000Bu
#define MT6639_UNI_BSSINFO_TAG_QBSS              0x000Fu
#define MT6639_UNI_BSSINFO_TAG_SEC               0x0010u
#define MT6639_UNI_BSSINFO_TAG_POWER_SAVE        0x0015u
#define MT6639_UNI_BSSINFO_TAG_PM_ENABLE         0x0016u
#define MT6639_UNI_BSSINFO_TAG_IFS_TIME          0x0017u
#define MT6639_UNI_BSSINFO_TAG_MLD               0x001Au
#define MT6639_UNI_BSSINFO_TAG_PM_DISABLE        0x001Bu
#define MT6639_UNI_BSSINFO_TAG_EHT               0x001Eu
#define MT6639_UNI_EDCA_TAG_AC_PARM              0x0000u
#define MT6639_UNI_EDCA_ALL_BITS                 0x0Fu
#define MT6639_UNI_BAND_CFG_TAG_RADIO_ONOFF      0x0000u
#define MT6639_UNI_BAND_CFG_TAG_SET_RX_FILTER    0x0002u
#define MT6639_UNI_WSYS_TAG_FW_BASIC_CONFIG      0x0003u
#define MT6639_UNI_NVRAM_TAG_FRAGMENT            0x0000u

#define MT6639_UNI_DOMAIN_TAG_ACTCHNL            0x0002u

#define MT6639_UNI_STAREC_TAG_BASIC              0x0000u
#define MT6639_UNI_STAREC_TAG_RA                 0x0001u
#define MT6639_UNI_STAREC_TAG_STATE_CHANGED      0x0007u
#define MT6639_UNI_STAREC_TAG_HT_BASIC           0x0009u
#define MT6639_UNI_STAREC_TAG_VHT_BASIC          0x000Au
#define MT6639_UNI_STAREC_TAG_PHY_INFO           0x0015u
#define MT6639_UNI_STAREC_TAG_BA_OFFLOAD         0x0016u
#define MT6639_UNI_STAREC_TAG_HE_BASIC           0x0019u
#define MT6639_UNI_STAREC_TAG_EHT_BASIC          0x0022u
#define MT6639_UNI_STAREC_TAG_REMOVE             0x0025u
#define MT6639_UNI_STAREC_TAG_INSTALL_KEY_V3     0x0027u
#define MT6639_RTS_POLICY_LEGACY                3u

/* Non-HT basic PHY type index (gen4m include/nic/wlan_def.h:518-529, BSSINFO_BASIC +28) */
#define MT6639_NONHT_PHY_HR_DSSS                 0u /* 2.4 GHz 11b CCK */
#define MT6639_NONHT_PHY_ERP                     1u /* 2.4 GHz 11g ERP */
#define MT6639_NONHT_PHY_OFDM                    3u /* 5/6 GHz 11a OFDM */

/* PHY_TYPE_BIT_* (gen4m include/nic/wlan_def.h:518-529, STAREC_PHY_INFO.ucDesiredPhyTypeSet) */
#define MT6639_PHY_TYPE_BIT_HR_DSSS              (1u << 0u) /* 0x01: 11b */
#define MT6639_PHY_TYPE_BIT_ERP                  (1u << 1u) /* 0x02: 11g */
#define MT6639_PHY_TYPE_BIT_ERP_P2P              (1u << 2u) /* 0x04: 11g P2P */
#define MT6639_PHY_TYPE_BIT_OFDM                 (1u << 3u) /* 0x08: 11a */
#define MT6639_PHY_TYPE_BIT_HT                   (1u << 4u) /* 0x10: 11n */
#define MT6639_PHY_TYPE_BIT_VHT                  (1u << 5u) /* 0x20: 11ac */
#define MT6639_PHY_TYPE_BIT_HE                   (1u << 6u) /* 0x40: 11ax */
#define MT6639_PHY_TYPE_BIT_EHT                  (1u << 7u) /* 0x80: 11be */

/* WMODE_* (gen4m include/wsys_cmd_handler_fw.h:169-181, BSSINFO_BASIC ucPhyMode / ucPhyModeExt) */
#define MT6639_WMODE_A                           0x0001u
#define MT6639_WMODE_B                           0x0002u
#define MT6639_WMODE_G                           0x0004u
#define MT6639_WMODE_GN                          0x0008u
#define MT6639_WMODE_AN                          0x0010u
#define MT6639_WMODE_AC                          0x0020u
#define MT6639_WMODE_AX_24G                      0x0040u
#define MT6639_WMODE_AX_5G                       0x0080u
#define MT6639_WMODE_AX_6G                       0x0100u
#define MT6639_WMODE_BE_24G                      0x0200u
#define MT6639_WMODE_BE_5G                       0x0400u
#define MT6639_WMODE_BE_6G                       0x0800u

static inline uint16_t mt6639_phy_type_to_wmode(uint8_t phy_type_set)
{
    uint16_t wmode = 0u;
    if (phy_type_set & MT6639_PHY_TYPE_BIT_HR_DSSS) wmode |= MT6639_WMODE_B;
    if (phy_type_set & (MT6639_PHY_TYPE_BIT_ERP | MT6639_PHY_TYPE_BIT_ERP_P2P)) wmode |= MT6639_WMODE_G;
    if (phy_type_set & MT6639_PHY_TYPE_BIT_OFDM)    wmode |= MT6639_WMODE_A;
    if (phy_type_set & MT6639_PHY_TYPE_BIT_HT)      wmode |= (MT6639_WMODE_GN | MT6639_WMODE_AN);
    if (phy_type_set & MT6639_PHY_TYPE_BIT_VHT)     wmode |= MT6639_WMODE_AC;
    if (phy_type_set & MT6639_PHY_TYPE_BIT_HE)      wmode |= (MT6639_WMODE_AX_24G | MT6639_WMODE_AX_5G | MT6639_WMODE_AX_6G);
    if (phy_type_set & MT6639_PHY_TYPE_BIT_EHT)     wmode |= (MT6639_WMODE_BE_24G | MT6639_WMODE_BE_5G | MT6639_WMODE_BE_6G);
    return wmode;
}

#define MT6639_UNI_CNM_TAG_CH_PRIVILEGE_REQ      0x0000u
#define MT6639_UNI_CNM_TAG_CH_PRIVILEGE_ABORT    0x0001u
#define MT6639_UNI_CNM_TAG_GET_INFO              0x0002u
#define MT6639_UNI_MBMC_TAG_SETTING              0x0000u
#define MT6639_UNI_EVT_MBMC_TAG_SWITCH_DONE      0x0000u

#define MT6639_UNI_SCAN_TAG_REQ                  0x0001u
#define MT6639_UNI_SCAN_TAG_CANCEL               0x0002u
#define MT6639_UNI_SCAN_TAG_SSID                 0x000Au
#define MT6639_UNI_SCAN_TAG_CHANNEL              0x000Cu

#define MT6639_SCAN_TYPE_PASSIVE                 0u
#define MT6639_SCAN_TYPE_ACTIVE                  1u
#define MT6639_SCAN_CHANNEL_FULL                 0u
#define MT6639_SCAN_CHANNEL_SPECIFIED            4u
#define MT6639_SCAN_REQ_SSID_WILDCARD            (1u << 0u)
#define MT6639_SCAN_REQ_SSID_SPECIFIED           (1u << 2u)

#define MT6639_UNI_EVENT_ID_SLEEP_NOTIFY         0x0Bu
#define MT6639_UNI_EVENT_ID_ADD_KEY_DONE         0x12u
#define MT6639_UNI_EVENT_ID_STATISTICS           0x23u
#define MT6639_UNI_EVT_SCAN_DONE_TAG_BASIC       0x0000u
#define MT6639_UNI_EVENT_ID_CNM                  0x27u
#define MT6639_UNI_EVENT_ID_TX_POWER             0x2Au
#define MT6639_UNI_CMD_ID_TX_POWER               0x2Bu
#define MT6639_UNI_EVENT_ID_BA_OFFLOAD           0x2Cu
#define MT6639_TX_POWER_SHOW_INFO                 7u
#define MT6639_TX_POWER_ALL_RATES                 5u
#define MT6639_UNI_EVENT_ID_STATUS_TO_HOST       0x2Du
#define MT6639_TXD_DW3_BA_DISABLE                (1u << 28u) /* CONNAC3X_TX_DESC_BA_DISABLE */
#define MT6639_UNI_EVT_STATUS_TAG_TX_DONE        0x0000u
#define MT6639_UNI_EVT_CNM_TAG_CH_GRANT            0u
#define MT6639_UNI_EVT_CNM_TAG_CHANNEL_INFO        1u
#define MT6639_UNI_EVT_CNM_TAG_BSS_INFO            2u
#define MT6639_UNI_EVT_OPT_UNSOLICITED             (1u << 2u)
#define MT6639_CNM_JOIN                             0u
#define MT6639_CNM_GRANTED                          0u
#define MT6639_JOIN_GRANT_GUARD_MS                  10u
#define MT6639_JOIN_CHANNEL_INTERVAL_MS           4000u /* Android AIS_JOIN_CH_REQUEST_INTERVAL */
#define MT6639_JOIN_GRANT_WAIT_MS                 5000u
#define MT6639_SCAN_TIMEOUT_MS                    6000u

/* Rate set bitmasks (gen4m include/nic/wlan_def.h:263-292) */
#define MT6639_RATE_SET_BASIC_2G4                0x000Fu /* 1, 2, 5.5, 11 Mbps */
#define MT6639_RATE_SET_OP_2G4                   0x3FCFu /* 1..11 + 6..54 Mbps */
#define MT6639_RATE_SET_BASIC_5G                 0x0540u /* 6, 12, 24 Mbps */
#define MT6639_RATE_SET_OP_5G                    0x3FC0u /* 6..54 Mbps */

/* wlan_oid.h: directed, all multicast, and broadcast reception. */
#define MT6639_STA_RX_PACKET_FILTER            0x0000000du

/* wsys_cmd_handler_fw.h + privacy.h */
#define MT6639_AUTH_MODE_OPEN                    0u
#define MT6639_AUTH_MODE_WPA2_PSK                7u
#define MT6639_AUTH_MODE_WPA3_SAE                11u
#define MT6639_ENC_STATUS_DISABLED               1u
#define MT6639_ENC_STATUS_CCMP                   6u
#define MT6639_CIPHER_NONE                       0u
#define MT6639_CIPHER_TKIP                       2u
#define MT6639_CIPHER_CCMP                       4u
#define MT6639_CIPHER_BIP_CMAC_128               6u

/* Connac3x TXD v3 constants (nic_connac3x_tx.h + cmm_asic_connac3x.h) */
#define MT6639_TXD_PSE_HEADER_LEN                16u
#define MT6639_TXD_PKT_FMT_TXD                   0u /* TX0 cut-through */
#define MT6639_TXD_PKT_FMT_CMD                   2u /* TX15 command / mgmt */
#define MT6639_TXD_Q_AC0                         0u
#define MT6639_TXD_Q_MCU_CMD_ALTX                16u /* MCU_Q0_INDEX(0) | MAC_TXQ_ALTX_0_INDEX(16) */
#define MT6639_TXD_Q_MCU_ALTX                    17u /* MCU_Q1_INDEX(1) | MAC_TXQ_ALTX_0_INDEX(16) */
#define MT6639_TXD_FIXED_RATE_CCK_1M             0u  /* FIXED_RATE_INDEX_CCK_1M */
#define MT6639_TXD_FIXED_RATE_OFDM_6M            1u  /* FIXED_RATE_INDEX_OFDM_6M */
#define MT6639_TXD_FIXED_RATE_CCK_1M_SPE         7u  /* FIXED_RATE_INDEX_CCK_1M_SPE_IDX_FAVOR_TXD (ucSpeIdx=0x18) */
#define MT6639_TXD_FIXED_RATE_OFDM_6M_SPE        8u  /* FIXED_RATE_INDEX_OFDM_6M_SPE_IDX_FAVOR_TXD (ucSpeIdx=0x18) */
#define MT6639_TXD_FR_BW_20M                     0x8u
#define MT6639_TXD_HDR_FMT_NON_80211             0u
#define MT6639_TXD_HDR_FMT_80211_NORMAL          2u

/* Connac3x RXD fields (nic_connac3x_rx.h + nic_rxd_v3.h) */
#define MT6639_RX_PKT_TYPE_NORMAL_RX             0x02u
#define MT6639_RX_PKT_TYPE_SW_DEFINED            0x07u
#define MT6639_RX_SW_PKT_TYPE_MASK               0x380Fu
#define MT6639_RX_SW_PKT_TYPE_EVENT              0x3800u
#define MT6639_RX_SW_PKT_TYPE_FRAME              0x3801u
#define MT6639_RXD_GROUP1_VALID                  (1u << 0u) /* 16 B */
#define MT6639_RXD_GROUP2_VALID                  (1u << 1u) /* 16 B */
#define MT6639_RXD_GROUP3_VALID                  (1u << 2u) /* 16 B (GROUP_3_V2) */
#define MT6639_RXD_GROUP4_VALID                  (1u << 3u) /* 16 B (FIRST!) */
#define MT6639_RXD_GROUP5_VALID                  (1u << 4u) /* 96 B */

/* Security flags for human-readable listing and AKM/PMF selection */
#define MT6639_SEC_PRIVACY                       (1u << 0u)
#define MT6639_SEC_WPA                           (1u << 1u)
#define MT6639_SEC_WPA2                          (1u << 2u)
#define MT6639_SEC_WPA3                          (1u << 3u)
#define MT6639_SEC_WPA2_PSK                      (1u << 4u)
#define MT6639_SEC_RSNX_H2E                      (1u << 5u)
#define MT6639_SEC_MFPC                          (1u << 6u)
#define MT6639_SEC_MFPR                          (1u << 7u)

#define MT6639_STA_MAX_BSS                       128u
#define MT6639_STA_MAX_IE_LEN                    SHENG_WIFI_SCAN_ELEMENTS_BYTES
#define MT6639_STA_MAX_SCAN_CHANNELS             64u

/* Connection state & join result codes (match nw_abi.h NW_RES_*) */
typedef enum Mt6639ConnState {
    MT6639_CONN_IDLE = 0,
    MT6639_CONN_SCANNING_TARGET = 1,
    MT6639_CONN_WAIT_CH_GRANT = 3,
    MT6639_CONN_AUTH_SENT,
    MT6639_CONN_SAE_COMMIT,
    MT6639_CONN_SAE_CONFIRM,
    MT6639_CONN_ASSOC_SENT,
    MT6639_CONN_EAPOL_M1,
    MT6639_CONN_EAPOL_M3,
    MT6639_CONN_UP
} Mt6639ConnState;

typedef struct Mt6639WmmAcParm {
    uint8_t  aifsn;
    uint8_t  ecw_min;
    uint8_t  ecw_max;
    uint16_t txop_limit;
} Mt6639WmmAcParm;

typedef enum Mt6639JoinResult {
    MT6639_JOIN_OK = 0,
    MT6639_JOIN_NOT_FOUND = 1,
    MT6639_JOIN_TIMEOUT = 2,
    MT6639_JOIN_REJECTED = 3,
    MT6639_JOIN_BAD_KEY = 4,
    MT6639_JOIN_UNSUPPORTED = 5,
    MT6639_JOIN_FAILED = 6
} Mt6639JoinResult;

/* =========================================================================
 * 2. Data Structures
 * ========================================================================= */
typedef struct Mt6639BssEntry {
    bool     valid;
    uint8_t  bssid[6];
    uint8_t  ssid_len;
    uint8_t  ssid[32];
    uint32_t freq_mhz;
    uint8_t  channel;
    uint8_t  band;
    int8_t   signal_dbm;
    uint8_t  sec_flags;
    uint8_t  group_cipher; /* 4=CCMP, 2=TKIP */
    bool     has_ht;
    bool     has_vht;
    bool     has_he;
    bool     has_eht;
    bool     has_wmm;
    uint16_t caps;
    uint16_t beacon_int;
    uint8_t  dtim_period;
    uint64_t last_seen_ms;
    uint8_t  last_direct_probe_scan;
    uint16_t ie_len;
    uint8_t  ie[MT6639_STA_MAX_IE_LEN];
} Mt6639BssEntry;

typedef struct Mt6639JoinChannel {
    uint8_t sco;
    uint8_t width;
    uint8_t center1;
} Mt6639JoinChannel;

static inline Mt6639JoinChannel mt6639_bss_join_channel(const Mt6639BssEntry *e)
{
    Mt6639JoinChannel channel = {0u, 0u, e->channel};
    if (e->band != MT6639_BAND_5G || e->ie_len > sizeof(e->ie)) return channel;

    const uint8_t *ht = NULL;
    const uint8_t *vht = NULL;
    for (size_t off = 0u; off + 2u <= e->ie_len;) {
        const uint8_t *ie = e->ie + off;
        size_t len = ie[1];
        if (off + 2u + len > e->ie_len) return channel;
        if (ie[0] == 61u && len >= 22u) ht = ie + 2u;
        if (ie[0] == 192u && len >= 5u) vht = ie + 2u;
        off += 2u + len;
    }
    if (!ht || ht[0] != e->channel || (ht[1] & 4u) == 0u) return channel;

    const uint8_t sco = ht[1] & 3u;
    if (!vht || vht[0] == 0u) {
        /* Match nicGetVhtS1 for HT40 on this driver's non-DFS 5 GHz pairs. */
        const uint8_t primary = e->channel;
        const bool above = sco == 1u &&
            (primary == 36u || primary == 44u || primary == 149u || primary == 157u);
        const bool below = sco == 3u &&
            (primary == 40u || primary == 48u || primary == 153u || primary == 161u);
        if (above || below) {
            channel.sco = sco;
            channel.center1 = (uint8_t)(primary + (above ? 2 : -2));
        }
        return channel;
    }

    uint8_t seg0 = 0u;
    if (vht[0] == 1u) {
        if (vht[2] == 0u) {
            seg0 = vht[1];
        } else {
            /* 802.11-2016/2020 160 MHz signaling: width=1, seg0=primary 80M center, |seg1-seg0|==8.
             * Operate on the primary 80 MHz segment (CW_80MHZ): live MT6639 silicon halts the WM MCU
             * in ROM (0x0080dcac) on CNM CH_REQ width=2 (160 MHz) without full DFS/EDCCA init,
             * while 80 MHz Wi-Fi 7 (802.11be) 2x2 4096-QAM delivers 1441.2 Mbps cleanly. */
            const int span = (int)vht[2] - (int)vht[1];
            if (span == 8 || span == -8) {
                seg0 = vht[1];
            } else {
                return channel;
            }
        }
    } else if (vht[0] == 2u && vht[2] == 0u) {
        /* Legacy 802.11ac-2013 160 MHz signaling: width=2, seg0=160M center -> primary 80M center. */
        if (e->channel < vht[1] && vht[1] > 8u) seg0 = (uint8_t)(vht[1] - 8u);
        else if (e->channel > vht[1] && vht[1] <= 247u) seg0 = (uint8_t)(vht[1] + 8u);
        else return channel;
    } else {
        return channel;
    }

    const int delta = (int)seg0 - (int)e->channel;
    if ((sco == 1u && (delta == 6 || delta == -2)) ||
        (sco == 3u && (delta == 2 || delta == -6))) {
        channel.sco = sco;
        channel.width = 1u; /* VHT80 / HE80 / EHT80 */
        channel.center1 = seg0;
    }
    return channel;
}

typedef struct Mt6639StaCallbacks {
    void *ctx;
    void (*on_eth_rx)(void *ctx, const uint8_t *eth, uint32_t len);
    void (*on_connect_done)(void *ctx, int result);
    void (*on_link_lost)(void *ctx, int reason);
    void (*on_auth_start)(const Mt6639Ops *ops, uint8_t hw_band, uint8_t token);
} Mt6639StaCallbacks;

typedef struct Mt6639CnmAuthBand {
    bool reported;
    uint8_t dbdc_enabled;
    uint8_t timeline_enabled;
    uint8_t channel_count;
    uint8_t first_channel;
    uint8_t station_channel;
    uint8_t station_width;
    uint8_t station_center1;
} Mt6639CnmAuthBand;

typedef struct Mt6639CnmAuthInfo {
    uint8_t seq;
    bool received;
    bool station_reported;
    uint8_t station[12]; /* first UNI_EVENT_CNM_BSS_INFO record (BSS 0) */
    Mt6639CnmAuthBand bands[3];
} Mt6639CnmAuthInfo;

typedef struct Mt6639AuthTxPower {
    uint8_t seq;
    bool received;
    uint8_t channel_band;
    uint8_t format;
    int8_t cck_1m;
    int8_t ofdm_6m;
} Mt6639AuthTxPower;

typedef struct Mt6639StaState {
    bool     activated;
    bool     bss_active;
    bool     radio_on;
    bool     scanning;
    bool     scan_in_flight;
    uint32_t nvram_frags_sent;
    uint8_t  mac[6];
    uint8_t  scan_seq;
    uint8_t  last_scan_done_seq;
    uint8_t  last_scan_done_chans;
    uint32_t last_scan_done_bcns;
    uint32_t scans_started;
    uint32_t scans_done;
    uint32_t scans_cancelled;
    uint32_t scans_timed_out;
    uint64_t scan_started_ms;

    /* RX4 / RX5 / RX6 / RX7 observability counters */
    uint32_t rx_frames_total;
    uint32_t rx_frames_rxd_ok;
    uint32_t rx_frames_beacons;
    uint32_t rx_frames_probes;
    uint32_t rx_frames_other_mgmt;
    uint32_t rx_frames_data;
    uint32_t rx_frames_eth_delivered;
    uint32_t rx_frames_eapol;
    uint32_t rx_frames_fcs_err;
    uint32_t rx_frames_non_normal;
    uint32_t last_non_normal_w0;
    uint32_t rx6_evts_total;
    uint32_t rx6_scan_done_evts;
    uint8_t  last_rx6_eid;
    uint32_t rx6_unhandled_evts;
    uint8_t  last_rx6_unhandled_eid;
    uint32_t rx6_fw_log_evts;
    uint32_t rx6_hw_report_evts;
    uint32_t rx6_add_key_done_evts;
    uint32_t rx6_ba_offload_evts;
    uint32_t rx6_stats_evts;
    uint32_t rx6_mbmc_evts;
    bool     mbmc_enabled;
    uint8_t  mbmc_switch_ok;
    uint8_t  mbmc_bss_bitmap;
    uint16_t mbmc_band_bitmap;
    uint32_t rx6_bcn_timeout_evts;
    uint8_t  last_bcn_timeout_bss;
    uint8_t  last_bcn_timeout_reason;
    uint32_t rx6_cnm_other_evts;
    uint16_t last_cnm_other_tag;
    uint32_t rx6_bss_absence_evts;
    uint8_t  last_bss_absence_index;
    uint8_t  last_bss_absent;
    uint8_t  last_bss_absence_quota;
    uint32_t rx6_cnm_cmd_results;
    uint32_t last_cnm_cmd_status;
    uint8_t  last_cnm_cmd_seq;
    uint32_t rx6_cmd_result_evts;
    uint16_t last_cmd_res_cid;
    uint32_t last_cmd_res_status;
    uint32_t rx6_cmd_result_errs;
    uint32_t nvram_results;
    uint32_t nvram_result_errors;
    struct {
        uint16_t cid;
        uint8_t seq;
        uint32_t status;
    } first_cmd_errors[4];
    uint32_t rx6_sleep_notify_evts;
    uint32_t rx6_tx_done_evts;
    uint8_t  last_tx_done_pid;
    uint8_t  last_tx_done_status;
    uint8_t  last_tx_done_widx;
    uint8_t  last_tx_done_cnt;
    uint8_t  last_tx_done_flush;
    uint16_t last_tx_done_sn;
    uint16_t last_tx_done_rate;
    uint32_t rx6_cnm_grants;
    uint8_t  last_cnm_token;
    uint8_t  last_cnm_status;
    uint8_t  last_cnm_channel;
    uint8_t  last_cnm_hw_band;
    uint32_t last_cnm_interval_ms;
    uint8_t  last_mgmt_subtype;
    uint8_t  last_mgmt_source[6];
    uint16_t last_mgmt_len;

    /* TX observability counters */
    uint32_t tx_mgmt_sent;
    uint32_t tx_eapol_sent;
    uint32_t tx_data_sent;
    uint32_t tx_data_err;
    uint16_t mgmt_seq_num;

    /* Station connection & 4-Way Handshake state (Phase 2B-2B) */
    Mt6639ConnState conn_state;
    int32_t  conn_last_result;
    uint16_t conn_last_reason;
    uint8_t  conn_target_ssid[32];
    uint8_t  conn_target_ssid_len;
    uint8_t  conn_target_bssid[6];
    bool     conn_has_target_bssid;
    char     conn_pass[65];
    uint8_t  conn_pass_len;

    uint8_t  conn_bssid[6];
    uint8_t  conn_ssid[32];
    uint8_t  conn_ssid_len;
    uint32_t conn_freq_mhz;
    uint8_t  conn_channel;
    uint8_t  conn_band;
    uint8_t  conn_hw_band;
    Mt6639JoinChannel conn_join_channel;
    Mt6639JoinChannel conn_granted_channel;
    int8_t   conn_signal_dbm;
    uint16_t conn_beacon_int;
    uint8_t  conn_dtim_period;
    bool     conn_pm_enabled;
    uint16_t conn_aid;
    uint8_t  conn_cnm_token;
    uint8_t  conn_cnm_cmd_seq;
    bool     conn_cnm_active;
    bool     conn_cnm_retried;
    uint64_t conn_cnm_deadline_ms;
    bool     conn_is_wpa2;
    bool     conn_use_sae;
    bool     conn_use_pmf;
    bool     conn_sae_h2e;
    bool     conn_sae_can_fallback_wpa2;
    bool     conn_is_qos;
    bool     conn_has_ht;
    bool     conn_has_vht;
    bool     conn_has_he;
    bool     conn_has_eht;
    uint8_t  conn_phy_type_set;     /* Negotiated PHY_TYPE_BIT_* */
    uint8_t  conn_nss;              /* Negotiated spatial streams (1 or 2) */
    uint16_t conn_bw_mhz;           /* Negotiated channel width (20/40/80/160) */
    uint16_t conn_ht_cap;           /* Peer/negotiated HT Cap Info */
    uint8_t  conn_ht_ampdu;         /* Peer HT A-MPDU params */
    uint8_t  conn_ht_mcs[2];        /* Peer HT MCS bytes 0..1 */
    uint32_t conn_vht_cap;          /* Negotiated VHT Cap Info (<=160 MHz) */
    uint16_t conn_vht_rx_mcs;       /* Negotiated VHT Rx MCS map (clamped 2x2) */
    uint16_t conn_vht_tx_mcs;       /* Negotiated VHT Tx MCS map (clamped 2x2) */
    uint8_t  conn_he_mac_cap[6];    /* Peer HE MAC Cap */
    uint8_t  conn_he_phy_cap[11];   /* Peer HE PHY Cap (<=160 MHz) */
    uint16_t conn_he_rx_mcs_80;     /* Negotiated HE Rx MCS <=80 MHz (clamped 2x2) */
    uint16_t conn_he_tx_mcs_80;     /* Negotiated HE Tx MCS <=80 MHz (clamped 2x2) */
    uint16_t conn_he_rx_mcs_160;    /* Negotiated HE Rx MCS 160 MHz (clamped 2x2 or 0xFFFF) */
    uint16_t conn_he_tx_mcs_160;    /* Negotiated HE Tx MCS 160 MHz (clamped 2x2 or 0xFFFF) */
    bool     conn_he_op_valid;      /* Peer HE Operation parameters populated */
    uint8_t  conn_he_bss_color;     /* HE BSS Color (0..63) */
    bool     conn_he_bss_color_en;  /* !BSS_COLOR_DISABLED */
    uint16_t conn_he_txop_rts;      /* TXOP Duration RTS Threshold (10-bit) */
    uint8_t  conn_he_pe_dur;        /* Default PE Duration (3-bit) */
    bool     conn_he_er_su_dis;     /* ER SU Disable */
    uint16_t conn_he_basic_mcs;     /* Basic HE-MCS and NSS Set */
    uint8_t  conn_eht_mac_cap[2];   /* Peer EHT MAC Cap */
    uint8_t  conn_eht_phy_cap[9];   /* Peer EHT PHY Cap */
    uint8_t  conn_eht_mcs_80[3];    /* Peer EHT MCS <=80 MHz (clamped 2x2) */
    uint8_t  conn_eht_mcs_160[3];   /* Peer EHT MCS 160 MHz (clamped 2x2) */
    bool     conn_eht_op_valid;     /* Peer EHT Operation present */
    bool     conn_eht_dscb_present; /* Peer EHT DSCB present */
    uint8_t  conn_eht_ctrl;         /* EHT Op Control */
    uint8_t  conn_eht_ccfs0;        /* EHT Op CCFS0 */
    uint8_t  conn_eht_ccfs1;        /* EHT Op CCFS1 */
    uint16_t conn_eht_dscb;         /* EHT Disabled Subchannel Bitmap */
    Mt6639WmmAcParm conn_wmm_ac[4]; /* WMM EDCA params: 0=BE, 1=BK, 2=VI, 3=VO */
    uint32_t conn_phy_mode;         /* Apple80211 PHY mode (0x2..0x200) */
    uint32_t conn_tx_rate_100kbps;  /* Estimated link PHY rate (100 kbps units) */
    uint8_t  conn_group_cipher;
    bool     conn_ptk_installed;
    bool     conn_gtk_installed;
    bool     conn_igtk_installed;
    uint8_t  conn_gtk_id;
    uint8_t  conn_igtk_id;
    uint8_t  conn_eapol_desc_ver;
    uint8_t  conn_retries;
    uint64_t conn_state_ms;
    uint64_t conn_started_ms;
    uint32_t auth_channel_beacons;
    uint32_t auth_target_beacons;
    uint64_t auth_first_target_beacon_ms;
    uint64_t auth_last_target_beacon_ms;
    Mt6639CnmAuthInfo auth_cnm;
    Mt6639AuthTxPower auth_tx_power;

    uint8_t  conn_rsn_ie[48];       /* RSN IE (+ optional 3B RSNX IE for SAE H2E) */
    uint8_t  conn_rsn_ie_len;
    uint8_t  conn_pmk[32];
    uint8_t  conn_snonce[32];
    uint8_t  conn_anonce[32];
    uint8_t  conn_ptk[48]; /* KCK[0..15], KEK[16..31], TK[32..47] */
    uint8_t  conn_replay_ctr[8];
    uint32_t conn_nonce_ctr;
    Mt6639SaeCtx conn_sae;
    uint8_t  conn_sae_token[64];
    uint8_t  conn_sae_token_len;
    bool     conn_sae_token_is_ie;

    /* Deferred hardware actions triggered during RX processing */
    bool     pending_sae_commit_retry;
    bool     pending_sae_confirm;
    bool     pending_sae_fallback_wpa2;
    bool     pending_send_assoc;
    bool     pending_assoc_done;
    bool     pending_eapol_m2;
    bool     pending_eapol_m4;
    bool     pending_group_m2;
    bool     pending_disconnect;
    int      pending_disconnect_result;
    int      pending_disconnect_reason;
    uint8_t  pending_gtk[32];
    uint8_t  pending_gtk_len;
    uint8_t  pending_gtk_id;
    uint8_t  pending_gtk_rsc[8];
    uint8_t  pending_group_replay[8];
    bool     pending_igtk_valid;
    uint8_t  pending_igtk[16];
    uint8_t  pending_igtk_ipn[6];
    uint8_t  pending_igtk_id;

    uint32_t bss_count;
    Mt6639BssEntry bss[MT6639_STA_MAX_BSS];
} Mt6639StaState;

/* =========================================================================
 * 3. Channel / Frequency Conversion & Endian Helpers
 * ========================================================================= */
static inline uint32_t mt6639_chan_to_freq_mhz(uint8_t band, uint8_t ch)
{
    if (band == MT6639_BAND_2G4 || (band == 0u && ch >= 1u && ch <= 14u)) {
        if (ch == 14u) return 2484u;
        if (ch >= 1u && ch <= 13u) return 2407u + (uint32_t)ch * 5u;
        return 0u;
    }
    if (band == MT6639_BAND_5G || (band == 0u && ch >= 32u && ch <= 177u)) {
        if (ch >= 32u && ch <= 177u) return 5000u + (uint32_t)ch * 5u;
        return 0u;
    }
    if (band == MT6639_BAND_6G) {
        if (ch == 2u) return 5935u;
        if (ch >= 1u && ch <= 233u) return 5950u + (uint32_t)ch * 5u;
        return 0u;
    }
    return 0u;
}

static inline bool mt6639_freq_mhz_to_chan(uint32_t mhz, uint8_t *out_band, uint8_t *out_ch)
{
    if (mhz == 2484u) {
        if (out_band) *out_band = MT6639_BAND_2G4;
        if (out_ch) *out_ch = 14u;
        return true;
    }
    if (mhz >= 2412u && mhz <= 2472u && ((mhz - 2407u) % 5u) == 0u) {
        if (out_band) *out_band = MT6639_BAND_2G4;
        if (out_ch) *out_ch = (uint8_t)((mhz - 2407u) / 5u);
        return true;
    }
    if (mhz >= 5160u && mhz <= 5885u && ((mhz - 5000u) % 5u) == 0u) {
        if (out_band) *out_band = MT6639_BAND_5G;
        if (out_ch) *out_ch = (uint8_t)((mhz - 5000u) / 5u);
        return true;
    }
    if (mhz == 5935u) {
        if (out_band) *out_band = MT6639_BAND_6G;
        if (out_ch) *out_ch = 2u;
        return true;
    }
    if (mhz >= 5955u && mhz <= 7115u && ((mhz - 5950u) % 5u) == 0u) {
        if (out_band) *out_band = MT6639_BAND_6G;
        if (out_ch) *out_ch = (uint8_t)((mhz - 5950u) / 5u);
        return true;
    }
    return false;
}

static inline void mt6639_put_le16(uint8_t *p, uint16_t v)
{
    memcpy(p, &v, 2u);
}

static inline void mt6639_put_le32(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, 4u);
}

static inline bool mt6639_mac_is_zero(const uint8_t mac[6])
{
    if (!mac) return true;
    for (uint32_t i = 0u; i < 6u; ++i) {
        if (mac[i] != 0u) return false;
    }
    return true;
}

/* =========================================================================
 * 4. Unified Command Builders (DEVINFO, BSSINFO, STAREC, CNM, BAND, SCAN)
 * ========================================================================= */
static inline uint32_t mt6639_build_uni_devinfo_active(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t own_mac_idx,
    bool active, const uint8_t mac[6])
{
    const bool p2p_device = own_mac_idx == MT6639_P2P_DEV_BSS_IDX;
    uint8_t p[16];
    memset(p, 0, sizeof(p));
    p[0] = own_mac_idx;
    p[1] = p2p_device ? MT6639_DBDC_BAND_ALL : MT6639_DBDC_BAND_AUTO;
    mt6639_put_le16(p + 4u, MT6639_UNI_DEVINFO_TAG_ACTIVE);
    mt6639_put_le16(p + 6u, 12u);
    p[8] = active ? 1u : 0u;
    p[9] = 0u; /* ucMldLinkIdx = Link 0 (gen4m nic.c:2175, 2223) */
    if (mac && (!p2p_device || active)) memcpy(p + 10u, mac, 6u);
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_DEVINFO,
        MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY,
        seq, p, (uint32_t)sizeof(p));
}

static inline uint32_t mt6639_build_uni_bssinfo_activate(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx, uint8_t own_mac_idx,
    bool active, const uint8_t own_mac[6])
{
    const bool p2p_device = bss_idx == MT6639_P2P_DEV_BSS_IDX;
    uint8_t p[56];
    memset(p, 0, sizeof(p));
    p[0] = bss_idx;

    /* Tag 0x0000: UNI_CMD_BSSINFO_BASIC (32B), matching Android nicUniCmdBssActivateCtrl */
    uint8_t *basic = p + 4u;
    mt6639_put_le16(basic + 0u, MT6639_UNI_BSSINFO_TAG_BASIC);
    mt6639_put_le16(basic + 2u, 32u);
    basic[4] = active ? 1u : 0u;
    basic[5] = own_mac_idx;
    basic[6] = own_mac_idx;                   /* ucHwBSSIndex */
    basic[7] = MT6639_DBDC_BAND_AUTO;         /* ucDbdcIdx */
    mt6639_put_le32(basic + 8u, p2p_device ? MT6639_CONN_P2P_DEV : MT6639_CONN_INFRA_STA);
    basic[12] = MT6639_MEDIA_STATE_DISCONNECTED; /* MEDIA_STATE_DISCONNECTED = 1 (wsys_cmd_handler_fw.h:2119) */
    basic[13] = MT6639_DEFAULT_HW_WMM_INDEX;  /* ucWmmIdx = 3 (Android Activate WMM=3) */
    if (p2p_device && own_mac) memcpy(basic + 14u, own_mac, 6u);
    mt6639_put_le16(basic + 20u, p2p_device ? 0u : MT6639_STA_BMC_WLAN_IDX);
    mt6639_put_le16(basic + 22u, 0u);         /* u2BcnInterval = 0 while disconnected */
    basic[24] = 0u;                           /* ucDtimPeriod = 0 while disconnected */
    basic[25] = p2p_device ? 0x3Cu : 0u;      /* O81A P2P Device PHY mode */
    mt6639_put_le16(basic + 26u, MT6639_STA_REC_NOT_FOUND);
    mt6639_put_le16(basic + 28u, p2p_device ? 2u : 0u); /* PHY_TYPE_ERP_P2P_INDEX */
    basic[30] = 0u;                           /* ucPhyModeExt = 0x0 (matching Android Activate) */
    basic[31] = 0u;                           /* ucMldLinkIdx = 0 (Android Link=0) */

    /* Tag 0x001A: UNI_CMD_BSSINFO_MLD (20B) */
    uint8_t *mld = p + 4u + 32u;
    mt6639_put_le16(mld + 0u, MT6639_UNI_BSSINFO_TAG_MLD);
    mt6639_put_le16(mld + 2u, 20u);
    mld[4] = MT6639_MLD_GROUP_NONE;
    mld[5] = (uint8_t)(bss_idx + MT6639_MAT_OWN_MLD_ID_BASE); /* OwnMldId = bss + 32 (cnm.c:2362) */
    if (own_mac) memcpy(mld + 6u, own_mac, 6u);
    mld[12] = MT6639_OM_REMAP_IDX_NONE;
    mld[13] = MT6639_MLD_LINK_ID_NONE;

    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_BSSINFO,
        MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY,
        seq, p, (uint32_t)sizeof(p));
}

/* RLM, protection and IFS precede RATE in the full BSS update and are also
 * the standalone SET_BSS_RLM_PARAM payload (gen4m nicUniCmdSetBssRlmImpl). */
#define MT6639_BSS_RLM_TAG_BYTES (16u + 8u + 20u)
static inline void mt6639_fill_bss_rlm_tags_nss(uint8_t *rlm, uint8_t band,
    uint8_t primary, Mt6639JoinChannel channel, uint8_t nss)
{
    const uint8_t streams = (nss >= 2u) ? 2u : 1u;
    mt6639_put_le16(rlm + 0u, MT6639_UNI_BSSINFO_TAG_RLM);
    mt6639_put_le16(rlm + 2u, 16u);
    rlm[4] = primary;
    rlm[5] = channel.center1;
    rlm[7] = (channel.width == 2u) ? 3u : (channel.width == 1u ? 2u : (channel.sco != 0u ? 1u : 0u)); /* BW_160/80/40/20 */
    rlm[8] = streams; /* TX spatial streams */
    rlm[9] = streams; /* RX spatial streams */
    rlm[10] = channel.sco != 0u ? (uint8_t)(channel.sco | 4u) : 0u;
    rlm[11] = channel.sco;
    rlm[12] = band;

    uint8_t *prot = rlm + 16u;
    mt6639_put_le16(prot + 0u, MT6639_UNI_BSSINFO_TAG_PROTECT);
    mt6639_put_le16(prot + 2u, 8u);

    uint8_t *ifs = prot + 8u;
    mt6639_put_le16(ifs + 0u, MT6639_UNI_BSSINFO_TAG_IFS_TIME);
    mt6639_put_le16(ifs + 2u, 20u);
    ifs[4] = 1u;
    mt6639_put_le16(ifs + 8u, (band != MT6639_BAND_2G4) ? 9u : 20u);
}

static inline void mt6639_fill_bss_rlm_tags(uint8_t *rlm, uint8_t band,
    uint8_t primary, Mt6639JoinChannel channel)
{
    mt6639_fill_bss_rlm_tags_nss(rlm, band, primary, channel, 1u);
}

static inline Mt6639JoinChannel mt6639_cap_channel_80m(uint8_t primary, Mt6639JoinChannel ch)
{
    if (ch.width == 2u) {
        ch.width = 1u;
        if (primary >= 36u && primary <= 48u) ch.center1 = 42u;
        else if (primary >= 52u && primary <= 64u) ch.center1 = 58u;
        else if (primary >= 100u && primary <= 112u) ch.center1 = 106u;
        else if (primary >= 116u && primary <= 128u) ch.center1 = 122u;
        else { ch.width = 0u; ch.center1 = primary; }
    }
    return ch;
}

static inline uint32_t mt6639_build_uni_bssinfo_join_rlm(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t band, uint8_t primary,
    Mt6639JoinChannel channel)
{
    uint8_t p[4u + MT6639_BSS_RLM_TAG_BYTES] = {0}; /* Station BSS 0 */
    /* Pre-Assoc Auth/Assoc frames are 20 MHz OFDM/CCK; keep join_rlm <=80 MHz to
     * avoid MT6639 MCU ROM assert (0x0080dcac) on 1x1 disconnected BW_160 RLM.
     * Full 2x2 160 MHz is programmed in BSSINFO_CONNECT right after AssocResp. */
    mt6639_fill_bss_rlm_tags(p + 4u, band, primary, mt6639_cap_channel_80m(primary, channel));
    return mt6639_build_uni_cmd(buf, cap, MT6639_UNI_CMD_ID_BSSINFO,
        MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY, seq, p, sizeof(p));
}

/* UNI_CMD_ID_BSSINFO (0x02) Tag 0x0015: UNI_CMD_BSSINFO_POWER_SAVE (4B hdr + 8B TLV = 12B).
 * ps_profile: 0 = ENUM_PSP_CONTINUOUS_ACTIVE (CAM, disables PS sleep & wakeup jitter). */
static inline uint32_t mt6639_build_uni_bssinfo_power_save(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx, uint8_t ps_profile)
{
    uint8_t p[12];
    memset(p, 0, sizeof(p));
    p[0] = bss_idx;
    mt6639_put_le16(p + 4u, MT6639_UNI_BSSINFO_TAG_POWER_SAVE);
    mt6639_put_le16(p + 6u, 8u);
    p[8] = ps_profile;
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_BSSINFO,
        MT6639_UNI_CMD_OPT_SET_ACK, seq, p, (uint32_t)sizeof(p));
}

/* UNI_CMD_ID_BSSINFO (0x02) Tag 0x0016: UNI_CMD_BSSINFO_STA_PM_ENABLE (4B hdr + 12B TLV = 16B).
 * Verified verbatim against gen4m nicUniCmdPmEnable (nic_uni_cmd_event.c:2370) +
 * nicPmIndicateBssConnected (nic.c:2972, fgSetQuery=TRUE, fgNeedResp=FALSE => ucOption=0x06). */
static inline uint32_t mt6639_build_uni_bssinfo_pm_enable(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx,
    uint16_t beacon_int, uint8_t dtim_period)
{
    uint8_t p[4u + 12u];
    memset(p, 0, sizeof(p));
    p[0] = bss_idx;
    uint8_t *t = p + 4u;
    mt6639_put_le16(t + 0u, MT6639_UNI_BSSINFO_TAG_PM_ENABLE);
    mt6639_put_le16(t + 2u, 12u);
    mt6639_put_le16(t + 4u, (beacon_int >= 20u) ? beacon_int : 100u);
    t[6] = (dtim_period != 0u) ? dtim_period : 1u;
    t[7] = 0u; /* ucBmpDeliveryAC */
    t[8] = 0u; /* ucBmpTriggerAC */
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_BSSINFO,
        MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY,
        seq, p, (uint32_t)sizeof(p));
}

/* UNI_CMD_ID_BSSINFO (0x02) Tag 0x001B: UNI_CMD_BSSINFO_STA_PM_DISABLE (4B hdr + 4B TLV = 8B).
 * Verified verbatim against gen4m nicUniCmdPmDisable (nic_uni_cmd_event.c:2339) +
 * nicPmIndicateBssAbort (nic.c:3066, fgSetQuery=TRUE, fgNeedResp=FALSE => ucOption=0x06). */
static inline uint32_t mt6639_build_uni_bssinfo_pm_disable(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx)
{
    uint8_t p[4u + 4u];
    memset(p, 0, sizeof(p));
    p[0] = bss_idx;
    uint8_t *t = p + 4u;
    mt6639_put_le16(t + 0u, MT6639_UNI_BSSINFO_TAG_PM_DISABLE);
    mt6639_put_le16(t + 2u, 4u);
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_BSSINFO,
        MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY,
        seq, p, (uint32_t)sizeof(p));
}

static inline void mt6639_wmm_set_defaults(Mt6639WmmAcParm ac[4])
{
    /* Standard IEEE 802.11 WMM STA EDCA defaults (AC0=BE, AC1=BK, AC2=VI, AC3=VO) */
    ac[0].aifsn = 3u; ac[0].ecw_min = 4u; ac[0].ecw_max = 10u; ac[0].txop_limit = 0u;
    ac[1].aifsn = 7u; ac[1].ecw_min = 4u; ac[1].ecw_max = 10u; ac[1].txop_limit = 0u;
    ac[2].aifsn = 2u; ac[2].ecw_min = 3u; ac[2].ecw_max = 4u;  ac[2].txop_limit = 94u;
    ac[3].aifsn = 2u; ac[3].ecw_min = 2u; ac[3].ecw_max = 3u;  ac[3].txop_limit = 47u;
}

/* UNI_CMD_ID_EDCA_SET (0x04): 4B UNI_CMD_EDCA + 4x 12B UNI_CMD_EDCA_AC_PARM = 52B payload.
 * Verified verbatim against gen4m nicUniCmdUpdateEdcaSet (nic_uni_cmd_event.c:4667). */
static inline uint32_t mt6639_build_uni_edca_set(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx, const Mt6639WmmAcParm ac[4])
{
    uint8_t p[4u + 4u * 12u];
    memset(p, 0, sizeof(p));
    p[0] = bss_idx;
    for (uint8_t i = 0u; i < 4u; ++i) {
        uint8_t *t = p + 4u + (uint32_t)i * 12u;
        mt6639_put_le16(t + 0u, MT6639_UNI_EDCA_TAG_AC_PARM);
        mt6639_put_le16(t + 2u, 12u);
        t[4] = i; /* WMM_AC_BE=0, BK=1, VI=2, VO=3 */
        t[5] = MT6639_UNI_EDCA_ALL_BITS;
        t[6] = ac[i].ecw_min;
        t[7] = ac[i].ecw_max;
        mt6639_put_le16(t + 8u, ac[i].txop_limit);
        t[10] = ac[i].aifsn;
    }
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_EDCA_SET,
        MT6639_UNI_CMD_OPT_SET_ACK, seq, p, (uint32_t)sizeof(p));
}

/* Full BSSINFO update with BASIC(32B) + RLM(16B) + PROTECT(8B) + IFS_TIME(20B) +
 * RATE(16B) + SEC(8B) + QBSS(8B) + [BSS_COLOR(8B) + HE(16B)] + [EHT(16B)] + MLD(20B)
 * matching gen4m nicUniCmdSetBssInfo. */
static inline uint32_t mt6639_build_uni_bssinfo_connect_sta(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx, uint8_t own_mac_idx,
    const Mt6639StaState *sta)
{
    if (!sta) return 0u;
    uint8_t p[4u + 32u + MT6639_BSS_RLM_TAG_BYTES + 16u + 8u + 8u + 8u + 16u + 16u + 20u];
    memset(p, 0, sizeof(p));
    p[0] = bss_idx;

    const uint8_t band = sta->conn_band;
    const uint8_t phy_set = sta->conn_phy_type_set
        ? sta->conn_phy_type_set
        : (uint8_t)((band != MT6639_BAND_2G4)
                    ? MT6639_PHY_TYPE_BIT_OFDM
                    : (MT6639_PHY_TYPE_BIT_HR_DSSS | MT6639_PHY_TYPE_BIT_ERP));
    const uint16_t wmode = mt6639_phy_type_to_wmode(phy_set);
    const uint16_t nonht_phy = (band != MT6639_BAND_2G4)
        ? MT6639_NONHT_PHY_OFDM
        : MT6639_NONHT_PHY_ERP;

    uint32_t off = 4u;
    /* Tag 0x0000: UNI_CMD_BSSINFO_BASIC (32B) */
    uint8_t *basic = p + off;
    mt6639_put_le16(basic + 0u, MT6639_UNI_BSSINFO_TAG_BASIC);
    mt6639_put_le16(basic + 2u, 32u);
    basic[4] = 1u; /* ucActive */
    basic[5] = own_mac_idx;
    basic[6] = own_mac_idx;
    basic[7] = sta->conn_hw_band;
    mt6639_put_le32(basic + 8u, MT6639_CONN_INFRA_STA);
    basic[12] = MT6639_MEDIA_STATE_CONNECTED;
    basic[13] = 0u; /* ucWmmIdx */
    memcpy(basic + 14u, sta->conn_bssid, 6u);
    mt6639_put_le16(basic + 20u, MT6639_STA_BMC_WLAN_IDX);
    mt6639_put_le16(basic + 22u, (sta->conn_beacon_int >= 20u) ? sta->conn_beacon_int : 100u);
    basic[24] = (sta->conn_dtim_period != 0u) ? sta->conn_dtim_period : 1u;
    basic[25] = (uint8_t)(wmode & 0xFFu);
    mt6639_put_le16(basic + 26u, MT6639_STA_AP_WLAN_IDX);
    mt6639_put_le16(basic + 28u, nonht_phy); /* OFDM(3) on 5/6G fixes BEACON_TIMEOUT reason=10! */
    basic[30] = (uint8_t)((wmode >> 8u) & 0xFFu);
    basic[31] = 0u; /* ucMldLinkIdx = 0 */
    off += 32u;

    /* Preserve granted channel geometry (20/40/80/160 MHz) and negotiated NSS (1x1 or 2x2). */
    Mt6639JoinChannel channel = sta->conn_granted_channel;
    if (channel.center1 == 0u) channel.center1 = sta->conn_channel;
    mt6639_fill_bss_rlm_tags_nss(p + off, band, sta->conn_channel, channel, sta->conn_nss ? sta->conn_nss : 1u);
    off += MT6639_BSS_RLM_TAG_BYTES;

    /* Tag 0x000B: UNI_CMD_BSSINFO_RATE (16B) */
    uint8_t *rate = p + off;
    mt6639_put_le16(rate + 0u, MT6639_UNI_BSSINFO_TAG_RATE);
    mt6639_put_le16(rate + 2u, 16u);
    mt6639_put_le16(rate + 4u, (band != MT6639_BAND_2G4) ? MT6639_RATE_SET_OP_5G : MT6639_RATE_SET_OP_2G4);
    mt6639_put_le16(rate + 6u, (band != MT6639_BAND_2G4) ? MT6639_RATE_SET_BASIC_5G : MT6639_RATE_SET_BASIC_2G4);
    off += 16u;

    /* Tag 0x0010: UNI_CMD_BSSINFO_SEC (8B) */
    uint8_t *sec = p + off;
    mt6639_put_le16(sec + 0u, MT6639_UNI_BSSINFO_TAG_SEC);
    mt6639_put_le16(sec + 2u, 8u);
    sec[4] = sta->conn_use_sae ? MT6639_AUTH_MODE_WPA3_SAE
                               : (sta->conn_is_wpa2 ? MT6639_AUTH_MODE_WPA2_PSK : MT6639_AUTH_MODE_OPEN);
    sec[5] = (sta->conn_is_wpa2 || sta->conn_use_sae) ? MT6639_ENC_STATUS_CCMP : MT6639_ENC_STATUS_DISABLED;
    sec[6] = (sta->conn_is_wpa2 || sta->conn_use_sae) ? MT6639_CIPHER_CCMP : MT6639_CIPHER_NONE;
    off += 8u;

    /* Tag 0x000F: UNI_CMD_BSSINFO_QBSS (8B) */
    uint8_t *qbss = p + off;
    mt6639_put_le16(qbss + 0u, MT6639_UNI_BSSINFO_TAG_QBSS);
    mt6639_put_le16(qbss + 2u, 8u);
    qbss[4] = sta->conn_is_qos ? 1u : 0u;
    off += 8u;

    /* Tags 0x0004 (BSS_COLOR, 8B) + 0x0005 (HE, 16B) when 802.11ax negotiated */
    if (sta->conn_has_he && sta->conn_he_op_valid) {
        uint8_t *col = p + off;
        mt6639_put_le16(col + 0u, MT6639_UNI_BSSINFO_TAG_BSS_COLOR);
        mt6639_put_le16(col + 2u, 8u);
        col[4] = sta->conn_he_bss_color_en ? 1u : 0u;
        col[5] = sta->conn_he_bss_color & 0x3Fu;
        off += 8u;

        uint8_t *he = p + off;
        mt6639_put_le16(he + 0u, MT6639_UNI_BSSINFO_TAG_HE);
        mt6639_put_le16(he + 2u, 16u);
        mt6639_put_le16(he + 4u, sta->conn_he_txop_rts);
        he[6] = sta->conn_he_pe_dur;
        he[7] = sta->conn_he_er_su_dis ? 1u : 0u;
        mt6639_put_le16(he + 8u,  sta->conn_he_basic_mcs);
        mt6639_put_le16(he + 10u, sta->conn_he_basic_mcs);
        mt6639_put_le16(he + 12u, sta->conn_he_basic_mcs);
        off += 16u;
    }

    /* Tag 0x001E: UNI_CMD_BSSINFO_EHT (16B) when 802.11be negotiated (nic_uni_cmd_event.c:2644) */
    if (sta->conn_has_eht) {
        uint8_t *eht = p + off;
        mt6639_put_le16(eht + 0u, MT6639_UNI_BSSINFO_TAG_EHT);
        mt6639_put_le16(eht + 2u, 16u);
        eht[4] = sta->conn_eht_op_valid ? 1u : 0u;
        eht[5] = sta->conn_eht_dscb_present ? 1u : 0u;
        eht[6] = sta->conn_eht_ctrl;
        eht[7] = sta->conn_eht_ccfs0;
        eht[8] = sta->conn_eht_ccfs1;
        eht[9] = 0u;
        mt6639_put_le16(eht + 10u, sta->conn_eht_dscb);
        off += 16u;
    }

    /* Tag 0x001A: UNI_CMD_BSSINFO_MLD (20B) */
    uint8_t *mld = p + off;
    mt6639_put_le16(mld + 0u, MT6639_UNI_BSSINFO_TAG_MLD);
    mt6639_put_le16(mld + 2u, 20u);
    mld[4] = MT6639_MLD_GROUP_NONE;
    mld[5] = (uint8_t)(bss_idx + MT6639_MAT_OWN_MLD_ID_BASE);
    memcpy(mld + 6u, sta->mac, 6u);
    mld[12] = MT6639_OM_REMAP_IDX_NONE;
    mld[13] = MT6639_MLD_LINK_ID_NONE;
    off += 20u;

    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_BSSINFO,
        MT6639_UNI_CMD_OPT_SET_ACK,
        seq, p, off);
}

static inline uint32_t mt6639_build_uni_bssinfo_connect(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx, uint8_t own_mac_idx,
    const uint8_t own_mac[6], const uint8_t bssid[6],
    uint8_t band, uint8_t ch, uint8_t hw_band, uint16_t beacon_int,
    bool is_wpa2, bool is_qos)
{
    Mt6639StaState tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (own_mac) memcpy(tmp.mac, own_mac, 6u);
    if (bssid) memcpy(tmp.conn_bssid, bssid, 6u);
    tmp.conn_band = band;
    tmp.conn_channel = ch;
    tmp.conn_hw_band = hw_band;
    tmp.conn_granted_channel.center1 = ch;
    tmp.conn_beacon_int = beacon_int;
    tmp.conn_is_wpa2 = is_wpa2;
    tmp.conn_is_qos = is_qos;
    tmp.conn_nss = 1u;
    tmp.conn_phy_type_set = (uint8_t)((band != MT6639_BAND_2G4)
        ? MT6639_PHY_TYPE_BIT_OFDM
        : (MT6639_PHY_TYPE_BIT_HR_DSSS | MT6639_PHY_TYPE_BIT_ERP));
    return mt6639_build_uni_bssinfo_connect_sta(buf, cap, seq, bss_idx, own_mac_idx, &tmp);
}

/* UNI_CMD_ID_CNM (0x27) Tag 0x0000: UNI_CMD_CNM_CH_PRIVILEGE_REQ (4B hdr + 24B TLV) */
static inline uint32_t mt6639_build_uni_cnm_ch_req(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx, uint8_t token_id,
    uint8_t band, uint8_t ch, uint8_t hw_band, Mt6639JoinChannel channel,
    uint32_t max_interval_ms)
{
    uint8_t p[4u + 24u];
    memset(p, 0, sizeof(p));
    uint8_t *t = p + 4u;
    mt6639_put_le16(t + 0u, MT6639_UNI_CNM_TAG_CH_PRIVILEGE_REQ);
    mt6639_put_le16(t + 2u, 24u);
    t[4]  = bss_idx;
    t[5]  = token_id;
    t[6]  = ch;
    t[7]  = channel.sco; /* ucRfSco */
    t[8]  = band;
    t[9]  = channel.width; /* ucRfChannelWidth */
    t[10] = channel.center1; /* ucRfCenterFreqSeg1 */
    t[11] = 0u;
    t[12] = channel.width; /* ucRfChannelWidthFromAP */
    t[13] = channel.center1; /* ucRfCenterFreqSeg1FromAP */
    t[14] = 0u;
    t[15] = MT6639_CNM_JOIN;
    mt6639_put_le32(t + 16u, max_interval_ms);
    t[20] = hw_band; /* ucDBDCBand */
    t[21] = 0u;
    t[22] = 0u;
    /* cnmChMngrRequestPrivilege uses SET with fgNeedResp=false.
     * The asynchronous CH_GRANT is the completion for this request. */
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_CNM,
        MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY,
        seq, p, (uint32_t)sizeof(p));
}

/* UNI_CMD_ID_CNM (0x27) Tag 0x0001: UNI_CMD_CNM_CH_PRIVILEGE_ABORT (4B hdr + 12B TLV = 16B).
 * Android cnm.c:892 sends CH_ABORT as SET with fgNeedResp=FALSE (ucOption = 0x06, no OPT_ACK). */
static inline uint32_t mt6639_build_uni_cnm_ch_abort(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx, uint8_t token_id, uint8_t hw_band)
{
    uint8_t p[4u + 12u];
    memset(p, 0, sizeof(p));
    uint8_t *t = p + 4u;
    mt6639_put_le16(t + 0u, MT6639_UNI_CNM_TAG_CH_PRIVILEGE_ABORT);
    mt6639_put_le16(t + 2u, 12u);
    t[4] = bss_idx;
    t[5] = token_id;
    t[6] = hw_band;
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_CNM,
        MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY,
        seq, p, (uint32_t)sizeof(p));
}

/* UNI_CMD_ID_MBMC (0x28) Tag 0x0000: UNI_CMD_MBMC_SETTING (4B pad + 8B TLV = 12B -> 60B UNI_CMD).
 * Verified against Android nic_uni_cmd_event.c:1297-1334 + cnm.c:2561-2587 (fgNeedResp=FALSE). */
static inline uint32_t mt6639_build_uni_mbmc_setting(
    uint8_t *buf, size_t cap, uint8_t seq, bool mbmc_en, bool aa_mode_en)
{
    uint8_t p[12];
    memset(p, 0, sizeof(p));
    mt6639_put_le16(p + 4u, MT6639_UNI_MBMC_TAG_SETTING);
    mt6639_put_le16(p + 6u, 8u);
    p[8] = mbmc_en ? 1u : 0u;
    p[9] = aa_mode_en ? 1u : 0u;
    p[10] = 0u; /* ucRfBand (unused) */
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_MBMC,
        MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY,
        seq, p, (uint32_t)sizeof(p));
}

/* Query UNI commands use ucOption = UNI_CMD only (0x02, no OPT_ACK) per nic_uni_cmd_event.c:565-568. */
static inline uint32_t mt6639_build_uni_cnm_get_info(uint8_t *buf, size_t cap, uint8_t seq)
{
    uint8_t p[8] = {0}; /* UNI_CMD_CNM reserved header + UNI_CMD_CNM_GET_INFO */
    mt6639_put_le16(p + 4u, MT6639_UNI_CNM_TAG_GET_INFO);
    mt6639_put_le16(p + 6u, 4u);
    return mt6639_build_uni_cmd(buf, cap, MT6639_UNI_CMD_ID_CNM,
        MT6639_UNI_CMD_OPT_UNI_CMD, seq, p, sizeof(p));
}

static inline uint32_t mt6639_build_uni_tx_power_query(uint8_t *buf, size_t cap,
    uint8_t seq, uint8_t hw_band)
{
    uint8_t p[12] = {0}; /* UNI_CMD_TXPOWER_CONFIG + TAG_HDR + CMD_TX_POWER_SHOW_INFO */
    mt6639_put_le16(p + 4u, MT6639_TX_POWER_SHOW_INFO);
    mt6639_put_le16(p + 6u, 8u);
    p[8] = MT6639_TX_POWER_SHOW_INFO;
    p[9] = MT6639_TX_POWER_ALL_RATES;
    p[10] = hw_band;
    return mt6639_build_uni_cmd(buf, cap, MT6639_UNI_CMD_ID_TX_POWER,
        MT6639_UNI_CMD_OPT_UNI_CMD, seq, p, sizeof(p));
}

/* UNI_CMD_ID_STAREC (0x03) matching gen4m arUpdateStaRecTable[] order (nic_uni_cmd_event.c:4302):
 * 8B hdr + BASIC(20B) + [HT_BASIC(8B) + VHT_BASIC(16B) + HE_BASIC(28B)] +
 * STATE_CHANGED(16B) + PHY_INFO(12B) + RA_INFO(16B) + [BA_OFFLOAD(16B) + EHT_BASIC(40B)] */
static inline uint32_t mt6639_build_uni_starec_update_sta(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx, uint8_t wlan_idx,
    uint8_t sta_state, bool is_new, const Mt6639StaState *sta)
{
    if (!sta) return 0u;
    uint8_t p[8u + 20u + 8u + 16u + 28u + 16u + 12u + 16u + 16u + 40u];
    memset(p, 0, sizeof(p));
    p[0] = bss_idx;
    p[1] = wlan_idx; /* ucWlanIdxL */
    p[6] = 0u;       /* ucWlanIdxHnVer */

    const uint8_t band = sta->conn_band;
    const uint8_t base_phy = (uint8_t)((band != MT6639_BAND_2G4)
        ? MT6639_PHY_TYPE_BIT_OFDM
        : (MT6639_PHY_TYPE_BIT_HR_DSSS | MT6639_PHY_TYPE_BIT_ERP));
    const uint8_t phy_set = (sta_state >= 2u && sta->conn_phy_type_set != 0u)
        ? sta->conn_phy_type_set : base_phy;

    uint32_t off = 8u;
    /* 1. Tag 0x0000: UNI_CMD_STAREC_BASIC (20B) */
    uint8_t *basic = p + off;
    mt6639_put_le16(basic + 0u, MT6639_UNI_STAREC_TAG_BASIC);
    mt6639_put_le16(basic + 2u, 20u);
    mt6639_put_le32(basic + 4u, MT6639_CONN_INFRA_AP);
    basic[8] = 1u; /* ucConnectionState = STATE_CONNECTED, independent of ucStaState */
    basic[9] = sta->conn_is_qos ? 1u : 0u;
    mt6639_put_le16(basic + 10u, (sta_state >= 2u) ? sta->conn_aid : 0u);
    memcpy(basic + 12u, sta->conn_bssid, 6u);
    mt6639_put_le16(basic + 18u, is_new ? 0x0003u : 0x0001u); /* V2 | NEWSTAREC */
    off += 20u;

    /* 2..4. Peer HT / VHT / HE capabilities MUST precede STATE_CHANGED / PHY_INFO / RA per gen4m! */
    if (sta_state >= 2u) {
        if (sta->conn_has_ht && sta->conn_ht_cap != 0u) {
            uint8_t *ht = p + off;
            mt6639_put_le16(ht + 0u, MT6639_UNI_STAREC_TAG_HT_BASIC);
            mt6639_put_le16(ht + 2u, 8u);
            mt6639_put_le16(ht + 4u, sta->conn_ht_cap);
            mt6639_put_le16(ht + 6u, 0u);
            off += 8u;
        }
        if (sta->conn_has_vht && sta->conn_vht_cap != 0u) {
            uint8_t *vht = p + off;
            mt6639_put_le16(vht + 0u, MT6639_UNI_STAREC_TAG_VHT_BASIC);
            mt6639_put_le16(vht + 2u, 16u);
            mt6639_put_le32(vht + 4u, sta->conn_vht_cap);
            mt6639_put_le16(vht + 8u, sta->conn_vht_rx_mcs);
            mt6639_put_le16(vht + 10u, sta->conn_vht_tx_mcs);
            off += 16u;
        }
        if (sta->conn_has_he) {
            uint8_t *he = p + off;
            mt6639_put_le16(he + 0u, MT6639_UNI_STAREC_TAG_HE_BASIC);
            mt6639_put_le16(he + 2u, 28u);
            memcpy(he + 4u, sta->conn_he_mac_cap, 6u);
            memcpy(he + 10u, sta->conn_he_phy_cap, 11u);
            he[21] = 2u; /* ucPktExt = 2 (mobile, nic_uni_cmd_event.c:3871) */
            mt6639_put_le16(he + 22u, sta->conn_he_rx_mcs_80);
            mt6639_put_le16(he + 24u, sta->conn_he_rx_mcs_160 ? sta->conn_he_rx_mcs_160 : 0xFFFFu);
            mt6639_put_le16(he + 26u, 0xFFFFu); /* BW80+80 unsupported */
            off += 28u;
        }
    }

    /* 5. Tag 0x0007: UNI_CMD_STAREC_STATE_INFO (16B) */
    uint8_t *st = p + off;
    mt6639_put_le16(st + 0u, MT6639_UNI_STAREC_TAG_STATE_CHANGED);
    mt6639_put_le16(st + 2u, 16u);
    st[4] = sta_state;
    mt6639_put_le32(st + 8u, 0u);  /* u4Flags */
    st[12] = 0u;                   /* ucVhtOpMode */
    st[13] = 0u;                   /* ucActionType = STA_REC_CMD_ACTION_STA */
    off += 16u;

    /* 6. Tag 0x0015: UNI_CMD_STAREC_PHY_INFO (12B) */
    uint8_t *phy = p + off;
    mt6639_put_le16(phy + 0u, MT6639_UNI_STAREC_TAG_PHY_INFO);
    mt6639_put_le16(phy + 2u, 12u);
    mt6639_put_le16(phy + 4u, (band != MT6639_BAND_2G4) ? MT6639_RATE_SET_BASIC_5G : MT6639_RATE_SET_BASIC_2G4);
    phy[6] = phy_set;
    phy[7] = (sta_state >= 2u && sta->conn_has_ht) ? sta->conn_ht_ampdu : 0u;
    phy[8] = MT6639_RTS_POLICY_LEGACY;
    phy[9] = 160u; /* nominal RCPI */
    off += 12u;

    /* 7. Tag 0x0001: UNI_CMD_STAREC_RA_INFO (16B, nic_uni_cmd_event.c:4200) */
    uint8_t *ra = p + off;
    mt6639_put_le16(ra + 0u, MT6639_UNI_STAREC_TAG_RA);
    mt6639_put_le16(ra + 2u, 16u);
    mt6639_put_le16(ra + 4u, (band != MT6639_BAND_2G4) ? MT6639_RATE_SET_OP_5G : MT6639_RATE_SET_OP_2G4);
    ra[6] = (sta_state >= 2u && sta->conn_has_ht && sta->conn_ht_mcs[0]) ? sta->conn_ht_mcs[0] : 0xFFu;
    if (sta_state >= 2u && sta->conn_has_ht && sta->conn_nss >= 2u) {
        ra[7] = sta->conn_ht_mcs[1] ? sta->conn_ht_mcs[1] : 0xFFu;
    }
    off += 16u;

    /* 8..9. BA_OFFLOAD(0x16) and EHT_BASIC(0x22) after RA per arUpdateStaRecTable[] */
    if (sta_state >= 2u) {
        if (sta->conn_has_ht || sta->conn_has_vht || sta->conn_has_he || sta->conn_has_eht) {
            uint8_t *ba = p + off;
            mt6639_put_le16(ba + 0u, MT6639_UNI_STAREC_TAG_BA_OFFLOAD);
            mt6639_put_le16(ba + 2u, 16u);
            ba[4] = 1u; /* ucTxAmpdu */
            ba[5] = 1u; /* ucRxAmpdu */
            ba[6] = 0u; /* ucTxAmsduInAmpdu: keep single MSDU within 4KB RX buf */
            ba[7] = 0u; /* ucRxAmsduInAmpdu */
            mt6639_put_le32(ba + 8u, 0u);
            /* Keep BA window at 64 MPDUs while MT6639 host RRO 3.1 (fgEnableRro) is disabled:
             * live V68 testing proved u2RxBaSize=256 without RRO causes ZTE Wi-Fi 7 APs to
             * negotiate 256-bit Extended BlockAck and stall to 0.1 Mbps / 1016 ms RTT, while
             * 64-MPDU A-MPDUs (96 KB/burst) remain non-RRO safe across all Wi-Fi 4/5/6/7 APs. */
            mt6639_put_le16(ba + 12u, 64u); /* u2TxBaSize */
            mt6639_put_le16(ba + 14u, 64u); /* u2RxBaSize */
            off += 16u;
        }
        if (sta->conn_has_eht) {
            uint8_t *eht = p + off;
            mt6639_put_le16(eht + 0u, MT6639_UNI_STAREC_TAG_EHT_BASIC);
            mt6639_put_le16(eht + 2u, 40u);
            eht[4] = 0xFFu; /* aucPadding[0] = 0xff (nic_uni_cmd_event.c:3909) */
            eht[5] = 0x00u;
            memcpy(eht + 6u,  sta->conn_eht_mac_cap, 2u); /* u2EhtMacCap */
            memcpy(eht + 8u,  sta->conn_eht_phy_cap, 8u); /* u8EhtPhyCap (BIT0..63) */
            eht[16] = sta->conn_eht_phy_cap[8];           /* u8EhtPhyCapExt (BIT64..71) */
            /* aucMcsMap20MHzSta[4] at +24..+27 left 0 (non-20MHz-only STA) */
            memcpy(eht + 28u, sta->conn_eht_mcs_80, 3u);  /* aucMcsMap80MHz[3] */
            memcpy(eht + 31u, sta->conn_eht_mcs_160, 3u); /* aucMcsMap160MHz[3] */
            /* aucMcsMap320MHz[3] at +34..+36 left 0 */
            off += 40u;
        }
    }

    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_STAREC,
        MT6639_UNI_CMD_OPT_SET_ACK,
        seq, p, off);
}

static inline uint32_t mt6639_build_uni_starec_update(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx, uint8_t wlan_idx,
    const uint8_t peer_mac[6], uint8_t sta_state, uint16_t aid,
    bool is_qos, uint8_t band, bool is_new)
{
    Mt6639StaState tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (peer_mac) memcpy(tmp.conn_bssid, peer_mac, 6u);
    tmp.conn_aid = aid;
    tmp.conn_is_qos = is_qos;
    tmp.conn_band = band;
    tmp.conn_nss = 1u;
    return mt6639_build_uni_starec_update_sta(buf, cap, seq, bss_idx, wlan_idx, sta_state, is_new, &tmp);
}

/* UNI_CMD_ID_STAREC (0x03) Tag 0x0025: REMOVE (8B hdr + 8B TLV = 16B) */
static inline uint32_t mt6639_build_uni_starec_remove(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx, uint8_t wlan_idx)
{
    uint8_t p[8u + 8u];
    memset(p, 0, sizeof(p));
    p[0] = bss_idx;
    p[1] = wlan_idx;
    uint8_t *t = p + 8u;
    mt6639_put_le16(t + 0u, MT6639_UNI_STAREC_TAG_REMOVE);
    mt6639_put_le16(t + 2u, 8u);
    t[4] = 0u; /* STA_REC_CMD_ACTION_STA */
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_STAREC,
        MT6639_UNI_CMD_OPT_SET_ACK,
        seq, p, (uint32_t)sizeof(p));
}

/* UNI_CMD_ID_STAREC (0x03) Tag 0x0027: INSTALL_KEY_V3 (8B hdr + 68B TLV = 76B)
 * Exact struct UNI_CMD_STAREC_INSTALL_KEY3 layout (nic_uni_cmd_event.h:1157):
 *   +0: u2Tag(2), +2: u2Length(2), +4: ucAddRemove(1), +5: ucTxKey(1),
 *   +6: ucKeyType(1), +7: ucIsAuthenticator(1), +8: aucPeerAddr[6],
 *   +14: ucBssIdx(1), +15: ucAlgorithmId(1), +16: ucKeyId(1), +17: ucKeyLen(1),
 *   +18: ucWlanIndex(1), +19: ucMgmtProtection(1),
 *   +20: aucKeyMaterial[32], +52: aucKeyRsc[16] => total = 68B! */
static inline uint32_t mt6639_build_uni_starec_install_key_v3_ex(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx, uint8_t wlan_idx,
    bool add, bool is_pairwise, bool mgmt_prot, uint8_t key_id, uint8_t alg_id,
    const uint8_t peer_mac[6], const uint8_t *key, uint8_t key_len,
    const uint8_t *rsc, uint8_t rsc_len)
{
    uint8_t p[8u + 68u];
    memset(p, 0, sizeof(p));
    p[0] = bss_idx;
    p[1] = wlan_idx;

    uint8_t *t = p + 8u;
    mt6639_put_le16(t + 0u, MT6639_UNI_STAREC_TAG_INSTALL_KEY_V3);
    mt6639_put_le16(t + 2u, 68u);
    t[4]  = add ? 1u : 0u;
    t[5]  = is_pairwise ? 1u : 0u; /* ucTxKey */
    t[6]  = is_pairwise ? 1u : 0u; /* ucKeyType: 1=Pairwise, 0=Group */
    t[7]  = 0u;                    /* ucIsAuthenticator */
    if (peer_mac) memcpy(t + 8u, peer_mac, 6u);
    t[14] = bss_idx;
    t[15] = alg_id;
    t[16] = key_id;
    t[17] = (key_len <= 32u) ? key_len : 32u;
    t[18] = wlan_idx;
    t[19] = mgmt_prot ? 1u : 0u;   /* ucMgmtProtection (assignPmfFlag, wlan_oid.c:2301) */
    if (key && key_len > 0u) {
        memcpy(t + 20u, key, (key_len <= 32u) ? key_len : 32u);
    }
    if (rsc && rsc_len > 0u) {
        memcpy(t + 52u, rsc, (rsc_len <= 16u) ? rsc_len : 16u);
    }
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_STAREC,
        MT6639_UNI_CMD_OPT_SET_ACK,
        seq, p, (uint32_t)sizeof(p));
}

static inline uint32_t mt6639_build_uni_starec_install_key_v3(
    uint8_t *buf, size_t cap, uint8_t seq, uint8_t bss_idx, uint8_t wlan_idx,
    bool add, bool is_pairwise, uint8_t key_id, uint8_t alg_id,
    const uint8_t peer_mac[6], const uint8_t *key, uint8_t key_len,
    const uint8_t *rsc, uint8_t rsc_len)
{
    return mt6639_build_uni_starec_install_key_v3_ex(
        buf, cap, seq, bss_idx, wlan_idx, add, is_pairwise, false, key_id, alg_id,
        peer_mac, key, key_len, rsc, rsc_len);
}

static inline uint32_t mt6639_build_uni_band_config(
    uint8_t *buf, size_t cap, uint8_t seq, uint16_t tag, uint32_t value)
{
    uint8_t p[12];
    memset(p, 0, sizeof(p));
    p[0] = MT6639_DBDC_BAND_ALL;
    mt6639_put_le16(p + 4u, tag);
    mt6639_put_le16(p + 6u, 8u);
    mt6639_put_le32(p + 8u, value);
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_BAND_CONFIG,
        MT6639_UNI_CMD_OPT_SET_ACK,
        seq, p, (uint32_t)sizeof(p));
}

static inline uint32_t mt6639_build_uni_band_radio_onoff(
    uint8_t *buf, size_t cap, uint8_t seq, bool radio_on)
{
    return mt6639_build_uni_band_config(
        buf, cap, seq, MT6639_UNI_BAND_CFG_TAG_RADIO_ONOFF, radio_on ? 1u : 0u);
}

/* UNI_CMD_ID_WSYS_CONFIG (0x0B) Tag 0x0003: UNI_CMD_WSYS_CONFIG_FW_BASIC_CONFIG (4B pad + 12B TLV = 16B).
 * Sent immediately after GET_NIC_CAPABILITY_V2 in Android wlanUpdateBasicConfig (nic_uni_cmd_event.h:1665). */
static inline uint32_t mt6639_build_uni_wsys_basic_config(
    uint8_t *buf, size_t cap, uint8_t seq)
{
    uint8_t p[16];
    memset(p, 0, sizeof(p));
    mt6639_put_le16(p + 4u, MT6639_UNI_WSYS_TAG_FW_BASIC_CONFIG);
    mt6639_put_le16(p + 6u, 12u);
    /* u2RxChecksum=0, u2TxChecksum=0 (XNU en0 sends/receives raw frames), ucCtrlFlagAssertPath=0 */
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_WSYS_CONFIG,
        MT6639_UNI_CMD_OPT_SET_ACK,
        seq, p, (uint32_t)sizeof(p));
}

/* UNI_CMD_ID_NVRAM_SETTINGS (0x2E) Tag 0x0000: UNI_CMD_NVRAM_SETTINGS_FRAGMENT_PARAM
 * (4B aucPadding + 4B TLV hdr + 1500B CMD_NVRAM_FRAGMENT = 1508B -> 1556B UNI_CMD).
 * Verified against Android wlan_lib.c:4861-4946 + nic_uni_cmd_event.c:5913-5943. */
static inline uint32_t mt6639_build_uni_nvram_fragment(
    uint8_t *buf, size_t cap, uint8_t seq,
    const uint8_t *frag_data, uint32_t frag_len, bool patch_hdr, const uint8_t mac[6])
{
    if (!buf || !frag_data || frag_len == 0u || frag_len > MT6639_NVRAM_FRAG_MAX_BYTES) return 0u;
    uint8_t p[4u + 4u + MT6639_NVRAM_FRAG_MAX_BYTES];
    memset(p, 0, sizeof(p));
    mt6639_put_le16(p + 4u, MT6639_UNI_NVRAM_TAG_FRAGMENT);
    mt6639_put_le16(p + 6u, (uint16_t)(4u + MT6639_NVRAM_FRAG_MAX_BYTES)); /* 1504B */
    memcpy(p + 8u, frag_data, frag_len);
    if (patch_hdr && frag_len >= 12u) {
        if (mac) memcpy(p + 8u + 4u, mac, 6u);
        p[8u + 10u] = (uint8_t)'U';
        p[8u + 11u] = (uint8_t)'S';
    }
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_NVRAM_SETTINGS,
        MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY, /* Android fgNeedResp=false */
        seq, p, (uint32_t)sizeof(p));
}

/* UNI_CMD_ID_SET_DOMAIN_INFO (0x15): 8B UNI_CMD_DOMAIN_SET_INFO +
 * Tag 0x0002 UNI_CMD_DOMAIN_SET_INFO_DOMAIN_ACTIVE_CHANNEL_LIST (8B + total_ch*8B).
 * Country "US": enables 2.4 GHz (13 ch) + 5 GHz (9 non-DFS ch), and appends
 * 59x 6 GHz channels ONLY when hardware/FW reports fgIsHwSupport6G != 0. */
static inline uint32_t mt6639_build_uni_set_domain_info(
    uint8_t *buf, size_t cap, uint8_t seq, bool allow_6g)
{
    static const uint8_t k2GChs[13] = { 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u };
    static const uint8_t k5GChs[9]  = { 36u, 40u, 44u, 48u, 149u, 153u, 157u, 161u, 165u };
    const uint32_t n2 = (uint32_t)sizeof(k2GChs);
    const uint32_t n5 = (uint32_t)sizeof(k5GChs);
    const uint32_t n6 = allow_6g ? 59u : 0u;
    const uint32_t total_ch = n2 + n5 + n6;
    const uint32_t payload_len = 8u + 8u + total_ch * 8u;
    uint8_t p[8u + 8u + (13u + 9u + 59u) * 8u];
    memset(p, 0, payload_len);

    /* u4CountryCode: little-endian ASCII "US" ('U' | ('S' << 8)) per rlmDomainAlpha2ToU32 */
    mt6639_put_le32(p + 0u, (uint32_t)'U' | ((uint32_t)'S' << 8u));
    p[4] = 0u; /* uc2G4Bandwidth = CONFIG_BW_20_40M */
    p[5] = 0u; /* uc5GBandwidth  = CONFIG_BW_20_40M */
    p[6] = 0u; /* uc6GBandwidth  = CONFIG_BW_20_40M */

    uint8_t *t = p + 8u;
    mt6639_put_le16(t + 0u, MT6639_UNI_DOMAIN_TAG_ACTCHNL);
    mt6639_put_le16(t + 2u, (uint16_t)(8u + total_ch * 8u));
    t[4] = (uint8_t)n2;
    t[5] = (uint8_t)n5;
    t[6] = (uint8_t)n6;

    uint8_t *ch = t + 8u;
    for (uint32_t i = 0u; i < n2; ++i, ch += 8u) {
        mt6639_put_le16(ch + 0u, (uint16_t)k2GChs[i]);
    }
    for (uint32_t i = 0u; i < n5; ++i, ch += 8u) {
        mt6639_put_le16(ch + 0u, (uint16_t)k5GChs[i]);
    }
    for (uint32_t i = 0u; i < n6; ++i, ch += 8u) {
        mt6639_put_le16(ch + 0u, (uint16_t)(1u + i * 4u));
    }

    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_SET_DOMAIN_INFO,
        MT6639_UNI_CMD_OPT_SET_ACK,
        seq, p, payload_len);
}

static inline uint32_t mt6639_build_uni_scan_cancel(
    uint8_t *buf, size_t cap, uint8_t cmd_seq, uint8_t scan_seq)
{
    uint8_t p[12] = { scan_seq }; /* BSS 0; ucIsExtChannel = 0 */
    mt6639_put_le16(p + 4u, MT6639_UNI_SCAN_TAG_CANCEL);
    mt6639_put_le16(p + 6u, 8u);
    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_SCAN_REQ,
        MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY,
        cmd_seq, p, (uint32_t)sizeof(p));
}

/* Build UNI_CMD_SCAN_REQ; automatically appends the 9 non-DFS 5 GHz channels whenever
 * wifid asks for a 2.4 GHz-only channel list so 5 GHz networks never age out in UI!
 * 6 GHz channels are gated on allow_6g (from firmware TAG_CAP_6G_CAP). */
static inline uint32_t mt6639_build_uni_scan_req(
    uint8_t *buf, size_t cap, uint8_t cmd_seq, uint8_t scan_seq, uint8_t bss_idx,
    const uint8_t *ssid, uint8_t ssid_len,
    const uint32_t *freqs_mhz, uint32_t freq_count, bool allow_6g)
{
    static const uint8_t kDef2GChs[] = { 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u };
    static const uint8_t kDef5GChs[] = { 36u, 40u, 44u, 48u, 149u, 153u, 157u, 161u, 165u };
    static const uint8_t kDef6GPsc[] = { 5u, 21u, 37u, 53u, 69u, 85u, 101u, 117u, 133u, 149u, 165u, 181u, 197u, 213u, 229u };

    uint8_t ch_pairs[MT6639_STA_MAX_SCAN_CHANNELS][2];
    uint8_t nch = 0u;
    bool has_5g = false;
    bool has_6g = false;
    if (freqs_mhz && freq_count > 0u) {
        for (uint32_t i = 0u; i < freq_count && nch < MT6639_STA_MAX_SCAN_CHANNELS; ++i) {
            uint8_t b = 0u, c = 0u;
            if (mt6639_freq_mhz_to_chan(freqs_mhz[i], &b, &c)) {
                if (b == MT6639_BAND_6G && !allow_6g) continue;
                ch_pairs[nch][0] = b;
                ch_pairs[nch][1] = c;
                if (b == MT6639_BAND_5G) has_5g = true;
                if (b == MT6639_BAND_6G) has_6g = true;
                nch++;
            }
        }
        /* Keep 5 GHz APs refreshed even when iPadOS wifid issues 2.4 GHz-only incremental scans */
        if (nch > 0u && !has_5g && !has_6g && nch <= 14u) {
            for (uint32_t i = 0u; i < sizeof(kDef5GChs) && nch < MT6639_STA_MAX_SCAN_CHANNELS; ++i) {
                ch_pairs[nch][0] = MT6639_BAND_5G;
                ch_pairs[nch][1] = kDef5GChs[i];
                nch++;
            }
        }
    }
    if (nch == 0u) {
        for (uint32_t i = 0u; i < sizeof(kDef2GChs) && nch < MT6639_STA_MAX_SCAN_CHANNELS; ++i) {
            ch_pairs[nch][0] = MT6639_BAND_2G4;
            ch_pairs[nch][1] = kDef2GChs[i];
            nch++;
        }
        for (uint32_t i = 0u; i < sizeof(kDef5GChs) && nch < MT6639_STA_MAX_SCAN_CHANNELS; ++i) {
            ch_pairs[nch][0] = MT6639_BAND_5G;
            ch_pairs[nch][1] = kDef5GChs[i];
            nch++;
        }
        if (allow_6g) {
            for (uint32_t i = 0u; i < sizeof(kDef6GPsc) && nch < MT6639_STA_MAX_SCAN_CHANNELS; ++i) {
                ch_pairs[nch][0] = MT6639_BAND_6G;
                ch_pairs[nch][1] = kDef6GPsc[i];
                nch++;
            }
        }
    }

    uint8_t p[512];
    memset(p, 0, sizeof(p));
    uint32_t off = 0u;

    /* struct UNI_CMD_SCAN (4B fixed) */
    p[0] = scan_seq;
    p[1] = bss_idx;
    off += 4u;

    /* Tag 0x0001: struct UNI_CMD_SCAN_REQ (20B) */
    mt6639_put_le16(p + off + 0u, MT6639_UNI_SCAN_TAG_REQ);
    mt6639_put_le16(p + off + 2u, 20u);
    p[off + 4u] = MT6639_SCAN_TYPE_ACTIVE;
    p[off + 5u] = 2u;   /* ucNumProbeReq */
    p[off + 6u] = 0u;
    p[off + 7u] = 0u;
    mt6639_put_le16(p + off + 8u,  25u); /* u2ChannelMinDwellTime (ms) */
    mt6639_put_le16(p + off + 10u, 55u); /* u2ChannelDwellTime (ms) */
    off += 20u;

    /* Tag 0x000A: struct UNI_CMD_SCAN_SSID */
    if (ssid && ssid_len > 0u && ssid_len <= 32u) {
        const uint16_t tlen = 8u + 36u;
        mt6639_put_le16(p + off + 0u, MT6639_UNI_SCAN_TAG_SSID);
        mt6639_put_le16(p + off + 2u, tlen);
        p[off + 4u] = MT6639_SCAN_REQ_SSID_WILDCARD | MT6639_SCAN_REQ_SSID_SPECIFIED;
        p[off + 5u] = 1u;
        mt6639_put_le32(p + off + 8u, (uint32_t)ssid_len);
        memcpy(p + off + 12u, ssid, ssid_len);
        off += tlen;
    }

    /* Tag 0x000C: struct UNI_CMD_SCAN_CHANNEL_INFO */
    const uint16_t ch_bytes_aligned = (uint16_t)(((uint32_t)nch * 2u + 3u) & ~3u);
    const uint16_t ch_tlen = (uint16_t)(8u + ch_bytes_aligned);
    if (off + ch_tlen > sizeof(p)) return 0u;
    mt6639_put_le16(p + off + 0u, MT6639_UNI_SCAN_TAG_CHANNEL);
    mt6639_put_le16(p + off + 2u, ch_tlen);
    p[off + 4u] = MT6639_SCAN_CHANNEL_SPECIFIED;
    p[off + 5u] = nch;
    for (uint8_t i = 0u; i < nch; ++i) {
        p[off + 8u + (uint32_t)i * 2u + 0u] = ch_pairs[i][0];
        p[off + 8u + (uint32_t)i * 2u + 1u] = ch_pairs[i][1];
    }
    off += ch_tlen;

    return mt6639_build_uni_cmd(
        buf, cap, MT6639_UNI_CMD_ID_SCAN_REQ,
        MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY,
        cmd_seq, p, off);
}

/* =========================================================================
 * 5. Connac3x TXD v3 & 802.11 Management Frame Builders
 * ========================================================================= */
/* Compose 32B Connac3x TXD v3 for 802.11 Mgmt frame transmitted on TX15.
 * Verified against gen4m MT6639 (Kbuild.eap_6639 + configs/MT6639/defconfig + Kbuild.main:592):
 *   - CFG_CONNAC3X_DS_VER=3000, CFG_SUPPORT_FORCE_ALTX=1, CFG_WIFI_TX_FIXED_RATE_NO_VTA=1
 *   - Auth/Assoc set FORCE_TX | MGNT_2_CMD_QUE -> Q_IDX = MCU_Q0(0) | ALTX(16) = 16
 *   - nicTxSetPktLowestFixedRate -> FIXED_RATE=1, OFDM_6M(1) for 5G / CCK_1M(0) for 2.4G, FR_BW=0x8, VTA=0 */
static inline void mt6639_compose_txd_v3_mgmt(
    uint8_t txd[32], uint32_t mgmt_len, uint8_t subtype, uint16_t seq_num,
    uint8_t wlan_idx, uint8_t hw_band, uint8_t band, uint8_t own_mac_idx, uint8_t pid)
{
    memset(txd, 0, 32u);
    const bool is_join_mgmt = (subtype == 11u || subtype == 0u || subtype == 2u);
    const uint32_t q_idx = is_join_mgmt ? MT6639_TXD_Q_MCU_CMD_ALTX : MT6639_TXD_Q_MCU_ALTX;
    /* Match Android O81A Auth/Assoc fixed rate: RateIdx=8 (OFDM_6M_SPE) on 5/6 GHz,
     * RateIdx=7 (CCK_1M_SPE) on 2.4 GHz (android-radio-restart-wlan.log:1084, 1105). */
    uint32_t fixed_rate_idx = MT6639_TXD_FIXED_RATE_OFDM_6M_SPE;
    if (band == MT6639_BAND_2G4) fixed_rate_idx = MT6639_TXD_FIXED_RATE_CCK_1M_SPE;
    const uint32_t tx_bytes = 32u + mgmt_len;
    const uint32_t et_off_words = (MT6639_TXD_PSE_HEADER_LEN + 24u) >> 1u; /* 20 */
    const uint32_t dw0 = (tx_bytes & 0xFFFFu)
                       | ((et_off_words & 0x7Fu) << 16u)
                       | ((MT6639_TXD_PKT_FMT_CMD & 0x3u) << 23u)
                       | ((q_idx & 0x7Fu) << 25u);
    const uint32_t dw1 = ((uint32_t)wlan_idx & 0xFFFu)
                       | (((uint32_t)hw_band & 0x3u) << 12u)
                       | ((MT6639_TXD_HDR_FMT_80211_NORMAL & 0x3u) << 14u)
                       | ((12u & 0x1Fu) << 16u) /* 24B 802.11 header >> 1 */
                       | (0u << 21u)            /* TYPE_NORMAL_MANAGEMENT */
                       | (((uint32_t)own_mac_idx & 0x3Fu) << 25u)
                       | (1u << 31u);           /* FIXED_RATE (MANUAL_DESC) */
    /* Leave RTS selection to LMAC after O81A exhausted retries with forced RTS. */
    const uint32_t dw2 = ((uint32_t)subtype & 0xFu)
                       | (0u << 4u)             /* TYPE = MGMT */
                       | (16u << 16u);          /* REMAINING_MAX_TX_TIME (~1s) */
    /* nicTxSetMngPacket supplies a software sequence number for an MMPDU. */
    const uint32_t dw3 = (15u << 11u)          /* REMAINING_TX_COUNT = 15 */
                       | (((uint32_t)seq_num & 0xFFFu) << 16u)
                       | (1u << 31u);          /* SN_IS_VALID */
    const uint32_t dw6 = (1u << 2u)             /* DA_SOURCE_SELECTION */
                       | (1u << 3u)             /* DIS_MAT */
                       | (1u << 4u)             /* MSDU_COUNT = 1 (DS_VER 3000) */
                       | ((fixed_rate_idx & 0x3Fu) << 16u)
                       | ((MT6639_TXD_FR_BW_20M & 0xFu) << 22u);
                       /* VALID_TXD_ARRIVAL_TIME (BIT28) MUST be 0 per CFG_WIFI_TX_FIXED_RATE_NO_VTA=1 */
    const uint32_t dw7 = 0u;                    /* TXD_LEN_1_PAGE = 0 */

    mt6639_put_le32(txd + 0u,  dw0);
    mt6639_put_le32(txd + 4u,  dw1);
    mt6639_put_le32(txd + 8u,  dw2);
    mt6639_put_le32(txd + 12u, dw3);
    /* Request TX status through MCU (UNI_EVENT_ID_STATUS_TO_HOST 0x2D). */
    mt6639_put_le32(txd + 20u, (1u << 9u) | pid);
    mt6639_put_le32(txd + 24u, dw6);
    mt6639_put_le32(txd + 28u, dw7);
}

/* Match Android nic_tx.c:3293-3326: disable A-MPDU aggregation on EAPOL, ARP, and DHCP frames. */
static inline bool mt6639_eth_should_disable_ba(const uint8_t *eth, uint32_t eth_len)
{
    if (!eth || eth_len < 14u) return false;
    const uint16_t et = (uint16_t)(((uint16_t)eth[12] << 8u) | (uint16_t)eth[13]);
    if (et == 0x888Eu || et == 0x0806u) return true;
    if (et == 0x0800u && eth_len >= 42u) {
        const uint8_t ver = eth[14] >> 4u;
        const uint32_t ihl = (uint32_t)(eth[14] & 0x0Fu) * 4u;
        if (ver == 4u && ihl >= 20u && eth[23] == 17u && 14u + ihl + 8u <= eth_len) {
            const uint8_t *udp = eth + 14u + ihl;
            const uint16_t sp = (uint16_t)(((uint16_t)udp[0] << 8u) | (uint16_t)udp[1]);
            const uint16_t dp = (uint16_t)(((uint16_t)udp[2] << 8u) | (uint16_t)udp[3]);
            if ((sp == 67u || sp == 68u) && (dp == 67u || dp == 68u)) return true;
        }
    }
    return false;
}

/* Compose 32B Connac3x TXD v3 for Ethernet-II Data frame transmitted on TX0 cut-through.
 * Match Android nic_tx.c:3293-3366 + nic_txd_v3.c:698-718 + O81A log ("TX[DHCP] Rate mode[1], RateIdx=8"):
 * critical control frames (EAPOL/DHCP/ARP) use FIXED_RATE=1, OFDM_6M_SPE(8) on 5/6G / CCK_1M_SPE(7) on 2.4G,
 * FR_BW=0x8, BA_DISABLE=1, and VTA=0 (CFG_WIFI_TX_FIXED_RATE_NO_VTA=1). */
static inline void mt6639_compose_txd_v3_eth_band(
    uint8_t txd[32], uint32_t eth_len, uint8_t wlan_idx, uint8_t hw_band,
    uint8_t band, uint8_t own_mac_idx, bool is_qos, bool protect, bool critical_ctrl)
{
    memset(txd, 0, 32u);
    const uint32_t tx_bytes = 32u + eth_len;
    const uint32_t et_off_words = ((14u - 2u) + MT6639_TXD_PSE_HEADER_LEN) >> 1u; /* 14 */
    const uint32_t fixed_rate_idx = (band == MT6639_BAND_2G4)
        ? MT6639_TXD_FIXED_RATE_CCK_1M_SPE
        : MT6639_TXD_FIXED_RATE_OFDM_6M_SPE;
    const uint32_t dw0 = (tx_bytes & 0xFFFFu)
                       | ((et_off_words & 0x7Fu) << 16u)
                       | ((MT6639_TXD_PKT_FMT_TXD & 0x3u) << 23u)
                       | ((MT6639_TXD_Q_AC0 & 0x7Fu) << 25u);
    const uint32_t dw1 = ((uint32_t)wlan_idx & 0xFFFu)
                       | (((uint32_t)hw_band & 0x3u) << 12u)
                       | ((MT6639_TXD_HDR_FMT_NON_80211 & 0x3u) << 14u)
                       | (1u << 20u)            /* NON_802_11_ETHERNET_II */
                       | (0u << 21u)            /* TID = 0 (BE) */
                       | (((uint32_t)own_mac_idx & 0x3Fu) << 25u)
                       | (critical_ctrl ? (1u << 31u) : 0u); /* FIXED_RATE for EAPOL/DHCP/ARP */
    const uint32_t dw2 = ((is_qos ? 8u : 0u) & 0xFu)
                       | (2u << 4u)             /* TYPE = DATA */
                       | (64u << 16u);          /* REMAINING_MAX_TX_TIME */
    const uint32_t dw3 = (protect ? (1u << 1u) : 0u) /* PROTECTED_FRAME */
                       | (15u << 11u)                /* REMAINING_TX_COUNT = 15 */
                       | (critical_ctrl ? MT6639_TXD_DW3_BA_DISABLE : 0u);
    const uint32_t dw6 = (1u << 2u)             /* DA_SOURCE_SELECTION */
                       | (1u << 4u)             /* MSDU_COUNT = 1 (DS_VER 3000) */
                       | (critical_ctrl
                          ? (((fixed_rate_idx & 0x3Fu) << 16u) | ((MT6639_TXD_FR_BW_20M & 0xFu) << 22u))
                          : (1u << 28u));       /* VTA=0 when FIXED_RATE=1, VTA=1 for normal data */
    const uint32_t dw7 = 0u;                    /* TXD_LEN_1_PAGE = 0 */

    mt6639_put_le32(txd + 0u,  dw0);
    mt6639_put_le32(txd + 4u,  dw1);
    mt6639_put_le32(txd + 8u,  dw2);
    mt6639_put_le32(txd + 12u, dw3);
    mt6639_put_le32(txd + 24u, dw6);
    mt6639_put_le32(txd + 28u, dw7);
}

static inline void mt6639_compose_txd_v3_eth_ex(
    uint8_t txd[32], uint32_t eth_len, uint8_t wlan_idx, uint8_t hw_band,
    uint8_t own_mac_idx, bool is_qos, bool protect, bool disable_ba)
{
    const uint8_t band = (hw_band == 0u) ? MT6639_BAND_2G4 : MT6639_BAND_5G;
    mt6639_compose_txd_v3_eth_band(txd, eth_len, wlan_idx, hw_band, band, own_mac_idx, is_qos, protect, disable_ba);
}

static inline void mt6639_compose_txd_v3_eth(
    uint8_t txd[32], uint32_t eth_len, uint8_t wlan_idx, uint8_t hw_band,
    uint8_t own_mac_idx, bool is_qos, bool protect)
{
    mt6639_compose_txd_v3_eth_ex(txd, eth_len, wlan_idx, hw_band, own_mac_idx, is_qos, protect, false);
}

static inline uint32_t mt6639_build_80211_auth_req(
    uint8_t *out, size_t cap, const uint8_t bssid[6], const uint8_t own_mac[6], uint16_t seq)
{
    if (!out || cap < 30u || !bssid || !own_mac) return 0u;
    memset(out, 0, 30u);
    mt6639_put_le16(out + 0u, 0x00B0u); /* Type=Mgmt(0), Subtype=Auth(11) */
    memcpy(out + 4u,  bssid,   6u);     /* Addr1 = DA */
    memcpy(out + 10u, own_mac, 6u);     /* Addr2 = SA */
    memcpy(out + 16u, bssid,   6u);     /* Addr3 = BSSID */
    mt6639_put_le16(out + 22u, (uint16_t)((seq & 0x0FFFu) << 4u));
    mt6639_put_le16(out + 24u, 0u);     /* Auth Algorithm = Open System */
    mt6639_put_le16(out + 26u, 1u);     /* Auth Transaction Seq = 1 */
    mt6639_put_le16(out + 28u, 0u);     /* Status = 0 */
    return 30u;
}

/* 802.11 SAE Commit (Algorithm=3, Seq=1, Status=126 for H2E / 0 for H&P, Group=19 P-256) */
static inline uint32_t mt6639_build_80211_sae_commit(
    uint8_t *out, size_t cap, const uint8_t bssid[6], const uint8_t own_mac[6], uint16_t seq,
    bool use_h2e, const uint8_t scalar_be[32], const uint8_t elem_be[64],
    const uint8_t *token, uint8_t token_len, bool token_is_ie)
{
    const uint32_t total = 30u + 2u + 32u + 64u + (uint32_t)token_len;
    if (!out || cap < total || !bssid || !own_mac || !scalar_be || !elem_be) return 0u;
    memset(out, 0, 30u);
    mt6639_put_le16(out + 0u, 0x00B0u); /* Type=Mgmt(0), Subtype=Auth(11) */
    memcpy(out + 4u,  bssid,   6u);
    memcpy(out + 10u, own_mac, 6u);
    memcpy(out + 16u, bssid,   6u);
    mt6639_put_le16(out + 22u, (uint16_t)((seq & 0x0FFFu) << 4u));
    mt6639_put_le16(out + 24u, 3u);                     /* Auth Algorithm = SAE (3) */
    mt6639_put_le16(out + 26u, 1u);                     /* Seq = 1 (Commit) */
    mt6639_put_le16(out + 28u, use_h2e ? 126u : 0u);    /* Status = SAE_HASH_TO_ELEMENT(126) or 0 */
    uint32_t off = 30u;
    mt6639_put_le16(out + off, 19u);                    /* Finite Cyclic Group = 19 (NIST P-256) */
    off += 2u;
    if (token && token_len > 0u && !token_is_ie) {
        memcpy(out + off, token, token_len);
        off += token_len;
    }
    memcpy(out + off, scalar_be, 32u); off += 32u;
    memcpy(out + off, elem_be,   64u); off += 64u;
    if (token && token_len > 0u && token_is_ie) {
        memcpy(out + off, token, token_len);
        off += token_len;
    }
    return off;
}

/* 802.11 SAE Confirm (Algorithm=3, Seq=2, Status=0, send_confirm LE16, confirm[32]) */
static inline uint32_t mt6639_build_80211_sae_confirm(
    uint8_t *out, size_t cap, const uint8_t bssid[6], const uint8_t own_mac[6], uint16_t seq,
    uint16_t send_confirm, const uint8_t confirm[32])
{
    if (!out || cap < 64u || !bssid || !own_mac || !confirm) return 0u;
    memset(out, 0, 32u);
    mt6639_put_le16(out + 0u, 0x00B0u);
    memcpy(out + 4u,  bssid,   6u);
    memcpy(out + 10u, own_mac, 6u);
    memcpy(out + 16u, bssid,   6u);
    mt6639_put_le16(out + 22u, (uint16_t)((seq & 0x0FFFu) << 4u));
    mt6639_put_le16(out + 24u, 3u);           /* SAE */
    mt6639_put_le16(out + 26u, 2u);           /* Seq = 2 (Confirm) */
    mt6639_put_le16(out + 28u, 0u);           /* Status = 0 */
    mt6639_put_le16(out + 30u, send_confirm); /* Send-Confirm */
    memcpy(out + 32u, confirm, 32u);
    return 64u;
}

static inline uint32_t mt6639_build_80211_deauth(
    uint8_t *out, size_t cap, const uint8_t bssid[6], const uint8_t own_mac[6],
    uint16_t seq, uint16_t reason)
{
    if (!out || cap < 26u || !bssid || !own_mac) return 0u;
    memset(out, 0, 26u);
    mt6639_put_le16(out + 0u, 0x00C0u); /* Type=Mgmt(0), Subtype=Deauth(12) */
    memcpy(out + 4u,  bssid,   6u);
    memcpy(out + 10u, own_mac, 6u);
    memcpy(out + 16u, bssid,   6u);
    mt6639_put_le16(out + 22u, (uint16_t)((seq & 0x0FFFu) << 4u));
    mt6639_put_le16(out + 24u, reason);
    return 26u;
}

/* Build WPA2-PSK CCMP RSN IE (22B: tag=48, len=20) matching AP's group cipher */
static inline uint8_t mt6639_build_wpa2_rsn_ie(uint8_t out[22], uint8_t group_cipher)
{
    uint8_t gc = (group_cipher == MT6639_CIPHER_TKIP) ? 2u : 4u; /* TKIP=2 or CCMP=4 */
    out[0] = 48u; /* EID = RSN */
    out[1] = 20u; /* Length */
    out[2] = 0x01u; out[3] = 0x00u; /* Version = 1 */
    out[4] = 0x00u; out[5] = 0x0Fu; out[6] = 0xACu; out[7] = gc;   /* Group Cipher */
    out[8] = 0x01u; out[9] = 0x00u; /* Pairwise Cipher Count = 1 */
    out[10] = 0x00u; out[11] = 0x0Fu; out[12] = 0xACu; out[13] = 0x04u; /* CCMP-128 */
    out[14] = 0x01u; out[15] = 0x00u; /* AKM Count = 1 */
    out[16] = 0x00u; out[17] = 0x0Fu; out[18] = 0xACu; out[19] = 0x02u; /* WPA2-PSK */
    out[20] = 0x00u; out[21] = 0x00u; /* RSN Capabilities (MFPR=0, MFPC=0) */
    return 22u;
}

/* Build WPA3-SAE RSN IE (28B: AKM 00-0F-AC:08, MFPR|MFPC=0x00C0, BIP-CMAC-128)
 * plus optional 3B RSNX IE (Tag 244, len=1, 0x20 = H2E) -> 28B or 31B total.
 * Keeping RSN + RSNX contiguous ensures AssocReq and EAPOL M2 carry identical IEs. */
static inline uint8_t mt6639_build_wpa3_sae_rsn_ie(uint8_t out[48], uint8_t group_cipher, bool use_h2e)
{
    uint8_t gc = (group_cipher == MT6639_CIPHER_TKIP) ? 2u : 4u;
    uint8_t off = 0u;
    out[off++] = 48u; out[off++] = 26u; /* EID=RSN(48), len=26 */
    out[off++] = 0x01u; out[off++] = 0x00u; /* Version=1 */
    out[off++] = 0x00u; out[off++] = 0x0Fu; out[off++] = 0xACu; out[off++] = gc;
    out[off++] = 0x01u; out[off++] = 0x00u; /* Pairwise count=1 */
    out[off++] = 0x00u; out[off++] = 0x0Fu; out[off++] = 0xACu; out[off++] = 0x04u; /* CCMP-128 */
    out[off++] = 0x01u; out[off++] = 0x00u; /* AKM count=1 */
    out[off++] = 0x00u; out[off++] = 0x0Fu; out[off++] = 0xACu; out[off++] = 0x08u; /* SAE */
    out[off++] = 0xC0u; out[off++] = 0x00u; /* RSN Cap: MFPR(bit6) | MFPC(bit7) */
    out[off++] = 0x00u; out[off++] = 0x00u; /* PMKID count=0 */
    out[off++] = 0x00u; out[off++] = 0x0Fu; out[off++] = 0xACu; out[off++] = 0x06u; /* BIP-CMAC-128 */
    if (use_h2e) {
        out[off++] = 244u; out[off++] = 1u; out[off++] = 0x20u; /* RSNXE: SAE H2E (bit 5) */
    }
    return off;
}

static inline uint32_t mt6639_build_80211_assoc_req_v7(
    uint8_t *out, size_t cap, const uint8_t bssid[6], const uint8_t own_mac[6],
    uint16_t seq, const uint8_t *ssid, uint8_t ssid_len,
    uint8_t band, bool is_rsn, bool has_ht, bool has_vht, bool has_he, bool has_eht,
    bool allow_40m, bool allow_80m, bool allow_160m, bool has_wmm,
    const uint8_t *rsn_ie, uint8_t rsn_ie_len)
{
    if (!out || cap < 360u || !bssid || !own_mac || ssid_len > 32u) return 0u;
    uint32_t off = 0u;
    memset(out, 0, 28u);
    mt6639_put_le16(out + 0u, 0x0000u); /* Type=Mgmt(0), Subtype=AssocReq(0) */
    memcpy(out + 4u,  bssid,   6u);
    memcpy(out + 10u, own_mac, 6u);
    memcpy(out + 16u, bssid,   6u);
    mt6639_put_le16(out + 22u, (uint16_t)((seq & 0x0FFFu) << 4u));
    uint16_t cap_info = 0x0001u | 0x0020u | 0x0400u; /* ESS | ShortPreamble | ShortSlot */
    if (is_rsn) cap_info |= 0x0010u; /* Privacy */
    mt6639_put_le16(out + 24u, cap_info);
    mt6639_put_le16(out + 26u, 10u); /* Listen Interval */
    off = 28u;

    /* SSID IE (Tag 0) */
    out[off++] = 0u;
    out[off++] = ssid_len;
    if (ssid && ssid_len > 0u) {
        memcpy(out + off, ssid, ssid_len);
        off += ssid_len;
    }

    /* Supported Rates (Tag 1) + Extended Rates (Tag 50 for 2.4 GHz) */
    if (band != MT6639_BAND_2G4) {
        static const uint8_t kRates5G[8] = { 0x8Cu, 0x12u, 0x98u, 0x24u, 0xB0u, 0x48u, 0x60u, 0x6Cu };
        out[off++] = 1u;
        out[off++] = 8u;
        memcpy(out + off, kRates5G, 8u);
        off += 8u;
        /* Power Capability (Tag 33) + Supported Channels (Tag 36: non-DFS 5 GHz bands) */
        out[off++] = 33u; out[off++] = 2u; out[off++] = 0u; out[off++] = 20u;
        out[off++] = 36u; out[off++] = 4u;
        out[off++] = 36u; out[off++] = 4u;  /* 36, 40, 44, 48 */
        out[off++] = 149u; out[off++] = 5u; /* 149, 153, 157, 161, 165 */
    } else {
        static const uint8_t kRates2G[8] = { 0x82u, 0x84u, 0x8Bu, 0x96u, 0x0Cu, 0x12u, 0x18u, 0x24u };
        static const uint8_t kExt2G[4]   = { 0x30u, 0x48u, 0x60u, 0x6Cu };
        out[off++] = 1u;
        out[off++] = 8u;
        memcpy(out + off, kRates2G, 8u);
        off += 8u;
        out[off++] = 50u;
        out[off++] = 4u;
        memcpy(out + off, kExt2G, 4u);
        off += 4u;
    }

    /* Split contiguous RSN (Tag 48) + optional RSNX (Tag 244) so AssocReq follows strict
     * IEEE 802.11-2020 §9.3.3.6 ascending Element ID order (Tag 48 after HT Cap 45,
     * Tag 244 after WMM 221 and before Extension Elements 255). */
    const uint8_t *rsn_part = NULL;
    uint8_t rsn_part_len = 0u;
    const uint8_t *rsnx_part = NULL;
    uint8_t rsnx_part_len = 0u;
    if (is_rsn && rsn_ie && rsn_ie_len >= 20u) {
        if (rsn_ie[0] == 48u && (uint32_t)(2u + rsn_ie[1]) <= rsn_ie_len) {
            rsn_part = rsn_ie;
            rsn_part_len = (uint8_t)(2u + rsn_ie[1]);
            uint8_t rem = (uint8_t)(rsn_ie_len - rsn_part_len);
            if (rem >= 3u && rsn_ie[rsn_part_len] == 244u &&
                (uint8_t)(2u + rsn_ie[rsn_part_len + 1u]) <= rem) {
                rsnx_part = rsn_ie + rsn_part_len;
                rsnx_part_len = (uint8_t)(2u + rsn_ie[rsn_part_len + 1u]);
            }
        } else {
            rsn_part = rsn_ie;
            rsn_part_len = rsn_ie_len;
        }
    }

    /* HT Capabilities IE (Tag 45, 26B: 2x2 MCS 0..15, 40MHz when granted, Max A-MSDU 3839B) */
    if (has_ht && (off + 28u) <= cap) {
        out[off++] = 45u;
        out[off++] = 26u;
        uint8_t ht[26];
        memset(ht, 0, sizeof(ht));
        const uint16_t ht_cap = allow_40m ? 0x01EFu : 0x01ADu; /* LDPC | (40M) | SMPS-Dis | SGI20 | (SGI40) | TxSTBC | RxSTBC-1 */
        mt6639_put_le16(ht + 0u, ht_cap);
        ht[2] = 0x1Bu; /* A-MPDU param: max 64KB, 8us */
        ht[3] = 0xFFu; /* MCS 0..7 */
        ht[4] = 0xFFu; /* MCS 8..15 (2x2 MIMO) */
        memcpy(out + off, ht, 26u);
        off += 26u;
    }

    /* RSN IE (Tag 48) for WPA2-PSK or WPA3-SAE */
    if (rsn_part && rsn_part_len >= 20u && (off + rsn_part_len) <= cap) {
        memcpy(out + off, rsn_part, rsn_part_len);
        off += rsn_part_len;
    }

    /* Extended Capabilities IE (Tag 127, 8B: Operating Mode Notification bit 62) */
    if ((has_ht || has_vht || has_he || has_eht) && (off + 10u) <= cap) {
        static const uint8_t kExtCap[10] = { 127u, 8u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0x40u };
        memcpy(out + off, kExtCap, 10u);
        off += 10u;
    }

    /* VHT Capabilities IE (Tag 191, 12B: 5 GHz <=80/160MHz 2x2 MCS 0..9, Max MPDU 3895B) */
    if (has_vht && band != MT6639_BAND_2G4 && (off + 14u) <= cap) {
        out[off++] = 191u;
        out[off++] = 12u;
        uint8_t vht[12];
        memset(vht, 0, sizeof(vht));
        /* MaxMPDU=3895B(0) | (160M: Width=1<<2 | SGI160=1<<6) | RxLDPC(0x10) | SGI80(0x20) | TxSTBC(0x80) | RxSTBC1(0x100) | MaxAMPDUExp=7 */
        uint32_t vcap = 0x038001B0u;
        if (allow_160m) vcap |= ((1u << 2u) | (1u << 6u));
        mt6639_put_le32(vht + 0u, vcap);
        mt6639_put_le16(vht + 4u, 0xFFFAu); /* Rx VHT MCS: 2x2 MCS 0..9 */
        mt6639_put_le16(vht + 8u, 0xFFFAu); /* Tx VHT MCS: 2x2 MCS 0..9 */
        memcpy(out + off, vht, 12u);
        off += 12u;
    }

    /* WMM Information Element (Tag 221, OUI 00-50-F2:02:00:01) */
    if (has_wmm && (off + 9u) <= cap) {
        static const uint8_t kWmmInfo[9] = { 221u, 7u, 0x00u, 0x50u, 0xF2u, 0x02u, 0x00u, 0x01u, 0x00u };
        memcpy(out + off, kWmmInfo, 9u);
        off += 9u;
    }

    /* RSNX IE (Tag 244, SAE H2E) in standard ascending position before Tag 255 */
    if (rsnx_part && rsnx_part_len >= 3u && (off + rsnx_part_len) <= cap) {
        memcpy(out + off, rsnx_part, rsnx_part_len);
        off += rsnx_part_len;
    }

    /* HE Capabilities IE (Tag 255, ExtID 35: 22B <=80M or 26B with 160M 2x2 MCS 0..11) */
    uint8_t he_ch_width = 0u;
    if (has_he) {
        const bool he_160 = allow_160m && band != MT6639_BAND_2G4;
        const uint8_t he_len = he_160 ? 26u : 22u;
        if ((off + 2u + he_len) <= cap) {
            out[off++] = 255u;
            out[off++] = he_len;
            uint8_t he[26];
            memset(he, 0, sizeof(he));
            he[0] = 35u;   /* ExtID = HE Capabilities */
            he[1] = 0x01u; /* HE MAC Cap byte 0: HTC-HE support */
            if (band == MT6639_BAND_2G4 && allow_40m) {
                he[7] |= 0x02u; /* PHY0 bit1: 40M 2.4G */
            } else if (band != MT6639_BAND_2G4 && (allow_40m || allow_80m || allow_160m)) {
                he[7] |= 0x04u; /* PHY0 bit2: 40/80M 5G */
                if (he_160) he[7] |= 0x08u; /* PHY0 bit3: 160M 5G */
            }
            he_ch_width = he[7];
            he[8] = 0x60u; /* PHY1: LDPC_CODING_IN_PAYLOAD | 1X_HE_LTF */
            he[9] = 0x0Eu; /* PHY2: NDP_4X_HE_LTF | STBC_TX/RX_<=80M */
            he[14] = 0x04u; /* PHY7: SU_MU_4X_HE_LTF */
            mt6639_put_le16(he + 18u, 0xFFFAu); /* Rx HE-MCS <=80M: 2x2 MCS 0..11 */
            mt6639_put_le16(he + 20u, 0xFFFAu); /* Tx HE-MCS <=80M: 2x2 MCS 0..11 */
            if (he_160) {
                mt6639_put_le16(he + 22u, 0xFFFAu); /* Rx HE-MCS 160M: 2x2 MCS 0..11 */
                mt6639_put_le16(he + 24u, 0xFFFAu); /* Tx HE-MCS 160M: 2x2 MCS 0..11 */
            }
            memcpy(out + off, he, he_len);
            off += he_len;
        }
    }

    /* EHT Capabilities IE (Tag 255, ExtID 108, IEEE 802.11be §9.4.2.313.4):
     * - 20 MHz-only non-AP STA (he_ch_width == 0): 1+2+9 + 4B 20M-only MCS = 16B
     * - Wideband STA (40/80/160 MHz): 1+2+9 + 3B <=80M MCS + [3B 160M MCS] = 15B or 18B */
    if (has_eht && has_he) {
        const bool eht_20_only = (he_ch_width == 0u);
        const bool eht_160 = !eht_20_only && allow_160m && band != MT6639_BAND_2G4;
        const uint8_t eht_len = eht_20_only ? 16u : (eht_160 ? 18u : 15u);
        if ((off + 2u + eht_len) <= cap) {
            out[off++] = 255u;
            out[off++] = eht_len;
            uint8_t eht[18];
            memset(eht, 0, sizeof(eht));
            eht[0] = 108u;  /* ExtID = EHT Capabilities */
            eht[1] = 0x02u; /* EHT MAC Cap[0]: OM_CTRL(BIT1), MaxMPDU=3K(0) */
            eht[2] = 0x00u;
            /* EHT PHY Cap[0..3]: 242_TONE_RU_WT_20M(BIT2) | NDP_4X_EHT_LTF_3DOT2US_GI(BIT3) */
            mt6639_put_le32(eht + 3u, 0x0000000Cu);
            /* EHT PHY Cap[4..7]: 4X_LTF_DOT8US_GI(BIT3) | TX/RX_1024_4096QAM_LE_242(BIT9|BIT10) */
            mt6639_put_le32(eht + 7u, 0x00000608u);
            eht[11] = 0x00u; /* EHT PHY Cap[8] */
            if (eht_20_only) {
                /* 20 MHz-Only Non-AP STA: 4B MCS map (0-7, 8-9, 10-11, 12-13) = 2x2 */
                eht[12] = 0x22u; eht[13] = 0x22u; eht[14] = 0x22u; eht[15] = 0x22u;
            } else {
                /* Supported EHT-MCS <=80M: 2x2 Rx & Tx for MCS 0-9, 10-11, 12-13 (4096-QAM) */
                eht[12] = 0x22u; eht[13] = 0x22u; eht[14] = 0x22u;
                if (eht_160) {
                    eht[15] = 0x22u; eht[16] = 0x22u; eht[17] = 0x22u;
                }
            }
            memcpy(out + off, eht, eht_len);
            off += eht_len;
        }
    }

    return off;
}

static inline uint32_t mt6639_build_80211_assoc_req_ex(
    uint8_t *out, size_t cap, const uint8_t bssid[6], const uint8_t own_mac[6],
    uint16_t seq, const uint8_t *ssid, uint8_t ssid_len,
    uint8_t band, bool is_wpa2, bool has_ht, bool has_vht, bool has_he,
    bool allow_40m, bool allow_80m, bool has_wmm,
    const uint8_t *rsn_ie, uint8_t rsn_ie_len)
{
    return mt6639_build_80211_assoc_req_v7(
        out, cap, bssid, own_mac, seq, ssid, ssid_len, band, is_wpa2,
        has_ht, has_vht, has_he, false, allow_40m, allow_80m, false, has_wmm, rsn_ie, rsn_ie_len);
}

static inline uint32_t mt6639_build_80211_assoc_req(
    uint8_t *out, size_t cap, const uint8_t bssid[6], const uint8_t own_mac[6],
    uint16_t seq, const uint8_t *ssid, uint8_t ssid_len,
    uint8_t band, bool is_wpa2, bool has_ht, bool has_wmm,
    const uint8_t *rsn_ie, uint8_t rsn_ie_len)
{
    return mt6639_build_80211_assoc_req_ex(
        out, cap, bssid, own_mac, seq, ssid, ssid_len, band, is_wpa2,
        has_ht, false, false, false, false, has_wmm, rsn_ie, rsn_ie_len);
}

/* =========================================================================
 * 6. Connac3x RXD v3 & 802.11 Beacon / Auth / Assoc / Data / EAPOL Parser
 * ========================================================================= */
static inline int8_t mt6639_rcpi_to_dbm(uint32_t rcpi_word)
{
    uint8_t best = 0u;
    for (uint32_t i = 0u; i < 4u; ++i) {
        uint8_t v = (uint8_t)((rcpi_word >> (i * 8u)) & 0xFFu);
        if (v > 0u && v < 255u && v > best) best = v;
    }
    if (best == 0u) return -70;
    int dbm = (int)(best / 2u) - 110;
    if (dbm < -100) dbm = -100;
    if (dbm > -15)  dbm = -15;
    return (int8_t)dbm;
}

static inline bool mt6639_bss_is_protected(const Mt6639StaState *sta, const Mt6639BssEntry *e)
{
    if (!sta || !e || sta->conn_state == MT6639_CONN_IDLE) return false;
    if (!mt6639_mac_is_zero(sta->conn_bssid) &&
        memcmp(e->bssid, sta->conn_bssid, 6u) == 0) return true;
    if (sta->conn_has_target_bssid &&
        memcmp(e->bssid, sta->conn_target_bssid, 6u) == 0) return true;
    if (sta->conn_target_ssid_len > 0u && e->ssid_len == sta->conn_target_ssid_len &&
        memcmp(e->ssid, sta->conn_target_ssid, e->ssid_len) == 0) return true;
    return false;
}

static inline void mt6639_sta_upsert_bss(
    Mt6639StaState *sta, const uint8_t bssid[6],
    const uint8_t *ssid, uint8_t ssid_len,
    uint8_t band, uint8_t ch, int8_t signal_dbm,
    uint8_t sec_flags, uint8_t group_cipher,
    bool has_ht, bool has_vht, bool has_he, bool has_eht, bool has_wmm,
    uint16_t caps, uint16_t beacon_int,
    const uint8_t *ies, uint16_t ie_len, uint64_t now_ms, bool direct_probe)
{
    if (!sta || !bssid) return;
    if ((bssid[0] & 1u) != 0u || mt6639_mac_is_zero(bssid)) return;

    uint32_t slot = MT6639_STA_MAX_BSS;
    for (uint32_t i = 0u; i < sta->bss_count && i < MT6639_STA_MAX_BSS; ++i) {
        if (sta->bss[i].valid && memcmp(sta->bss[i].bssid, bssid, 6u) == 0) {
            slot = i;
            break;
        }
    }
    if (slot == MT6639_STA_MAX_BSS) {
        if (sta->bss_count < MT6639_STA_MAX_BSS) {
            slot = sta->bss_count++;
        } else {
            const bool incoming_target =
                (sta->conn_state != MT6639_CONN_IDLE) &&
                ((sta->conn_has_target_bssid && memcmp(bssid, sta->conn_target_bssid, 6u) == 0) ||
                 (sta->conn_target_ssid_len > 0u && ssid && ssid_len == sta->conn_target_ssid_len &&
                  memcmp(ssid, sta->conn_target_ssid, ssid_len) == 0));
            /* Prefer evicting stale (>30s) unprotected entries (oldest first), otherwise
             * evict the weakest-RSSI unprotected entry so distant -95 dBm APs never crowd out
             * strong nearby routers (e.g., -17 dBm ZTE_2F31B7_5G) in 100+ AP environments. */
            uint32_t stale_victim = MT6639_STA_MAX_BSS;
            uint32_t weak_victim = MT6639_STA_MAX_BSS;
            for (uint32_t i = 0u; i < MT6639_STA_MAX_BSS; ++i) {
                const Mt6639BssEntry *cand = &sta->bss[i];
                if (mt6639_bss_is_protected(sta, cand)) continue;
                if (now_ms > cand->last_seen_ms + 30000ULL) {
                    if (stale_victim == MT6639_STA_MAX_BSS ||
                        cand->last_seen_ms < sta->bss[stale_victim].last_seen_ms) {
                        stale_victim = i;
                    }
                }
                if (weak_victim == MT6639_STA_MAX_BSS ||
                    cand->signal_dbm < sta->bss[weak_victim].signal_dbm ||
                    (cand->signal_dbm == sta->bss[weak_victim].signal_dbm &&
                     cand->last_seen_ms < sta->bss[weak_victim].last_seen_ms)) {
                    weak_victim = i;
                }
            }
            if (stale_victim != MT6639_STA_MAX_BSS) {
                slot = stale_victim;
            } else if (weak_victim != MT6639_STA_MAX_BSS) {
                if (!incoming_target && signal_dbm < sta->bss[weak_victim].signal_dbm) {
                    return; /* Incoming AP is weaker than every live cached entry */
                }
                slot = weak_victim;
            } else {
                return;
            }
        }
        memset(&sta->bss[slot], 0, sizeof(sta->bss[slot]));
        sta->bss[slot].valid = true;
        memcpy(sta->bss[slot].bssid, bssid, 6u);
    }

    Mt6639BssEntry *e = &sta->bss[slot];
    if (ssid && ssid_len > 0u && ssid_len <= 32u) {
        e->ssid_len = ssid_len;
        memcpy(e->ssid, ssid, ssid_len);
    } else if (e->ssid_len == 0u) {
        e->ssid_len = 0u;
    }

    uint32_t freq = mt6639_chan_to_freq_mhz(band, ch);
    if (freq != 0u) {
        e->freq_mhz = freq;
        e->channel  = ch;
        e->band     = band;
    }
    e->signal_dbm   = signal_dbm;
    e->sec_flags    = sec_flags;
    e->group_cipher = group_cipher;
    e->has_ht       = has_ht;
    e->has_vht      = has_vht;
    e->has_he       = has_he;
    e->has_eht      = has_eht;
    e->has_wmm      = has_wmm;
    e->caps         = caps;
    e->beacon_int   = beacon_int;
    e->last_seen_ms = now_ms;
    if (direct_probe) e->last_direct_probe_scan = sta->scan_seq;

    if (sta->conn_state >= MT6639_CONN_ASSOC_SENT && memcmp(bssid, sta->conn_bssid, 6u) == 0) {
        sta->conn_signal_dbm = signal_dbm;
    }

    if (ies && ie_len > 0u) {
        /* Capture Beacon TIM IE (EID 5, len >= 4: DTIM Count, DTIM Period) without letting
         * TIM-less Probe Responses erase a previously observed Beacon DTIM Period. */
        for (uint32_t ipos = 0u; ipos + 2u <= (uint32_t)ie_len;) {
            uint8_t ieid = ies[ipos];
            uint8_t ielen = ies[ipos + 1u];
            if (ipos + 2u + (uint32_t)ielen > (uint32_t)ie_len) break;
            if (ieid == 5u && ielen >= 4u && ies[ipos + 3u] != 0u) {
                e->dtim_period = ies[ipos + 3u];
                break;
            }
            ipos += 2u + (uint32_t)ielen;
        }
        uint16_t copy = sheng_wifi_complete_ie_length(ies, ie_len, sizeof(e->ie));
        if (copy && (e->ie_len == 0u || ssid_len > 0u || copy >= e->ie_len)) {
            memcpy(e->ie, ies, copy);
            e->ie_len = copy;
        }
    }
}

static inline uint8_t mt6639_clamp_eht_mcs_byte(uint8_t b)
{
    uint8_t lo = b & 0x0Fu;
    uint8_t hi = (uint8_t)((b >> 4u) & 0x0Fu);
    if (lo > 2u) lo = 2u;
    if (hi > 2u) hi = 2u;
    return (uint8_t)(lo | (hi << 4u));
}

static inline void mt6639_parse_wmm_param_ie(const uint8_t *val, uint8_t len, Mt6639WmmAcParm ac[4])
{
    /* WMM Parameter Element: OUI(00:50:F2) + Type(02) + Subtype(01) + Ver(01) + QoSInfo(1) + Rsv(1) + 4x4B AC */
    if (!val || len < 24u) return;
    if (val[0] != 0x00u || val[1] != 0x50u || val[2] != 0xF2u || val[3] != 0x02u || val[4] != 0x01u) return;
    for (uint8_t i = 0u; i < 4u; ++i) {
        const uint8_t *rec = val + 8u + (uint32_t)i * 4u;
        const uint8_t aci = (rec[0] >> 5u) & 0x03u; /* 0=BE, 1=BK, 2=VI, 3=VO */
        const uint8_t aifsn = rec[0] & 0x0Fu;
        ac[aci].aifsn = (aifsn >= 2u) ? aifsn : 2u;
        ac[aci].ecw_min = rec[1] & 0x0Fu;
        ac[aci].ecw_max = (rec[1] >> 4u) & 0x0Fu;
        ac[aci].txop_limit = mt6639_le16(rec + 2u);
    }
}

static inline void mt6639_gen_snonce(Mt6639StaState *sta, uint64_t now_ms, uint8_t snonce[32])
{
    uint8_t seed[40];
    memcpy(seed + 0u, sta->mac, 6u);
    memcpy(seed + 6u, sta->conn_bssid, 6u);
    memcpy(seed + 12u, &now_ms, 8u);
    sta->conn_nonce_ctr++;
    memcpy(seed + 20u, &sta->conn_nonce_ctr, 4u);
    memcpy(seed + 24u, sta->conn_anonce, 16u);
    uint8_t d1[20], d2[20];
    Mt6639Sha1Ctx sc;
    mt6639_sha1_init(&sc);
    mt6639_sha1_update(&sc, seed, sizeof(seed));
    mt6639_sha1_final(&sc, d1);
    seed[0] ^= 0x5Au;
    mt6639_sha1_init(&sc);
    mt6639_sha1_update(&sc, seed, sizeof(seed));
    mt6639_sha1_final(&sc, d2);
    memcpy(snonce + 0u, d1, 20u);
    memcpy(snonce + 20u, d2, 12u);
}

/* Handle an incoming EAPOL frame (starting at EAPOL version byte, after 14B Ethernet header) */
static inline void mt6639_sta_handle_eapol(
    Mt6639StaState *sta, const uint8_t src_mac[6], const uint8_t *eapol, uint32_t eapol_len,
    uint64_t now_ms)
{
    if (!sta || !src_mac || !eapol || eapol_len < 99u) return;
    if (sta->conn_state < MT6639_CONN_EAPOL_M1) return;
    if (memcmp(src_mac, sta->conn_bssid, 6u) != 0) return;

    sta->rx_frames_eapol++;

    Mt6639EapolKeyParsed kv;
    if (!mt6639_eapol_parse(eapol, eapol_len, &kv)) return;

    const bool is_pairwise = (kv.key_info & MT6639_KEY_INFO_PAIRWISE) != 0u;
    const bool has_ack     = (kv.key_info & MT6639_KEY_INFO_ACK) != 0u;
    const bool has_mic     = (kv.key_info & MT6639_KEY_INFO_MIC) != 0u;
    const bool has_install = (kv.key_info & MT6639_KEY_INFO_INSTALL) != 0u;
    const bool has_secure  = (kv.key_info & MT6639_KEY_INFO_SECURE) != 0u;
    const bool has_enc     = (kv.key_info & MT6639_KEY_INFO_ENC_DATA) != 0u;

    /* 4-Way Handshake Message 1: Pairwise=1, Ack=1, MIC=0, Install=0.
     * Per IEEE 802.11i/802.11-2020, preserve SNonce & PTK when the AP retransmits M1 with the
     * same ANonce so an already-in-flight M3 computed from M2 #1 still verifies. */
    if (is_pairwise && has_ack && !has_mic && !has_install &&
        (sta->conn_state == MT6639_CONN_EAPOL_M1 || sta->conn_state == MT6639_CONN_EAPOL_M3)) {
        const bool same_anonce = (sta->conn_state == MT6639_CONN_EAPOL_M3) &&
                                 (memcmp(sta->conn_anonce, kv.nonce, 32u) == 0);
        memcpy(sta->conn_replay_ctr, kv.replay_cnt, 8u);
        sta->conn_eapol_desc_ver = (uint8_t)(kv.key_info & MT6639_KEY_INFO_VER_MASK);
        if (!same_anonce) {
            memcpy(sta->conn_anonce, kv.nonce, 32u);
            mt6639_gen_snonce(sta, now_ms, sta->conn_snonce);
            if (sta->conn_use_sae) {
                mt6639_derive_ptk_sha256_384(sta->conn_pmk, sta->conn_bssid, sta->mac,
                                             sta->conn_anonce, sta->conn_snonce, sta->conn_ptk);
            } else {
                mt6639_derive_ptk_384(sta->conn_pmk, sta->conn_bssid, sta->mac,
                                      sta->conn_anonce, sta->conn_snonce, sta->conn_ptk);
            }
        }
        sta->pending_eapol_m2 = true;
        sta->conn_state = MT6639_CONN_EAPOL_M3;
        sta->conn_state_ms = now_ms;
        return;
    }

    /* 4-Way Handshake Message 3: Pairwise=1, Ack=1, MIC=1 */
    if (is_pairwise && has_ack && has_mic && sta->conn_state == MT6639_CONN_EAPOL_M3) {
        const bool use_cmac = sta->conn_use_sae || ((kv.key_info & MT6639_KEY_INFO_VER_MASK) == 0u) ||
                              ((kv.key_info & MT6639_KEY_INFO_VER_MASK) == 3u);
        if (!mt6639_eapol_verify_mic_ex(sta->conn_ptk, eapol, kv.eapol_total_len, use_cmac)) {
            sta->pending_disconnect = true;
            sta->pending_disconnect_result = MT6639_JOIN_BAD_KEY;
            sta->pending_disconnect_reason = 15; /* 4-Way Handshake MIC fail */
            return;
        }
        memcpy(sta->conn_replay_ctr, kv.replay_cnt, 8u);
        sta->pending_gtk_len = 0u;
        sta->pending_igtk_valid = false;
        if (has_enc && kv.data_len >= 24u && (kv.data_len % 8u) == 0u && kv.data_len <= 256u) {
            uint8_t plain[256];
            size_t plain_len = 0u;
            if (mt6639_aes_key_unwrap(sta->conn_ptk + 16u, kv.data, kv.data_len,
                                      plain, sizeof(plain), &plain_len)) {
                uint8_t gtk[32];
                uint8_t gtk_len = 0u;
                uint8_t gtk_id = 0u;
                if (mt6639_eapol_extract_gtk(plain, plain_len, gtk, &gtk_len, &gtk_id) &&
                    gtk_len >= 16u && gtk_len <= 32u) {
                    memcpy(sta->pending_gtk, gtk, gtk_len);
                    sta->pending_gtk_len = gtk_len;
                    sta->pending_gtk_id  = gtk_id;
                    memcpy(sta->pending_gtk_rsc, kv.rsc, 8u);
                }
                uint8_t igtk[16], ipn[6], igtk_id = 0u;
                if (mt6639_eapol_extract_igtk(plain, plain_len, igtk, ipn, &igtk_id)) {
                    memcpy(sta->pending_igtk, igtk, 16u);
                    memcpy(sta->pending_igtk_ipn, ipn, 6u);
                    sta->pending_igtk_id = igtk_id;
                    sta->pending_igtk_valid = true;
                }
            }
        }
        sta->pending_eapol_m4 = true;
        sta->conn_state_ms = now_ms;
        return;
    }

    /* Group Key Handshake Message 1 (GTK/IGTK rotation while UP): Pairwise=0, Ack=1, MIC=1, Secure=1 */
    if (!is_pairwise && has_ack && has_mic && has_secure && sta->conn_state == MT6639_CONN_UP) {
        const bool use_cmac = sta->conn_use_sae || ((kv.key_info & MT6639_KEY_INFO_VER_MASK) == 0u) ||
                              ((kv.key_info & MT6639_KEY_INFO_VER_MASK) == 3u);
        if (!mt6639_eapol_verify_mic_ex(sta->conn_ptk, eapol, kv.eapol_total_len, use_cmac)) return;
        if (has_enc && kv.data_len >= 24u && (kv.data_len % 8u) == 0u && kv.data_len <= 256u) {
            uint8_t plain[256];
            size_t plain_len = 0u;
            if (mt6639_aes_key_unwrap(sta->conn_ptk + 16u, kv.data, kv.data_len,
                                      plain, sizeof(plain), &plain_len)) {
                uint8_t gtk[32];
                uint8_t gtk_len = 0u;
                uint8_t gtk_id = 0u;
                bool got_any = false;
                if (mt6639_eapol_extract_gtk(plain, plain_len, gtk, &gtk_len, &gtk_id) &&
                    gtk_len >= 16u && gtk_len <= 32u) {
                    memcpy(sta->pending_gtk, gtk, gtk_len);
                    sta->pending_gtk_len = gtk_len;
                    sta->pending_gtk_id  = gtk_id;
                    memcpy(sta->pending_gtk_rsc, kv.rsc, 8u);
                    got_any = true;
                }
                uint8_t igtk[16], ipn[6], igtk_id = 0u;
                if (mt6639_eapol_extract_igtk(plain, plain_len, igtk, ipn, &igtk_id)) {
                    memcpy(sta->pending_igtk, igtk, 16u);
                    memcpy(sta->pending_igtk_ipn, ipn, 6u);
                    sta->pending_igtk_id = igtk_id;
                    sta->pending_igtk_valid = true;
                    got_any = true;
                }
                if (got_any) {
                    memcpy(sta->pending_group_replay, kv.replay_cnt, 8u);
                    sta->pending_group_m2 = true;
                }
            }
        }
    }
}

static inline void mt6639_sta_deliver_eth_or_eapol(
    Mt6639StaState *sta, const uint8_t *eth, uint32_t eth_len,
    uint64_t now_ms, const Mt6639StaCallbacks *cb)
{
    if (!sta || !eth || eth_len < 14u) return;
    uint16_t ethertype = (uint16_t)(((uint16_t)eth[12] << 8u) | (uint16_t)eth[13]);
    if (ethertype == 0x888Eu) {
        mt6639_sta_handle_eapol(sta, eth + 6u, eth + 14u, eth_len - 14u, now_ms);
        return;
    }
    if (sta->conn_state == MT6639_CONN_UP && cb && cb->on_eth_rx) {
        sta->rx_frames_eth_delivered++;
        cb->on_eth_rx(cb->ctx, eth, eth_len);
    }
}

/* Parse a raw RX4/RX5/RX6 buffer starting with 32B HW_MAC_CONNAC3X_RX_DESC (nic_rxd_v3.c) */
static inline bool mt6639_sta_ingest_rx_frame_cb(
    Mt6639StaState *sta, const uint8_t *buf, uint32_t buf_len,
    uint64_t now_ms, const Mt6639StaCallbacks *cb)
{
    if (!sta || !buf || buf_len < MT6639_RXD_SIZE) return false;
    sta->rx_frames_total++;

    uint32_t dw0 = mt6639_le32(buf + 0u);
    uint32_t dw1 = mt6639_le32(buf + 4u);
    uint32_t dw2 = mt6639_le32(buf + 8u);
    uint32_t dw3 = mt6639_le32(buf + 12u);

    uint32_t rx_bytes = dw0 & 0xFFFFu;
    uint32_t pkt_type = (dw0 >> 27u) & 0x1Fu;
    uint16_t sw_pkt_type = (uint16_t)((dw0 >> 16u) & 0xFFFFu);
    bool is_normal_rx = (pkt_type == MT6639_RX_PKT_TYPE_NORMAL_RX);
    bool is_sw_frame  = (pkt_type == MT6639_RX_PKT_TYPE_SW_DEFINED) &&
                        ((sw_pkt_type & MT6639_RX_SW_PKT_TYPE_MASK) == MT6639_RX_SW_PKT_TYPE_FRAME);
    if (!is_normal_rx && !is_sw_frame) {
        sta->rx_frames_non_normal++;
        sta->last_non_normal_w0 = dw0;
        return false;
    }
    if ((dw3 & (1u << 24u)) != 0u) { /* CONNAC3X_RX_STATUS_FLAG_FCS_ERROR */
        sta->rx_frames_fcs_err++;
        return false;
    }

    uint32_t limit = (rx_bytes > 0u && rx_bytes <= buf_len) ? rx_bytes : buf_len;
    uint32_t group_vld = (dw1 >> 16u) & 0x1Fu;
    uint32_t hdr_offset = ((dw2 >> 13u) & 0x7u) << 1u;
    bool hdr_tran = ((dw2 & (1u << 7u)) != 0u);

    /* Exact nic_rxd_v3_fill_rfb order: G4(16B) -> G1(16B) -> G2(16B) -> G3_V2(16B) -> G5(96B) */
    uint32_t off = MT6639_RXD_SIZE;
    int8_t signal_dbm = -70;

    if ((group_vld & MT6639_RXD_GROUP4_VALID) != 0u) off += 16u;
    if ((group_vld & MT6639_RXD_GROUP1_VALID) != 0u) off += 16u;
    if ((group_vld & MT6639_RXD_GROUP2_VALID) != 0u) off += 16u;
    if ((group_vld & MT6639_RXD_GROUP3_VALID) != 0u) {
        if (off + 16u <= limit) {
            signal_dbm = mt6639_rcpi_to_dbm(mt6639_le32(buf + off + 12u));
        }
        off += 16u;
    }
    if ((group_vld & MT6639_RXD_GROUP5_VALID) != 0u) off += 96u;
    off += hdr_offset;

    if (off >= limit) return false;
    sta->rx_frames_rxd_ok++;

    const uint8_t *frame = buf + off;
    uint32_t flen = limit - off;

    /* Case 1: Hardware header-translated 802.3 Ethernet-II frame */
    if (hdr_tran) {
        sta->rx_frames_data++;
        mt6639_sta_deliver_eth_or_eapol(sta, frame, flen, now_ms, cb);
        return true;
    }

    if (flen < 24u) return false;
    uint16_t fc = mt6639_le16(frame + 0u);
    uint8_t ftype = (uint8_t)((fc >> 2u) & 0x3u);
    uint8_t fsub  = (uint8_t)((fc >> 4u) & 0xFu);

    /* Case 2: Raw 802.11 Data frame (convert FromDS + LLC/SNAP -> 14B Ethernet-II) */
    if (ftype == 2u) {
        sta->rx_frames_data++;
        /* Ignore Null/QoS-Null frames */
        if (fsub == 4u || fsub == 12u) return false;
        /* Only accept FromDS=1, ToDS=0 frames from our connected BSSID */
        if ((fc & 0x0300u) != 0x0200u) return false;
        if (sta->conn_state < MT6639_CONN_EAPOL_M1) return false;
        const uint8_t *da    = frame + 4u;
        const uint8_t *bssid = frame + 10u;
        const uint8_t *sa    = frame + 16u;
        if (memcmp(bssid, sta->conn_bssid, 6u) != 0) return false;

        uint32_t hdr_len = 24u;
        if ((fsub & 0x08u) != 0u) hdr_len += 2u;       /* QoS Control */
        if ((fc & 0x8000u) != 0u) hdr_len += 4u;       /* HT Control */
        if (hdr_len + 8u > flen) return false;

        /* Check LLC/SNAP: AA AA 03 00 00 00 <ET_HI> <ET_LO>
         * (if HW left 8B CCMP IV in place before LLC, skip it when LLC starts at +8) */
        const uint8_t *llc = frame + hdr_len;
        uint32_t rem = flen - hdr_len;
        if (!(llc[0] == 0xAAu && llc[1] == 0xAAu && llc[2] == 0x03u)) {
            if (rem >= 16u && llc[8] == 0xAAu && llc[9] == 0xAAu && llc[10] == 0x03u) {
                llc += 8u;
                rem -= 8u;
            } else {
                return false;
            }
        }
        if (rem < 8u) return false;
        /* Strip trailing 8B CCMP MIC if Protected bit remained set and HW didn't trim?
         * Note: Connac3x HW strips ICV/MIC on decrypt; payload is exact rem - 8. */
        uint32_t pay_len = rem - 8u;
        if (14u + pay_len > 2048u) return false;
        uint8_t eth[2048];
        memcpy(eth + 0u, da, 6u);
        memcpy(eth + 6u, sa, 6u);
        eth[12] = llc[6];
        eth[13] = llc[7];
        if (pay_len > 0u) memcpy(eth + 14u, llc + 8u, pay_len);
        mt6639_sta_deliver_eth_or_eapol(sta, eth, 14u + pay_len, now_ms, cb);
        return true;
    }

    if (ftype != 0u) return false;

    if (fsub != 8u && fsub != 5u) {
        sta->rx_frames_other_mgmt++;
        sta->last_mgmt_subtype = fsub;
        sta->last_mgmt_len = (uint16_t)flen;
        memcpy(sta->last_mgmt_source, frame + 10u, 6u);
    }

    /* Case 3: Management frames for active connection (Auth / SAE / AssocResp / Deauth / Disassoc) */
    if (fsub == 11u) { /* Authentication */
        if (flen >= 30u &&
            memcmp(frame + 4u, sta->mac, 6u) == 0 &&
            memcmp(frame + 16u, sta->conn_bssid, 6u) == 0) {
            uint16_t algo   = mt6639_le16(frame + 24u);
            uint16_t seq    = mt6639_le16(frame + 26u);
            uint16_t status = mt6639_le16(frame + 28u);
            if (sta->conn_state == MT6639_CONN_AUTH_SENT && algo == 0u && seq == 2u) {
                if (status == 0u) {
                    sta->pending_send_assoc = true;
                } else {
                    sta->pending_disconnect = true;
                    sta->pending_disconnect_result = MT6639_JOIN_REJECTED;
                    sta->pending_disconnect_reason = (int)status;
                }
                return true;
            }
            if (sta->conn_state == MT6639_CONN_SAE_COMMIT && algo == 3u && seq == 1u) {
                if (status == 76u && flen > 32u) { /* ANTI_CLOGGING_TOKEN_REQUIRED */
                    const uint8_t *tptr = frame + 32u;
                    uint32_t tlen = flen - 32u;
                    bool is_ie = false;
                    if (sta->conn_sae_h2e && tlen >= 3u && tptr[0] == 255u &&
                        (uint32_t)tptr[1] + 2u <= tlen && tptr[2] == 93u) {
                        tlen = (uint32_t)tptr[1] + 2u;
                        is_ie = true;
                    }
                    if (tlen > 0u && tlen <= sizeof(sta->conn_sae_token)) {
                        memcpy(sta->conn_sae_token, tptr, tlen);
                        sta->conn_sae_token_len = (uint8_t)tlen;
                        sta->conn_sae_token_is_ie = is_ie;
                        sta->pending_sae_commit_retry = true;
                        return true;
                    }
                }
                if ((status == 0u || status == 126u) && flen >= 128u && mt6639_le16(frame + 30u) == 19u) {
                    if (mt6639_sae_process_peer_commit(&sta->conn_sae, frame + 32u, frame + 64u)) {
                        memcpy(sta->conn_pmk, sta->conn_sae.pmk, 32u);
                        sta->pending_sae_confirm = true;
                        return true;
                    }
                    status = 1u;
                }
                if (sta->conn_sae_can_fallback_wpa2) {
                    sta->pending_sae_fallback_wpa2 = true;
                } else {
                    sta->pending_disconnect = true;
                    sta->pending_disconnect_result = MT6639_JOIN_REJECTED;
                    sta->pending_disconnect_reason = (int)status;
                }
                return true;
            }
            if (sta->conn_state == MT6639_CONN_SAE_CONFIRM && algo == 3u) {
                if (seq == 1u) return true; /* Ignore duplicate peer Commit while awaiting Confirm */
                if (seq == 2u) {
                    if (status == 0u && flen >= 64u &&
                        mt6639_sae_verify_peer_confirm(&sta->conn_sae, mt6639_le16(frame + 30u), frame + 32u)) {
                        sta->pending_send_assoc = true;
                    } else {
                        sta->pending_disconnect = true;
                        sta->pending_disconnect_result = MT6639_JOIN_BAD_KEY;
                        sta->pending_disconnect_reason = (status != 0u) ? (int)status : 15;
                    }
                    return true;
                }
            }
        }
        return false;
    }
    if (fsub == 1u || fsub == 3u) { /* Assoc Resp / Reassoc Resp */
        if (sta->conn_state == MT6639_CONN_ASSOC_SENT && flen >= 30u &&
            memcmp(frame + 4u, sta->mac, 6u) == 0 &&
            memcmp(frame + 16u, sta->conn_bssid, 6u) == 0) {
            uint16_t status = mt6639_le16(frame + 26u);
            uint16_t aid    = mt6639_le16(frame + 28u) & 0x3FFFu;
            if (status == 0u) {
                sta->conn_aid = (aid != 0u) ? aid : 1u;
                bool peer_ht = false, peer_vht = false, peer_he = false, peer_he_op = false;
                bool peer_eht = false, peer_eht_op = false, peer_wmm = false;
                const bool granted_160m = (sta->conn_granted_channel.width == 2u);
                sta->conn_ht_cap = 0u;
                sta->conn_ht_ampdu = 0u;
                sta->conn_ht_mcs[0] = 0u;
                sta->conn_ht_mcs[1] = 0u;
                sta->conn_vht_cap = 0u;
                sta->conn_vht_rx_mcs = 0xFFFFu;
                sta->conn_vht_tx_mcs = 0xFFFFu;
                memset(sta->conn_he_mac_cap, 0, sizeof(sta->conn_he_mac_cap));
                memset(sta->conn_he_phy_cap, 0, sizeof(sta->conn_he_phy_cap));
                sta->conn_he_rx_mcs_80 = 0xFFFFu;
                sta->conn_he_tx_mcs_80 = 0xFFFFu;
                sta->conn_he_rx_mcs_160 = 0xFFFFu;
                sta->conn_he_tx_mcs_160 = 0xFFFFu;
                sta->conn_he_op_valid = false;
                sta->conn_he_bss_color = 0u;
                sta->conn_he_bss_color_en = false;
                sta->conn_he_txop_rts = 1023u;
                sta->conn_he_pe_dur = 0u;
                sta->conn_he_er_su_dis = false;
                sta->conn_he_basic_mcs = 0xFFFCu;
                memset(sta->conn_eht_mac_cap, 0, sizeof(sta->conn_eht_mac_cap));
                memset(sta->conn_eht_phy_cap, 0, sizeof(sta->conn_eht_phy_cap));
                memset(sta->conn_eht_mcs_80, 0, sizeof(sta->conn_eht_mcs_80));
                memset(sta->conn_eht_mcs_160, 0, sizeof(sta->conn_eht_mcs_160));
                sta->conn_eht_op_valid = false;
                sta->conn_eht_dscb_present = false;
                sta->conn_eht_ctrl = 0u;
                sta->conn_eht_ccfs0 = 0u;
                sta->conn_eht_ccfs1 = 0u;
                sta->conn_eht_dscb = 0u;
                mt6639_wmm_set_defaults(sta->conn_wmm_ac);

                const uint8_t *aries = frame + 30u;
                const uint32_t arie_len = flen - 30u;
                for (uint32_t apos = 0u; apos + 2u <= arie_len;) {
                    uint8_t aeid = aries[apos];
                    uint8_t aelen = aries[apos + 1u];
                    if (apos + 2u + (uint32_t)aelen > arie_len) break;
                    const uint8_t *aval = aries + apos + 2u;
                    if (aeid == 45u && aelen >= 26u && sta->conn_has_ht) {
                        peer_ht = true;
                        uint16_t hcap = mt6639_le16(aval + 0u);
                        if (sta->conn_granted_channel.sco == 0u && sta->conn_granted_channel.width == 0u) {
                            hcap &= (uint16_t)~0x0042u; /* clear 40MHz + SGI40 in 20MHz mode */
                        }
                        sta->conn_ht_cap = hcap;
                        sta->conn_ht_ampdu = aval[2];
                        sta->conn_ht_mcs[0] = aval[3] ? aval[3] : 0xFFu;
                        sta->conn_ht_mcs[1] = aval[4];
                    } else if (aeid == 191u && aelen >= 12u && sta->conn_has_vht && sta->conn_band != MT6639_BAND_2G4) {
                        peer_vht = true;
                        uint32_t vcap = mt6639_le32(aval + 0u);
                        if (!granted_160m) {
                            vcap &= ~((3u << 2u) | (1u << 6u)); /* clamp <=80 MHz */
                        } else if (((vcap >> 2u) & 3u) == 2u) {
                            /* Downgrade 80+80 to contiguous 160 MHz */
                            vcap = (vcap & ~(3u << 2u)) | (1u << 2u);
                        }
                        sta->conn_vht_cap = vcap;
                        sta->conn_vht_rx_mcs = (uint16_t)(mt6639_le16(aval + 4u) | 0xFFF0u);
                        sta->conn_vht_tx_mcs = (uint16_t)(mt6639_le16(aval + 8u) | 0xFFF0u);
                    } else if (aeid == 255u && aelen >= 1u) {
                        if (aval[0] == 35u && aelen >= 22u && sta->conn_has_he) {
                            peer_he = true;
                            memcpy(sta->conn_he_mac_cap, aval + 1u, 6u);
                            memcpy(sta->conn_he_phy_cap, aval + 7u, 11u);
                            const bool peer_he_160 = granted_160m && ((aval[7] & 0x08u) != 0u) && aelen >= 26u;
                            sta->conn_he_phy_cap[0] &= (uint8_t)~0x10u; /* never 80+80 */
                            if (!peer_he_160) sta->conn_he_phy_cap[0] &= (uint8_t)~0x08u;
                            sta->conn_he_rx_mcs_80 = (uint16_t)(mt6639_le16(aval + 18u) | 0xFFF0u);
                            sta->conn_he_tx_mcs_80 = (uint16_t)(mt6639_le16(aval + 20u) | 0xFFF0u);
                            if (peer_he_160) {
                                sta->conn_he_rx_mcs_160 = (uint16_t)(mt6639_le16(aval + 22u) | 0xFFF0u);
                                sta->conn_he_tx_mcs_160 = (uint16_t)(mt6639_le16(aval + 24u) | 0xFFF0u);
                            }
                        } else if (aval[0] == 36u && aelen >= 7u) {
                            peer_he_op = true;
                            const uint8_t p0 = aval[1], p1 = aval[2], p2 = aval[3], col = aval[4];
                            sta->conn_he_pe_dur = p0 & 0x07u;
                            sta->conn_he_txop_rts = (uint16_t)(((p0 >> 4u) & 0x0Fu) | (((uint16_t)(p1 & 0x3Fu)) << 4u));
                            sta->conn_he_er_su_dis = (p2 & 0x01u) != 0u;
                            sta->conn_he_bss_color_en = (col & 0x80u) == 0u;
                            sta->conn_he_bss_color = col & 0x3Fu;
                            sta->conn_he_basic_mcs = mt6639_le16(aval + 5u);
                            sta->conn_he_op_valid = true;
                        } else if (aval[0] == 108u && aelen >= 15u && sta->conn_has_eht) {
                            peer_eht = true;
                            memcpy(sta->conn_eht_mac_cap, aval + 1u, 2u);
                            memcpy(sta->conn_eht_phy_cap, aval + 3u, 9u);
                            /* Clear 320 MHz bit (6 GHz only) */
                            sta->conn_eht_phy_cap[0] &= (uint8_t)~0x02u;
                            for (uint32_t k = 0u; k < 3u; ++k) {
                                sta->conn_eht_mcs_80[k] = mt6639_clamp_eht_mcs_byte(aval[12u + k]);
                            }
                            if (granted_160m && aelen >= 18u) {
                                for (uint32_t k = 0u; k < 3u; ++k) {
                                    sta->conn_eht_mcs_160[k] = mt6639_clamp_eht_mcs_byte(aval[15u + k]);
                                }
                            }
                        } else if (aval[0] == 106u && aelen >= 6u) {
                            peer_eht_op = true;
                            const uint8_t op_p = aval[1];
                            if ((op_p & 0x01u) != 0u && aelen >= 9u) {
                                sta->conn_eht_op_valid = true;
                                sta->conn_eht_ctrl = aval[6];
                                sta->conn_eht_ccfs0 = aval[7];
                                sta->conn_eht_ccfs1 = aval[8];
                                if ((op_p & 0x02u) != 0u && aelen >= 11u) {
                                    sta->conn_eht_dscb_present = true;
                                    sta->conn_eht_dscb = mt6639_le16(aval + 9u);
                                }
                            }
                        }
                    } else if (aeid == 221u && aelen >= 24u) {
                        if (aval[0] == 0x00u && aval[1] == 0x50u && aval[2] == 0xF2u &&
                            aval[3] == 0x02u && aval[4] == 0x01u) {
                            mt6639_parse_wmm_param_ie(aval, aelen, sta->conn_wmm_ac);
                            peer_wmm = true;
                        }
                    }
                    apos += 2u + (uint32_t)aelen;
                }

                /* Pull HE Op, EHT Op, or WMM Param from Beacon cache if AssocResp omitted them */
                if ((peer_he && !peer_he_op) || (peer_eht && !peer_eht_op) || !peer_wmm) {
                    for (uint32_t bi = 0u; bi < sta->bss_count && bi < MT6639_STA_MAX_BSS; ++bi) {
                        const Mt6639BssEntry *be = &sta->bss[bi];
                        if (!be->valid || memcmp(be->bssid, sta->conn_bssid, 6u) != 0) continue;
                        for (uint32_t bpos = 0u; bpos + 2u <= be->ie_len;) {
                            uint8_t beid = be->ie[bpos], belen = be->ie[bpos + 1u];
                            if (bpos + 2u + (uint32_t)belen > be->ie_len) break;
                            const uint8_t *bval = be->ie + bpos + 2u;
                            if (!peer_he_op && beid == 255u && belen >= 7u && bval[0] == 36u) {
                                peer_he_op = true;
                                const uint8_t p0 = bval[1], p1 = bval[2], p2 = bval[3], col = bval[4];
                                sta->conn_he_pe_dur = p0 & 0x07u;
                                sta->conn_he_txop_rts = (uint16_t)(((p0 >> 4u) & 0x0Fu) | (((uint16_t)(p1 & 0x3Fu)) << 4u));
                                sta->conn_he_er_su_dis = (p2 & 0x01u) != 0u;
                                sta->conn_he_bss_color_en = (col & 0x80u) == 0u;
                                sta->conn_he_bss_color = col & 0x3Fu;
                                sta->conn_he_basic_mcs = mt6639_le16(bval + 5u);
                                sta->conn_he_op_valid = true;
                            } else if (!peer_eht_op && beid == 255u && belen >= 9u && bval[0] == 106u) {
                                const uint8_t op_p = bval[1];
                                if ((op_p & 0x01u) != 0u) {
                                    peer_eht_op = true;
                                    sta->conn_eht_op_valid = true;
                                    sta->conn_eht_ctrl = bval[6];
                                    sta->conn_eht_ccfs0 = bval[7];
                                    sta->conn_eht_ccfs1 = bval[8];
                                    if ((op_p & 0x02u) != 0u && belen >= 11u) {
                                        sta->conn_eht_dscb_present = true;
                                        sta->conn_eht_dscb = mt6639_le16(bval + 9u);
                                    }
                                }
                            } else if (!peer_wmm && beid == 221u && belen >= 24u &&
                                       bval[0] == 0x00u && bval[1] == 0x50u && bval[2] == 0xF2u &&
                                       bval[3] == 0x02u && bval[4] == 0x01u) {
                                mt6639_parse_wmm_param_ie(bval, belen, sta->conn_wmm_ac);
                                peer_wmm = true;
                            }
                            bpos += 2u + (uint32_t)belen;
                        }
                        break;
                    }
                    if (peer_he && !peer_he_op) sta->conn_he_op_valid = true;
                }

                /* Keep BSSINFO_EHT operation bandwidth strictly consistent with granted BSSINFO_RLM
                 * bandwidth so MT6639 firmware never receives a 160/320 MHz EHT Op on an 80 MHz BSS. */
                if (sta->conn_eht_op_valid) {
                    const uint8_t eht_w = sta->conn_eht_ctrl & 0x07u;
                    if (sta->conn_granted_channel.width == 1u && eht_w >= 3u) {
                        sta->conn_eht_ctrl = (uint8_t)((sta->conn_eht_ctrl & ~0x07u) | 2u); /* 80 MHz */
                        sta->conn_eht_ccfs0 = sta->conn_granted_channel.center1;
                        sta->conn_eht_ccfs1 = 0u;
                        sta->conn_eht_dscb_present = false;
                        sta->conn_eht_dscb = 0u;
                    } else if (sta->conn_granted_channel.width == 0u &&
                               sta->conn_granted_channel.sco != 0u && eht_w >= 2u) {
                        sta->conn_eht_ctrl = (uint8_t)((sta->conn_eht_ctrl & ~0x07u) | 1u); /* 40 MHz */
                        sta->conn_eht_ccfs0 = sta->conn_granted_channel.center1;
                        sta->conn_eht_ccfs1 = 0u;
                        sta->conn_eht_dscb_present = false;
                        sta->conn_eht_dscb = 0u;
                    } else if (sta->conn_granted_channel.width == 0u &&
                               sta->conn_granted_channel.sco == 0u && eht_w >= 1u) {
                        sta->conn_eht_ctrl = (uint8_t)(sta->conn_eht_ctrl & ~0x07u); /* 20 MHz */
                        sta->conn_eht_ccfs0 = sta->conn_channel;
                        sta->conn_eht_ccfs1 = 0u;
                        sta->conn_eht_dscb_present = false;
                        sta->conn_eht_dscb = 0u;
                    }
                }

                if (!peer_he) peer_eht = false; /* EHT requires HE */
                sta->conn_has_ht  = peer_ht;
                sta->conn_has_vht = peer_vht;
                sta->conn_has_he  = peer_he;
                sta->conn_has_eht = peer_eht;

                uint8_t phy_set = (uint8_t)((sta->conn_band != MT6639_BAND_2G4)
                    ? MT6639_PHY_TYPE_BIT_OFDM
                    : (MT6639_PHY_TYPE_BIT_HR_DSSS | MT6639_PHY_TYPE_BIT_ERP));
                if (peer_ht)  phy_set |= MT6639_PHY_TYPE_BIT_HT;
                if (peer_vht) phy_set |= MT6639_PHY_TYPE_BIT_VHT;
                if (peer_he)  phy_set |= MT6639_PHY_TYPE_BIT_HE;
                if (peer_eht) phy_set |= MT6639_PHY_TYPE_BIT_EHT;
                sta->conn_phy_type_set = phy_set;

                uint8_t nss = 1u;
                if (peer_eht) {
                    const uint8_t *emap = (granted_160m && sta->conn_eht_mcs_160[0] != 0u)
                        ? sta->conn_eht_mcs_160 : sta->conn_eht_mcs_80;
                    if ((emap[0] & 0x0Fu) >= 2u && ((emap[0] >> 4u) & 0x0Fu) >= 2u) nss = 2u;
                } else if (peer_he) {
                    if (((sta->conn_he_rx_mcs_80 >> 2u) & 3u) != 3u &&
                        ((sta->conn_he_tx_mcs_80 >> 2u) & 3u) != 3u) nss = 2u;
                } else if (peer_vht) {
                    if (((sta->conn_vht_rx_mcs >> 2u) & 3u) != 3u &&
                        ((sta->conn_vht_tx_mcs >> 2u) & 3u) != 3u) nss = 2u;
                } else if (peer_ht) {
                    if (sta->conn_ht_mcs[1] != 0u) nss = 2u;
                }
                sta->conn_nss = nss;

                const uint16_t bw = sta->conn_granted_channel.width == 2u ? 160u
                                  : sta->conn_granted_channel.width == 1u ? 80u
                                  : (sta->conn_granted_channel.sco != 0u ? 40u : 20u);
                sta->conn_bw_mhz = bw;
                if (peer_eht) {
                    sta->conn_phy_mode = 0x200u; /* APPLE80211_MODE_11BE (Wi-Fi 7) */
                    sta->conn_tx_rate_100kbps = (bw == 160u) ? (nss >= 2u ? 28824u : 14412u)
                                              : (bw == 80u)  ? (nss >= 2u ? 14412u : 7206u)
                                              : (bw == 40u)  ? (nss >= 2u ? 6882u  : 3441u)
                                                             : (nss >= 2u ? 3441u  : 1721u);
                } else if (peer_he) {
                    sta->conn_phy_mode = 0x100u; /* APPLE80211_MODE_11AX (Wi-Fi 6) */
                    sta->conn_tx_rate_100kbps = (bw == 160u) ? (nss >= 2u ? 24019u : 12010u)
                                              : (bw == 80u)  ? (nss >= 2u ? 12010u : 6005u)
                                              : (bw == 40u)  ? (nss >= 2u ? 5735u  : 2868u)
                                                             : (nss >= 2u ? 2868u  : 1434u);
                } else if (peer_vht) {
                    sta->conn_phy_mode = 0x80u;  /* APPLE80211_MODE_11AC (Wi-Fi 5) */
                    sta->conn_tx_rate_100kbps = (bw == 160u) ? (nss >= 2u ? 17333u : 8667u)
                                              : (bw == 80u)  ? (nss >= 2u ? 8667u  : 4333u)
                                              : (bw == 40u)  ? (nss >= 2u ? 4000u  : 2000u)
                                                             : (nss >= 2u ? 1733u  : 867u);
                } else if (peer_ht) {
                    sta->conn_phy_mode = 0x10u;  /* APPLE80211_MODE_11N (Wi-Fi 4) */
                    sta->conn_tx_rate_100kbps = (bw >= 40u) ? (nss >= 2u ? 3000u : 1500u)
                                                            : (nss >= 2u ? 1444u : 722u);
                } else {
                    sta->conn_phy_mode = (sta->conn_band != MT6639_BAND_2G4) ? 0x2u : 0x8u; /* 11A / 11G */
                    sta->conn_tx_rate_100kbps = 540u;
                }
                sta->pending_assoc_done = true;
            } else {
                sta->pending_disconnect = true;
                sta->pending_disconnect_result = MT6639_JOIN_REJECTED;
                sta->pending_disconnect_reason = (int)status;
            }
            return true;
        }
        return false;
    }
    if (fsub == 12u || fsub == 10u) { /* Deauth / Disassoc */
        if (sta->conn_state >= MT6639_CONN_AUTH_SENT && flen >= 26u &&
            memcmp(frame + 16u, sta->conn_bssid, 6u) == 0 &&
            (memcmp(frame + 4u, sta->mac, 6u) == 0 || (frame[4] & 1u) != 0u)) {
            uint16_t reason = mt6639_le16(frame + 24u);
            sta->pending_disconnect = true;
            sta->pending_disconnect_result = (sta->conn_state == MT6639_CONN_EAPOL_M3)
                                           ? MT6639_JOIN_BAD_KEY : MT6639_JOIN_REJECTED;
            sta->pending_disconnect_reason = (int)reason;
            return true;
        }
        return false;
    }

    /* Case 4: Beacon (8) or Probe Response (5) */
    if (fsub != 8u && fsub != 5u) {
        return false;
    }
    if (flen < 36u) return false;
    if (fsub == 8u) sta->rx_frames_beacons++;
    else sta->rx_frames_probes++;

    const uint8_t *bssid = frame + 16u;
    uint16_t beacon_int = mt6639_le16(frame + 32u);
    uint16_t caps = mt6639_le16(frame + 34u);
    const uint8_t *ies = frame + 36u;
    uint32_t ie_len = flen - 36u;

    /* Connac3x RXD DW3[15:8] channel encoding (nic_connac3x_rx.h:445 + nic.c:6332):
     *   <= 14 : 2.4 GHz
     *   == 15 : 6 GHz ch 2 (5935 MHz)
     *   > 180 : 6 GHz ch = ((rxd_ch - 181) << 2) + 1
     *   other : 5 GHz */
    uint8_t rxd_ch = (uint8_t)((dw3 >> 8u) & 0xFFu);
    uint8_t ch = rxd_ch;
    uint8_t band = MT6639_BAND_5G;
    if (rxd_ch <= 14u) {
        band = MT6639_BAND_2G4;
    } else if (rxd_ch == 15u) {
        band = MT6639_BAND_6G;
        ch = 2u;
    } else if (rxd_ch > 180u) {
        band = MT6639_BAND_6G;
        ch = (uint8_t)(((rxd_ch - 181u) << 2u) + 1u);
    }

    /* Use the hardware channel before any channel override from beacon IEs. */
    if (fsub == 8u &&
        (sta->conn_state == MT6639_CONN_AUTH_SENT || sta->conn_state == MT6639_CONN_SAE_COMMIT) &&
        band == sta->conn_band && ch == sta->conn_channel) {
        sta->auth_channel_beacons++;
        if (memcmp(bssid, sta->conn_bssid, 6u) == 0 &&
            memcmp(frame + 10u, sta->conn_bssid, 6u) == 0) {
            if (sta->auth_target_beacons++ == 0u) sta->auth_first_target_beacon_ms = now_ms;
            sta->auth_last_target_beacon_ms = now_ms;
        }
    }

    const uint8_t *ssid = NULL;
    uint8_t ssid_len = 0u;
    uint8_t sec = ((caps & (1u << 4u)) != 0u) ? MT6639_SEC_PRIVACY : 0u;
    uint8_t group_cipher = MT6639_CIPHER_CCMP;
    bool has_ht = false;
    bool has_vht = false;
    bool has_he = false;
    bool has_eht = false;
    bool has_wmm = false;

    uint32_t pos = 0u;
    while (pos + 2u <= ie_len) {
        uint8_t eid = ies[pos + 0u];
        uint8_t elen = ies[pos + 1u];
        if (pos + 2u + (uint32_t)elen > ie_len) break;
        const uint8_t *val = ies + pos + 2u;

        if (eid == 0u && elen <= 32u) {
            bool all_zero_ssid = true;
            for (uint8_t k = 0u; k < elen; ++k) {
                if (val[k] != 0u) { all_zero_ssid = false; break; }
            }
            if (elen > 0u && !all_zero_ssid) {
                ssid = val;
                ssid_len = elen;
            }
        } else if (eid == 3u && elen == 1u && val[0] >= 1u && val[0] <= 14u && band != MT6639_BAND_6G) {
            ch = val[0];
            band = MT6639_BAND_2G4;
        } else if (eid == 61u && elen >= 1u && val[0] >= 1u && band != MT6639_BAND_6G) {
            ch = val[0];
            band = (ch <= 14u) ? MT6639_BAND_2G4 : MT6639_BAND_5G;
        } else if (eid == 45u && elen >= 26u) {
            has_ht = true;
        } else if (eid == 191u && elen >= 12u) {
            has_vht = true;
        } else if (eid == 255u && elen >= 1u) {
            if (val[0] == 35u && elen >= 22u) has_he = true;
            else if (val[0] == 108u && elen >= 12u) has_eht = true;
        } else if (eid == 244u && elen >= 1u) {
            if ((val[0] & 0x20u) != 0u) sec |= MT6639_SEC_RSNX_H2E;
        } else if (eid == 48u && elen >= 6u) {
            sec |= MT6639_SEC_WPA2;
            /* Group Data Cipher Suite at offset 2..5 */
            if (val[2] == 0x00u && val[3] == 0x0Fu && val[4] == 0xACu) {
                if (val[5] == 0x02u) group_cipher = MT6639_CIPHER_TKIP;
                else if (val[5] == 0x04u) group_cipher = MT6639_CIPHER_CCMP;
            }
            /* Parse exact Pairwise Cipher list length before inspecting AKM list */
            uint32_t rpos = 6u;
            if (rpos + 2u <= (uint32_t)elen) {
                uint16_t pcnt = mt6639_le16(val + rpos);
                rpos += 2u + (uint32_t)pcnt * 4u;
            }
            if (rpos + 2u <= (uint32_t)elen) {
                uint16_t acnt = mt6639_le16(val + rpos);
                rpos += 2u;
                for (uint16_t a = 0u; a < acnt && rpos + 4u <= (uint32_t)elen; ++a, rpos += 4u) {
                    if (val[rpos] == 0x00u && val[rpos + 1u] == 0x0Fu && val[rpos + 2u] == 0xACu) {
                        if (val[rpos + 3u] == 0x02u || val[rpos + 3u] == 0x06u) sec |= MT6639_SEC_WPA2_PSK;
                        else if (val[rpos + 3u] == 0x08u) sec |= MT6639_SEC_WPA3;
                    }
                }
            }
            if (rpos + 2u <= (uint32_t)elen) {
                uint16_t rsn_cap = mt6639_le16(val + rpos);
                if (rsn_cap & 0x0080u) sec |= MT6639_SEC_MFPC;
                if (rsn_cap & 0x0040u) sec |= MT6639_SEC_MFPR;
            }
        } else if (eid == 221u && elen >= 4u &&
                   val[0] == 0x00u && val[1] == 0x50u && val[2] == 0xF2u) {
            if (val[3] == 0x01u) sec |= MT6639_SEC_WPA;
            else if (val[3] == 0x02u) has_wmm = true;
        }
        pos += 2u + (uint32_t)elen;
    }

    /* Separate this station's active-scan replies from overheard responses. */
    const bool direct_probe = fsub == 5u && sta->scan_in_flight &&
                              rxd_ch == ch && band != MT6639_BAND_6G &&
                              memcmp(frame + 4u, sta->mac, 6u) == 0 &&
                              memcmp(frame + 10u, bssid, 6u) == 0;
    mt6639_sta_upsert_bss(
        sta, bssid, ssid, ssid_len, band, ch, signal_dbm,
        sec, group_cipher, has_ht, has_vht, has_he, has_eht, has_wmm, caps, beacon_int,
        ies, (uint16_t)((ie_len > 0xFFFFu) ? 0xFFFFu : ie_len), now_ms, direct_probe);
    return true;
}

static inline bool mt6639_sta_ingest_rx_frame(
    Mt6639StaState *sta, const uint8_t *buf, uint32_t buf_len, uint64_t now_ms)
{
    return mt6639_sta_ingest_rx_frame_cb(sta, buf, buf_len, now_ms, NULL);
}

static inline void mt6639_parse_auth_tx_power(Mt6639AuthTxPower *out, uint8_t hw_band,
    const uint8_t *tag, uint32_t size)
{
    /* Native rate table starts with four CCK rows and uses ENUM_BAND_NUM
     * columns per row (NULL, 2.4G, 5G, 6G in the O81A build). */
    const uint8_t ofdm_6m = 8u + 4u * 4u;
    if (size < (uint32_t)ofdm_6m + 4u || hw_band >= 3u) return;
    const uint16_t kind = mt6639_le16(tag);
    const uint16_t len = mt6639_le16(tag + 2u);
    if ((kind != MT6639_TX_POWER_ALL_RATES && kind != 0u) ||
        len < (uint16_t)ofdm_6m + 4u || len > size ||
        tag[4] != MT6639_TX_POWER_ALL_RATES || tag[5] != hw_band || tag[7] > 1u) return;
    out->channel_band = tag[6];
    out->format = tag[7];
    out->cck_1m = (int8_t)tag[8u + hw_band];
    out->ofdm_6m = (int8_t)tag[ofdm_6m + hw_band];
    out->received = true;
}

static inline void mt6639_parse_cnm_auth_info(Mt6639CnmAuthInfo *out, const uint8_t *tag, uint32_t size)
{
    /* Native reply has repeated hardware-band TLVs and one indexed BSS table. */
    while (size >= 8u) {
        uint16_t kind = mt6639_le16(tag);
        uint16_t len = mt6639_le16(tag + 2u);
        if (len < 8u || len > size) break;
        if (kind == MT6639_UNI_EVT_CNM_TAG_BSS_INFO && tag[4] > 0u &&
            tag[4] <= (len - 8u) / sizeof(out->station)) {
            memcpy(out->station, tag + 8u, sizeof(out->station));
            out->station_reported = true;
        }
        if (kind == MT6639_UNI_EVT_CNM_TAG_CHANNEL_INFO && tag[4] < 3u &&
            tag[6] <= (len - 8u) / 8u) {
            Mt6639CnmAuthBand *band = &out->bands[tag[4]];
            band->reported = true;
            band->timeline_enabled = tag[5];
            band->channel_count = tag[6];
            band->dbdc_enabled = tag[7];
            if (band->channel_count > 0u) band->first_channel = tag[8];
            const uint8_t *entry = tag + 8u;
            for (uint8_t i = 0u; i < band->channel_count; ++i, entry += 8u) {
                if ((mt6639_le16(entry + 6u) & 1u) == 0u) continue;
                band->station_channel = entry[0];
                band->station_width = entry[1];
                band->station_center1 = entry[3];
                break;
            }
        }
        tag += len;
        size -= len;
    }
    out->received = true;
}

/* Parse a raw RX6 buffer (RX_RING_EVT carries BOTH 0x3800 SW_EVENT and 0x3801 SW_FRAME!) */
static inline bool mt6639_sta_ingest_rx6_pkt_cb(
    Mt6639StaState *sta, const uint8_t *buf, uint32_t buf_len,
    uint64_t now_ms, const Mt6639StaCallbacks *cb)
{
    if (!sta || !buf || buf_len < MT6639_RXD_SIZE) return false;
    sta->rx6_evts_total++;

    uint32_t dw0 = mt6639_le32(buf + 0u);
    uint32_t pkt_type = (dw0 >> 27u) & 0x1Fu;
    uint16_t sw_pkt_type = (uint16_t)((dw0 >> 16u) & 0xFFFFu);
    if (pkt_type == MT6639_RX_PKT_TYPE_NORMAL_RX ||
        (pkt_type == MT6639_RX_PKT_TYPE_SW_DEFINED &&
         (sw_pkt_type & MT6639_RX_SW_PKT_TYPE_MASK) == MT6639_RX_SW_PKT_TYPE_FRAME)) {
        (void)mt6639_sta_ingest_rx_frame_cb(sta, buf, buf_len, now_ms, cb);
        return false;
    }
    /* Ignore hardware non-event reports arriving on RX6 (e.g. RX_PKT_TYPE_MSDU_REPORT=6
     * Band-0 TX_FREE_DONE, TX_STATUS=0, RX_VECTOR=1, RX_REPORT=11, ICS=12/13). */
    if (pkt_type != MT6639_RX_PKT_TYPE_SW_DEFINED ||
        (sw_pkt_type & MT6639_RX_SW_PKT_TYPE_MASK) != MT6639_RX_SW_PKT_TYPE_EVENT) {
        sta->rx6_hw_report_evts++;
        return false;
    }
    const uint32_t unihdr_end = MT6639_RXD_SIZE + 12u;
    uint32_t wire_len = dw0 & 0xffffu;
    if (wire_len < unihdr_end || wire_len > buf_len) return false;
    buf_len = wire_len;

    uint8_t eid = buf[MT6639_RXD_SIZE + 4u];
    uint8_t opt = buf[MT6639_RXD_SIZE + 6u];
    sta->last_rx6_eid = eid;
    if ((opt & MT6639_UNI_EVT_OPT_UNI_EVT) == 0u) {
        sta->rx6_unhandled_evts++;
        sta->last_rx6_unhandled_eid = eid;
        return false;
    }

    if (eid == MT6639_UNI_EVENT_ID_SCAN_DONE && buf_len >= unihdr_end + 4u) {
        const uint32_t body_base = unihdr_end;
        sta->last_scan_done_seq = buf[body_base + 0u];
        sta->rx6_scan_done_evts++;
        if (!sta->scan_in_flight || sta->last_scan_done_seq != sta->scan_seq) return false;
        sta->last_scan_done_chans = 0u;
        sta->last_scan_done_bcns = 0u;
        uint32_t off = body_base + 4u;
        while (off + 4u <= buf_len) {
            uint16_t tag  = mt6639_le16(buf + off + 0u);
            uint16_t tlen = mt6639_le16(buf + off + 2u);
            if (tlen < 4u || tlen > buf_len - off) break;
            if (tag == MT6639_UNI_EVT_SCAN_DONE_TAG_BASIC && tlen >= 12u) {
                sta->last_scan_done_chans = buf[off + 4u];
                sta->last_scan_done_bcns  = mt6639_le32(buf + off + 8u);
            }
            off += tlen;
        }
        sta->scan_in_flight = false;
        sta->scanning = false;
        sta->scans_done++;
        return true;
    }

    if (eid == MT6639_UNI_EVENT_ID_CMD_RESULT && buf_len >= unihdr_end + 8u) {
        sta->rx6_cmd_result_evts++;
        sta->last_cmd_res_cid    = mt6639_le16(buf + unihdr_end + 0u);
        sta->last_cmd_res_status = mt6639_le32(buf + unihdr_end + 4u);
        if (sta->last_cmd_res_cid == MT6639_UNI_CMD_ID_NVRAM_SETTINGS) {
            sta->nvram_results++;
            if (sta->last_cmd_res_status != 0u) sta->nvram_result_errors++;
        }
        if (sta->last_cmd_res_cid == MT6639_UNI_CMD_ID_CNM) {
            sta->rx6_cnm_cmd_results++;
            sta->last_cnm_cmd_status = sta->last_cmd_res_status;
            sta->last_cnm_cmd_seq = buf[MT6639_RXD_SIZE + 5u];
        }
        if (sta->last_cmd_res_status != 0u) {
            uint32_t index = sta->rx6_cmd_result_errs++;
            if (index < sizeof(sta->first_cmd_errors) / sizeof(sta->first_cmd_errors[0])) {
                sta->first_cmd_errors[index].cid = sta->last_cmd_res_cid;
                sta->first_cmd_errors[index].seq = buf[MT6639_RXD_SIZE + 5u];
                sta->first_cmd_errors[index].status = sta->last_cmd_res_status;
            }
        }
        return false;
    }

    if (eid == MT6639_UNI_EVENT_ID_FW_LOG_2_HOST) {
        sta->rx6_fw_log_evts++;
        return false;
    }

    if (eid == MT6639_UNI_EVENT_ID_BSS_IS_ABSENCE) {
        if (buf_len >= unihdr_end + 4u) {
            for (uint32_t off = unihdr_end + 4u; off + 4u <= buf_len;) {
                const uint8_t *t = buf + off;
                uint16_t tlen = mt6639_le16(t + 2u);
                if (tlen < 4u || tlen > buf_len - off) break;
                off += tlen;
                if (mt6639_le16(t) == 0u && tlen >= 8u) {
                    sta->rx6_bss_absence_evts++;
                    sta->last_bss_absence_index = buf[unihdr_end];
                    sta->last_bss_absent = t[4];
                    sta->last_bss_absence_quota = t[5];
                }
            }
        }
        return false;
    }

    if (eid == MT6639_UNI_EVENT_ID_MBMC) {
        sta->rx6_mbmc_evts++;
        sta->mbmc_enabled = true;
        if (buf_len >= unihdr_end + 4u) {
            for (uint32_t off = unihdr_end + 4u; off + 4u <= buf_len;) {
                const uint8_t *t = buf + off;
                uint16_t tlen = mt6639_le16(t + 2u);
                if (tlen < 4u || tlen > buf_len - off) break;
                off += tlen;
                if (mt6639_le16(t) == MT6639_UNI_EVT_MBMC_TAG_SWITCH_DONE && tlen >= 8u) {
                    sta->mbmc_switch_ok   = t[4];
                    sta->mbmc_bss_bitmap  = t[5];
                    sta->mbmc_band_bitmap = mt6639_le16(t + 6u);
                }
            }
        }
        return false;
    }

    if (eid == MT6639_UNI_EVENT_ID_BEACON_TIMEOUT) {
        sta->rx6_bcn_timeout_evts++;
        if (buf_len >= unihdr_end + 4u) {
            sta->last_bcn_timeout_bss = buf[unihdr_end + 0u];
            for (uint32_t off = unihdr_end + 4u; off + 4u <= buf_len;) {
                const uint8_t *t = buf + off;
                uint16_t tlen = mt6639_le16(t + 2u);
                if (tlen < 4u || tlen > buf_len - off) break;
                off += tlen;
                if (mt6639_le16(t) == 0u && tlen >= 8u) {
                    sta->last_bcn_timeout_reason = t[4];
                }
            }
        }
        return false;
    }

    if (eid == MT6639_UNI_EVENT_ID_SLEEP_NOTIFY) {
        sta->rx6_sleep_notify_evts++;
        return false;
    }

    if (eid == MT6639_UNI_EVENT_ID_ADD_KEY_DONE) {
        sta->rx6_add_key_done_evts++;
        return false;
    }

    if (eid == MT6639_UNI_EVENT_ID_STATISTICS) {
        sta->rx6_stats_evts++;
        return false;
    }

    if (eid == MT6639_UNI_EVENT_ID_BA_OFFLOAD) {
        sta->rx6_ba_offload_evts++;
        return false;
    }

    if (eid == MT6639_UNI_EVENT_ID_STATUS_TO_HOST && buf_len >= unihdr_end + 4u) {
        for (uint32_t off = unihdr_end + 4u; off + 4u <= buf_len;) {
            const uint8_t *t = buf + off;
            uint16_t tlen = mt6639_le16(t + 2u);
            if (tlen < 4u || tlen > buf_len - off) break;
            off += tlen;
            if (mt6639_le16(t) == MT6639_UNI_EVT_STATUS_TAG_TX_DONE && tlen >= 20u) {
                sta->rx6_tx_done_evts++;
                sta->last_tx_done_pid    = t[4];
                sta->last_tx_done_status = t[5];
                sta->last_tx_done_sn     = mt6639_le16(t + 6u);
                sta->last_tx_done_widx   = t[8];
                sta->last_tx_done_cnt    = t[9];
                sta->last_tx_done_rate   = mt6639_le16(t + 10u);
                sta->last_tx_done_flush  = t[18];
            }
        }
        return false;
    }

    if (eid == MT6639_UNI_EVENT_ID_TX_POWER && buf_len >= unihdr_end + 4u &&
        (sta->conn_state == MT6639_CONN_AUTH_SENT || sta->conn_state == MT6639_CONN_SAE_COMMIT) &&
        sta->auth_tx_power.seq != 0u &&
        !sta->auth_tx_power.received && (opt & MT6639_UNI_EVT_OPT_UNSOLICITED) == 0u &&
        buf[MT6639_RXD_SIZE + 5u] == sta->auth_tx_power.seq) {
        mt6639_parse_auth_tx_power(&sta->auth_tx_power, sta->conn_hw_band,
                                  buf + unihdr_end + 4u, buf_len - unihdr_end - 4u);
        return false;
    }

    if (eid == MT6639_UNI_EVENT_ID_CNM && buf_len >= unihdr_end + 4u) {
        if ((sta->conn_state == MT6639_CONN_AUTH_SENT || sta->conn_state == MT6639_CONN_SAE_COMMIT) &&
            sta->auth_cnm.seq != 0u && !sta->auth_cnm.received &&
            (opt & MT6639_UNI_EVT_OPT_UNSOLICITED) == 0u &&
            buf[MT6639_RXD_SIZE + 5u] == sta->auth_cnm.seq) {
            mt6639_parse_cnm_auth_info(&sta->auth_cnm, buf + unihdr_end + 4u,
                                       buf_len - unihdr_end - 4u);
            return false;
        }
        bool handled_cnm = false;
        for (uint32_t off = unihdr_end + 4u; off + 4u <= buf_len;) {
            const uint8_t *t = buf + off;
            uint16_t tag = mt6639_le16(t);
            uint16_t len = mt6639_le16(t + 2u);
            if (len < 4u || len > buf_len - off) break;
            off += len;
            if (tag != MT6639_UNI_EVT_CNM_TAG_CH_GRANT || len != 20u) {
                sta->rx6_cnm_other_evts++;
                sta->last_cnm_other_tag = tag;
                handled_cnm = true;
                continue;
            }
            handled_cnm = true;
            sta->rx6_cnm_grants++;
            sta->last_cnm_token = t[5];
            sta->last_cnm_status = t[6];
            sta->last_cnm_channel = t[7];
            sta->last_cnm_hw_band = t[14];
            sta->last_cnm_interval_ms = mt6639_le32(t + 16u);
            if (sta->conn_state != MT6639_CONN_WAIT_CH_GRANT || !sta->conn_cnm_active ||
                sta->conn_cnm_deadline_ms != 0u || t[4] != 0u ||
                t[5] != sta->conn_cnm_token || t[13] != MT6639_CNM_JOIN) return false;
            if (t[6] != MT6639_CNM_GRANTED || t[7] != sta->conn_channel ||
                t[9] != sta->conn_band || t[14] > 2u ||
                sta->last_cnm_interval_ms <= MT6639_JOIN_GRANT_GUARD_MS) {
                sta->pending_disconnect = true;
                sta->pending_disconnect_result = MT6639_JOIN_REJECTED;
                sta->pending_disconnect_reason = t[6];
                return false;
            }
            sta->conn_hw_band = t[14];
            /* Accept exact granted geometry, or graceful firmware bandwidth downgrade
             * (e.g., 160 MHz -> 80 MHz) instead of falling all the way back to 20 MHz. */
            const Mt6639JoinChannel primary = {0u, 0u, t[7]};
            sta->conn_granted_channel = primary;
            if (t[8] == sta->conn_join_channel.sco && t[10] == sta->conn_join_channel.width &&
                t[11] == sta->conn_join_channel.center1 && t[12] == 0u) {
                sta->conn_granted_channel = sta->conn_join_channel;
            } else if (sta->conn_join_channel.width == 2u && t[10] == 1u &&
                       t[8] == sta->conn_join_channel.sco && t[11] != 0u && t[12] == 0u) {
                sta->conn_granted_channel.sco = t[8];
                sta->conn_granted_channel.width = 1u;
                sta->conn_granted_channel.center1 = t[11];
            } else if (sta->conn_join_channel.width >= 1u && t[10] == 0u &&
                       t[8] == sta->conn_join_channel.sco && t[8] != 0u && t[11] != 0u && t[12] == 0u) {
                sta->conn_granted_channel.sco = t[8];
                sta->conn_granted_channel.width = 0u;
                sta->conn_granted_channel.center1 = t[11];
            }
            sta->conn_cnm_deadline_ms = now_ms + sta->last_cnm_interval_ms - MT6639_JOIN_GRANT_GUARD_MS;
            return false;
        }
        if (handled_cnm) return false;
    }
    sta->rx6_unhandled_evts++;
    sta->last_rx6_unhandled_eid = eid;
    return false;
}

static inline bool mt6639_sta_ingest_rx6_pkt(
    Mt6639StaState *sta, const uint8_t *buf, uint32_t buf_len, uint64_t now_ms)
{
    return mt6639_sta_ingest_rx6_pkt_cb(sta, buf, buf_len, now_ms, NULL);
}

/* =========================================================================
 * 7. Hardware-Driving Station Operations & Connection State Machine
 * ========================================================================= */
static inline void mt6639_sta_drain_rx6_nowait(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta)
{
    uint8_t rx_buf[256];
    for (uint32_t i = 0u; i < MT6639_RX6_DESC_COUNT; ++i) {
        uint32_t rlen = 0u;
        if (!mt6639_rx6_try_pop(ops, arena_va, pci_arena_base, hw, rx_buf, (uint32_t)sizeof(rx_buf), &rlen)) {
            break;
        }
        if (rlen <= sizeof(rx_buf)) {
            (void)mt6639_sta_ingest_rx6_pkt(sta, rx_buf, rlen, 0ULL);
        }
    }
}

/* Upload O81A factory NVRAM via 23 one-TLV-per-fragment UNI_CMD_ID_NVRAM_SETTINGS (0x2E),
 * matching Android wlan_lib.c:4861-4946 (wlanLoadManufactureData). */
static inline Mt6639Status mt6639_sta_upload_nvram(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta, const uint8_t mac[6])
{
    const uint8_t *nv = MT6639_O81A_FULL_NVRAM;
    const uint32_t nv_len = MT6639_O81A_FULL_NVRAM_BYTES;
    uint32_t start = 0u;
    uint32_t off = MT6639_NVRAM_TYPE_ID0_OFFSET;
    uint32_t idx = 0u;
    uint8_t cmd[1600];

    while (off + MT6639_NVRAM_TAG_HDR_SIZE <= nv_len) {
        uint8_t tag_id = nv[off];
        uint16_t tag_len = mt6639_le16(nv + off + 1u);
        if (tag_id == 0u && tag_len == 0u && idx > 0u) break;
        uint32_t next_off = off + MT6639_NVRAM_TAG_HDR_SIZE + (uint32_t)tag_len;
        if (next_off > nv_len) return MT6639_ERR_FW_PARSE;
        uint32_t frag_len = next_off - start;
        if (frag_len == 0u || frag_len > MT6639_NVRAM_FRAG_MAX_BYTES) return MT6639_ERR_FW_PARSE;

        uint32_t clen = mt6639_build_uni_nvram_fragment(
            cmd, sizeof(cmd), mt6639_next_seq(hw),
            nv + start, frag_len, (idx == 0u), mac);
        if (clen == 0u) return MT6639_ERR_ARG;

        Mt6639Status rc = mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);
        if (rc != MT6639_OK) return rc;

        idx++;
        sta->nvram_frags_sent = idx;
        hw->nvram_frags_sent = idx;
        mt6639_sta_drain_rx6_nowait(ops, arena_va, pci_arena_base, hw, sta);

        start = next_off;
        off = next_off;
        if (off + MT6639_NVRAM_TAG_HDR_SIZE > nv_len) break;
        if (nv[off] == 0u && nv[off + 1u] == 0u && nv[off + 2u] == 0u) break;
    }
    return MT6639_OK;
}

/* Match Android nicActivateNetworkEx / nicDeactivateNetworkEx (nic_uni_cmd_event.c:1136-1144):
 *   Activate:   DEVINFO(1) -> BSSINFO(1)
 *   Deactivate: BSSINFO(0) -> DEVINFO(0) (reverse order!) */
static inline Mt6639Status mt6639_program_bss_active(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, uint8_t bss_idx, bool active, const uint8_t mac[6])
{
    uint8_t cmd[128];
    uint8_t seq = mt6639_next_seq(hw);
    /* Android nicUniCmdBssActivateCtrl orders DEVINFO first on activation
     * and BSSINFO first on deactivation. O81A uses matching BSS and OMAC indices. */
    uint32_t len = active
        ? mt6639_build_uni_devinfo_active(cmd, sizeof(cmd), seq, bss_idx, true, mac)
        : mt6639_build_uni_bssinfo_activate(cmd, sizeof(cmd), seq, bss_idx, bss_idx, false, mac);
    Mt6639Status rc = mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, len, 500u);
    if (rc != MT6639_OK) return rc;

    seq = mt6639_next_seq(hw);
    len = active
        ? mt6639_build_uni_bssinfo_activate(cmd, sizeof(cmd), seq, bss_idx, bss_idx, true, mac)
        : mt6639_build_uni_devinfo_active(cmd, sizeof(cmd), seq, bss_idx, false, mac);
    return mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, len, 500u);
}

static inline Mt6639Status mt6639_sta_set_bss_active(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta, bool active)
{
    Mt6639Status rc = mt6639_program_bss_active(ops, arena_va, pci_arena_base, hw, 0u, active, sta->mac);
    if (rc == MT6639_OK) sta->bss_active = active;
    return rc;
}

static inline Mt6639Status mt6639_sta_activate(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta, const uint8_t mac[6])
{
    if (!ops || !arena_va || !hw || !sta || !mac) return MT6639_ERR_ARG;

    memset(sta, 0, sizeof(*sta));
    memcpy(sta->mac, mac, 6u);

    mt6639_dmashdl_init(ops, hw);

    uint8_t cmd[768];
    uint32_t len = 0u;
    Mt6639Status rc = MT6639_OK;

    /* 1. Match Android wlanUpdateBasicConfig (immediately after GET_NIC_CAPABILITY_V2) */
    len = mt6639_build_uni_wsys_basic_config(cmd, sizeof(cmd), mt6639_next_seq(hw));
    rc = mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, len, 500u);
    if (rc != MT6639_OK) return rc;

    /* wlanLoadManufactureData programs the regulatory domain before uploading
     * factory RF/TX-power data. Apply the hardware gate to both domain commands. */
    const bool allow_6g = mt6639_has_6g_rf_path(hw);
    len = mt6639_build_uni_set_domain_info(cmd, sizeof(cmd), mt6639_next_seq(hw), allow_6g);
    rc = mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, len, 500u);
    if (rc != MT6639_OK) return rc;

    rc = mt6639_sta_upload_nvram(ops, arena_va, pci_arena_base, hw, sta, mac);
    if (rc != MT6639_OK) return rc;

    /* Enable static DBDC (MBMC) immediately after NVRAM and before P2P Device BSS4 init,
     * matching Android cnmUpdateDbdcSetting(fgDbdcEn=1, ucDBDCAAMode=0) on O81A dual-FEM
     * hardware (Band 0 = 2.4 GHz qm42195, Band 1 = 5 GHz qm45197). */
    len = mt6639_build_uni_mbmc_setting(cmd, sizeof(cmd), mt6639_next_seq(hw), true, false);
    rc = mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, len, 500u);
    if (rc != MT6639_OK) return rc;
    for (uint32_t w = 0u; w < 500u && sta->rx6_mbmc_evts == 0u; ++w) {
        mt6639_sta_drain_rx6_nowait(ops, arena_va, pci_arena_base, hw, sta);
        if (sta->rx6_mbmc_evts > 0u) break;
        if (ops->delay_us) ops->delay_us(ops->ctx, 1000u);
    }

    /* Preserve the idle P2P Device BSS4 lifecycle right after static DBDC enable. */
    uint8_t p2p_mac[6];
    memcpy(p2p_mac, mac, sizeof(p2p_mac));
    p2p_mac[0] = 0x02u;
    p2p_mac[5] ^= 1u;
    rc = mt6639_program_bss_active(ops, arena_va, pci_arena_base, hw, MT6639_P2P_DEV_BSS_IDX, true, p2p_mac);
    if (rc != MT6639_OK) return rc;
    rc = mt6639_program_bss_active(ops, arena_va, pci_arena_base, hw, MT6639_P2P_DEV_BSS_IDX, false, p2p_mac);
    if (rc != MT6639_OK) return rc;

    /* Republish the regulatory domain before setting the RX filter. */
    len = mt6639_build_uni_set_domain_info(cmd, sizeof(cmd), mt6639_next_seq(hw), allow_6g);
    rc = mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, len, 500u);
    if (rc != MT6639_OK) return rc;

    /* 5. Program RX packet filter on BAND_CONFIG (BSS0 stays inactive until scan/join,
     * matching Android gl_init -> aisFsm DEVINFO/BSSINFO lifecycle). */
    len = mt6639_build_uni_band_config(
        cmd, sizeof(cmd), mt6639_next_seq(hw), MT6639_UNI_BAND_CFG_TAG_SET_RX_FILTER,
        MT6639_STA_RX_PACKET_FILTER);
    rc = mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, len, 500u);
    if (rc != MT6639_OK) return rc;

    mt6639_sta_drain_rx6_nowait(ops, arena_va, pci_arena_base, hw, sta);

    sta->activated = true;
    sta->bss_active = false;
    sta->radio_on  = true;
    hw->stage      = 14u;
    return MT6639_OK;
}

static inline Mt6639Status mt6639_sta_start_scan(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta,
    const uint8_t *ssid, uint8_t ssid_len,
    const uint32_t *freqs_mhz, uint32_t freq_count, uint64_t now_ms)
{
    if (!ops || !arena_va || !hw || !sta || !sta->activated) return MT6639_ERR_ARG;
    if (sta->scan_in_flight) return MT6639_ERR_ARG;

    if (!sta->bss_active) {
        Mt6639Status brc = mt6639_sta_set_bss_active(ops, arena_va, pci_arena_base, hw, sta, true);
        if (brc != MT6639_OK) return brc;
    }

    sta->scan_seq = (uint8_t)(sta->scan_seq + 1u);
    if (sta->scan_seq == 0u) sta->scan_seq = 1u;

    uint8_t cmd[640];
    uint32_t len = mt6639_build_uni_scan_req(
        cmd, sizeof(cmd), mt6639_next_seq(hw), sta->scan_seq, 0u,
        ssid, ssid_len, freqs_mhz, freq_count, mt6639_has_6g_rf_path(hw));
    if (len == 0u) return MT6639_ERR_ARG;

    Mt6639Status rc = mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, len, 500u);
    if (rc != MT6639_OK) return rc;

    sta->scanning = true;
    sta->scan_in_flight = true;
    sta->scans_started++;
    sta->scan_started_ms = now_ms;
    return MT6639_OK;
}

static inline Mt6639Status mt6639_sta_send_mgmt_tx15(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta,
    const uint8_t *mgmt, uint32_t mgmt_len, uint8_t subtype)
{
    if (!mgmt || mgmt_len < 24u || mgmt_len > 1500u) return MT6639_ERR_ARG;
    uint8_t pkt[32u + 1500u];
    mt6639_compose_txd_v3_mgmt(
        pkt, mgmt_len, subtype, mt6639_le16(mgmt + 22u) >> 4u,
        MT6639_STA_AP_WLAN_IDX, sta->conn_hw_band, sta->conn_band, 0u,
        (uint8_t)(32u + sta->tx_mgmt_sent % 96u));
    memcpy(pkt + 32u, mgmt, mgmt_len);
    Mt6639Status rc = mt6639_tx15_submit_wait(
        ops, arena_va, pci_arena_base, hw, pkt, 32u + mgmt_len, 500u);
    if (rc == MT6639_OK) sta->tx_mgmt_sent++;
    return rc;
}

static inline Mt6639Status mt6639_sta_send_eth_internal(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta,
    const uint8_t *eth, uint32_t eth_len, bool protect)
{
    if (!ops || !arena_va || !hw || !sta || !eth || eth_len < 14u || eth_len > 1900u) {
        return MT6639_ERR_ARG;
    }
    uint8_t txd[32];
    mt6639_compose_txd_v3_eth_band(
        txd, eth_len, MT6639_STA_AP_WLAN_IDX, sta->conn_hw_band, sta->conn_band, 0u,
        sta->conn_is_qos, protect, mt6639_eth_should_disable_ba(eth, eth_len));
    return mt6639_tx0_submit(ops, arena_va, pci_arena_base, hw, txd, eth, eth_len);
}

/* Fast-path check for an RX4/RX5 hardware header-translated non-EAPOL Ethernet-II frame
 * while UP. Runs on the single WFDMA worker thread without taking wifiLock or copying into
 * scratch buffers; returns true with a direct pointer into the cacheable DMA RX slot. */
static inline bool mt6639_sta_try_fast_eth_rx(
    Mt6639StaState *sta, const uint8_t *buf, uint32_t buf_len,
    const uint8_t **out_eth, uint32_t *out_eth_len)
{
    if (!sta || !buf || buf_len < MT6639_RXD_SIZE || sta->conn_state != MT6639_CONN_UP) return false;
    const uint32_t dw0 = mt6639_le32(buf + 0u);
    const uint32_t dw1 = mt6639_le32(buf + 4u);
    const uint32_t dw2 = mt6639_le32(buf + 8u);
    const uint32_t dw3 = mt6639_le32(buf + 12u);

    const uint32_t pkt_type = (dw0 >> 27u) & 0x1Fu;
    if (pkt_type != MT6639_RX_PKT_TYPE_NORMAL_RX) return false;
    if ((dw3 & (1u << 24u)) != 0u) return false;       /* FCS error -> slow path */
    if ((dw2 & (1u << 7u)) == 0u) return false;        /* Not HW header-translated -> slow path */

    const uint32_t rx_bytes = dw0 & 0xFFFFu;
    const uint32_t limit = (rx_bytes > 0u && rx_bytes <= buf_len) ? rx_bytes : buf_len;
    const uint32_t group_vld = (dw1 >> 16u) & 0x1Fu;
    const uint32_t hdr_offset = ((dw2 >> 13u) & 0x7u) << 1u;

    uint32_t off = MT6639_RXD_SIZE;
    if ((group_vld & MT6639_RXD_GROUP4_VALID) != 0u) off += 16u;
    if ((group_vld & MT6639_RXD_GROUP1_VALID) != 0u) off += 16u;
    if ((group_vld & MT6639_RXD_GROUP2_VALID) != 0u) off += 16u;
    if ((group_vld & MT6639_RXD_GROUP3_VALID) != 0u) off += 16u;
    if ((group_vld & MT6639_RXD_GROUP5_VALID) != 0u) off += 96u;
    off += hdr_offset;
    if (off + 14u > limit) return false;

    const uint8_t *eth = buf + off;
    const uint32_t eth_len = limit - off;
    const uint16_t ethertype = (uint16_t)(((uint16_t)eth[12] << 8u) | (uint16_t)eth[13]);
    if (ethertype == 0x888Eu) return false; /* EAPOL/Group rekey -> slow path under lock */

    sta->rx_frames_total++;
    sta->rx_frames_rxd_ok++;
    sta->rx_frames_data++;
    sta->rx_frames_eth_delivered++;
    if (out_eth) *out_eth = eth;
    if (out_eth_len) *out_eth_len = eth_len;
    return true;
}

/* Compose TXD v3 for an Ethernet-II frame already copied directly into a TX0 DMA slot */
static inline void mt6639_sta_compose_eth_txd(
    const Mt6639StaState *sta, const uint8_t *eth, uint32_t eth_len, uint8_t txd32[32])
{
    mt6639_compose_txd_v3_eth_band(
        txd32, eth_len, MT6639_STA_AP_WLAN_IDX, sta->conn_hw_band, sta->conn_band, 0u,
        sta->conn_is_qos, sta->conn_ptk_installed, mt6639_eth_should_disable_ba(eth, eth_len));
}

/* Public Ethernet data TX (only when link is UP) */
static inline Mt6639Status mt6639_sta_tx_eth(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta, const uint8_t *eth, uint32_t eth_len)
{
    if (!sta || sta->conn_state != MT6639_CONN_UP) return MT6639_ERR_ARG;
    Mt6639Status rc = mt6639_sta_send_eth_internal(
        ops, arena_va, pci_arena_base, hw, sta, eth, eth_len, sta->conn_ptk_installed);
    if (rc == MT6639_OK) sta->tx_data_sent++;
    else sta->tx_data_err++;
    return rc;
}

static inline const Mt6639BssEntry *mt6639_sta_find_bss(
    const Mt6639StaState *sta, const uint8_t *ssid, uint8_t ssid_len,
    const uint8_t *bssid, bool has_bssid)
{
    if (!sta) return NULL;
    const Mt6639BssEntry *best = NULL;
    for (uint32_t i = 0u; i < sta->bss_count && i < MT6639_STA_MAX_BSS; ++i) {
        const Mt6639BssEntry *e = &sta->bss[i];
        if (!e->valid || e->channel == 0u) continue;
        if (has_bssid && bssid) {
            if (memcmp(e->bssid, bssid, 6u) != 0) continue;
            return e;
        }
        if (ssid && ssid_len > 0u) {
            if (e->ssid_len != ssid_len || memcmp(e->ssid, ssid, ssid_len) != 0) continue;
            if (!best || e->signal_dbm > best->signal_dbm) best = e;
        }
    }
    return best;
}

static inline void mt6639_sta_disconnect(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta)
{
    if (!sta) return;
    if (ops && arena_va && hw && sta->activated && sta->conn_pm_enabled) {
        uint8_t cmd[80];
        uint32_t clen = mt6639_build_uni_bssinfo_pm_disable(
            cmd, sizeof(cmd), mt6639_next_seq(hw), 0u);
        (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 300u);
        sta->conn_pm_enabled = false;
    }
    if (ops && arena_va && hw && sta->activated && sta->conn_state >= MT6639_CONN_AUTH_SENT) {
        uint8_t deauth[32];
        uint32_t dlen = mt6639_build_80211_deauth(
            deauth, sizeof(deauth), sta->conn_bssid, sta->mac, ++sta->mgmt_seq_num, 3u);
        (void)mt6639_sta_send_mgmt_tx15(ops, arena_va, pci_arena_base, hw, sta, deauth, dlen, 12u);

        uint8_t cmd[256];
        uint32_t clen = 0u;
        if (sta->conn_ptk_installed) {
            clen = mt6639_build_uni_starec_install_key_v3(
                cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, MT6639_STA_AP_WLAN_IDX,
                false, true, 0u, MT6639_CIPHER_CCMP, sta->conn_bssid, NULL, 0u, NULL, 0u);
            (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 300u);
        }
        if (sta->conn_gtk_installed) {
            clen = mt6639_build_uni_starec_install_key_v3(
                cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, MT6639_STA_BMC_WLAN_IDX,
                false, false, sta->conn_gtk_id, MT6639_CIPHER_CCMP, sta->conn_bssid, NULL, 0u, NULL, 0u);
            (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 300u);
        }
        if (sta->conn_igtk_installed) {
            clen = mt6639_build_uni_starec_install_key_v3(
                cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, MT6639_STA_BMC_WLAN_IDX,
                false, false, sta->conn_igtk_id, MT6639_CIPHER_BIP_CMAC_128, sta->conn_bssid, NULL, 0u, NULL, 0u);
            (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 300u);
        }
        clen = mt6639_build_uni_starec_remove(
            cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, MT6639_STA_AP_WLAN_IDX);
        (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 300u);
    }
    if (ops && arena_va && hw && sta->conn_cnm_active) {
        uint8_t cmd[80];
        uint32_t len = mt6639_build_uni_cnm_ch_abort(
            cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, sta->conn_cnm_token, MT6639_DBDC_BAND_AUTO);
        (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, len, 300u);
    }
    if (ops && arena_va && hw && sta->activated && sta->bss_active) {
        (void)mt6639_sta_set_bss_active(ops, arena_va, pci_arena_base, hw, sta, false);
    }

    sta->conn_state = MT6639_CONN_IDLE;
    sta->conn_dtim_period = 0u;
    sta->conn_pm_enabled = false;
    sta->conn_cnm_active = false;
    sta->conn_cnm_deadline_ms = 0u;
    sta->conn_use_sae = false;
    sta->conn_use_pmf = false;
    sta->conn_sae_h2e = false;
    sta->conn_sae_can_fallback_wpa2 = false;
    sta->conn_ptk_installed = false;
    sta->conn_gtk_installed = false;
    sta->conn_igtk_installed = false;
    sta->conn_has_ht = false;
    sta->conn_has_vht = false;
    sta->conn_has_he = false;
    sta->conn_has_eht = false;
    sta->conn_phy_type_set = 0u;
    sta->conn_nss = 0u;
    sta->conn_bw_mhz = 0u;
    sta->conn_he_op_valid = false;
    sta->conn_eht_op_valid = false;
    sta->conn_phy_mode = 0u;
    sta->conn_tx_rate_100kbps = 0u;
    sta->conn_sae_token_len = 0u;
    sta->conn_sae_token_is_ie = false;
    sta->pending_sae_commit_retry = false;
    sta->pending_sae_confirm = false;
    sta->pending_sae_fallback_wpa2 = false;
    sta->pending_send_assoc = false;
    sta->pending_assoc_done = false;
    sta->pending_eapol_m2 = false;
    sta->pending_eapol_m4 = false;
    sta->pending_group_m2 = false;
    sta->pending_igtk_valid = false;
    sta->pending_disconnect = false;
    memset(sta->conn_pass, 0, sizeof(sta->conn_pass));
    sta->conn_pass_len = 0u;
    memset(sta->conn_pmk, 0, sizeof(sta->conn_pmk));
    memset(sta->conn_ptk, 0, sizeof(sta->conn_ptk));
    memset(&sta->conn_sae, 0, sizeof(sta->conn_sae));
}

static inline int mt6639_sta_request_join_channel(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta, const Mt6639BssEntry *e, uint64_t now_ms)
{
    if (!e) return MT6639_JOIN_NOT_FOUND;

    bool want_key = (sta->conn_pass_len > 0u);
    if (!want_key && (e->sec_flags & (MT6639_SEC_PRIVACY | MT6639_SEC_WPA | MT6639_SEC_WPA2 | MT6639_SEC_WPA3)) != 0u) {
        return MT6639_JOIN_BAD_KEY;
    }

    bool use_sae = false;
    bool sae_h2e = false;
    bool can_fallback_wpa2 = false;
    if (want_key) {
        uint8_t tmp_pmk[32];
        const bool is_pmk_hex = (sta->conn_pass_len == 64u &&
                                 mt6639_parse_pmk_hex(sta->conn_pass, sta->conn_pass_len, tmp_pmk));
        const bool ap_has_sae = (e->sec_flags & MT6639_SEC_WPA3) != 0u;
        const bool ap_has_psk = (e->sec_flags & MT6639_SEC_WPA2_PSK) != 0u;

        if (ap_has_sae && !is_pmk_hex) {
            if (sta->conn_pass_len < 8u || sta->conn_pass_len > 63u) return MT6639_JOIN_BAD_KEY;
            use_sae = true;
            sae_h2e = (e->sec_flags & MT6639_SEC_RSNX_H2E) != 0u;
            can_fallback_wpa2 = ap_has_psk;
        } else if (ap_has_sae && !ap_has_psk) {
            /* WPA3-SAE-only AP cannot authenticate with a pre-derived WPA2 PBKDF2 PMK */
            return MT6639_JOIN_UNSUPPORTED;
        } else {
            const uint8_t *use_ssid = (e->ssid_len > 0u) ? e->ssid : sta->conn_target_ssid;
            uint8_t use_ssid_len = (e->ssid_len > 0u) ? e->ssid_len : sta->conn_target_ssid_len;
            if (!mt6639_derive_wpa2_pmk(use_ssid, use_ssid_len, sta->conn_pass, sta->conn_pass_len, sta->conn_pmk)) {
                return MT6639_JOIN_BAD_KEY;
            }
        }
        memset(tmp_pmk, 0, sizeof(tmp_pmk));
    }

    memcpy(sta->conn_bssid, e->bssid, 6u);
    if (e->ssid_len > 0u) {
        sta->conn_ssid_len = e->ssid_len;
        memcpy(sta->conn_ssid, e->ssid, e->ssid_len);
    } else {
        sta->conn_ssid_len = sta->conn_target_ssid_len;
        memcpy(sta->conn_ssid, sta->conn_target_ssid, sta->conn_target_ssid_len);
    }
    sta->conn_freq_mhz     = e->freq_mhz;
    sta->conn_channel      = e->channel;
    sta->conn_band         = e->band;
    sta->conn_hw_band      = MT6639_DBDC_BAND_AUTO;
    sta->conn_join_channel = mt6639_bss_join_channel(e);
    sta->conn_signal_dbm   = e->signal_dbm;
    sta->conn_beacon_int   = e->beacon_int;
    sta->conn_dtim_period  = (e->dtim_period != 0u) ? e->dtim_period : 1u;
    sta->conn_pm_enabled   = false;
    sta->conn_is_wpa2      = want_key && !use_sae;
    sta->conn_use_sae      = use_sae;
    sta->conn_use_pmf      = use_sae;
    sta->conn_sae_h2e      = sae_h2e;
    sta->conn_sae_can_fallback_wpa2 = can_fallback_wpa2;
    sta->conn_is_qos       = e->has_wmm;
    sta->conn_has_ht       = e->has_ht;
    sta->conn_has_vht      = (e->band != MT6639_BAND_2G4) && e->has_vht;
    sta->conn_has_he       = e->has_he;
    sta->conn_has_eht      = e->has_he && e->has_eht;
    sta->conn_phy_type_set = (uint8_t)((e->band != MT6639_BAND_2G4)
        ? MT6639_PHY_TYPE_BIT_OFDM
        : (MT6639_PHY_TYPE_BIT_HR_DSSS | MT6639_PHY_TYPE_BIT_ERP));
    sta->conn_nss          = 1u;
    sta->conn_bw_mhz       = 20u;
    sta->conn_ht_cap       = 0u;
    sta->conn_ht_ampdu     = 0u;
    sta->conn_ht_mcs[0]    = 0u;
    sta->conn_ht_mcs[1]    = 0u;
    sta->conn_vht_cap      = 0u;
    sta->conn_vht_rx_mcs   = 0xFFFFu;
    sta->conn_vht_tx_mcs   = 0xFFFFu;
    memset(sta->conn_he_mac_cap, 0, sizeof(sta->conn_he_mac_cap));
    memset(sta->conn_he_phy_cap, 0, sizeof(sta->conn_he_phy_cap));
    sta->conn_he_rx_mcs_80 = 0xFFFFu;
    sta->conn_he_tx_mcs_80 = 0xFFFFu;
    sta->conn_he_rx_mcs_160 = 0xFFFFu;
    sta->conn_he_tx_mcs_160 = 0xFFFFu;
    sta->conn_he_op_valid  = false;
    memset(sta->conn_eht_mac_cap, 0, sizeof(sta->conn_eht_mac_cap));
    memset(sta->conn_eht_phy_cap, 0, sizeof(sta->conn_eht_phy_cap));
    memset(sta->conn_eht_mcs_80, 0, sizeof(sta->conn_eht_mcs_80));
    memset(sta->conn_eht_mcs_160, 0, sizeof(sta->conn_eht_mcs_160));
    sta->conn_eht_op_valid = false;
    mt6639_wmm_set_defaults(sta->conn_wmm_ac);
    sta->conn_phy_mode     = 0u;
    sta->conn_tx_rate_100kbps = 0u;
    sta->conn_group_cipher = e->group_cipher ? e->group_cipher : MT6639_CIPHER_CCMP;
    sta->conn_aid          = 0u;
    sta->conn_ptk_installed = false;
    sta->conn_gtk_installed = false;
    sta->conn_igtk_installed = false;
    sta->conn_eapol_desc_ver = use_sae ? 0u : 2u;
    sta->conn_retries      = 0u;
    sta->conn_sae_token_len = 0u;
    sta->conn_sae_token_is_ie = false;
    if (use_sae) {
        sta->conn_rsn_ie_len = mt6639_build_wpa3_sae_rsn_ie(sta->conn_rsn_ie, sta->conn_group_cipher, sae_h2e);
    } else if (want_key) {
        sta->conn_rsn_ie_len = mt6639_build_wpa2_rsn_ie(sta->conn_rsn_ie, sta->conn_group_cipher);
    } else {
        sta->conn_rsn_ie_len = 0u;
    }

    uint8_t cmd[256];
    uint32_t clen = 0u;

    /* 0. Cleanly cycle BSS0 (Deactivate BSS->DEV if previously active, then Activate DEV->BSS)
     * right before CH_REQ, matching Android 16.369 -> 16.379 -> 16.380. */
    if (sta->bss_active) {
        if (mt6639_sta_set_bss_active(ops, arena_va, pci_arena_base, hw, sta, false) != MT6639_OK) {
            return MT6639_JOIN_FAILED;
        }
    }
    if (mt6639_sta_set_bss_active(ops, arena_va, pci_arena_base, hw, sta, true) != MT6639_OK) {
        return MT6639_JOIN_FAILED;
    }

    /* 1. CNM Channel Privilege Request (tune radio to target channel for JOIN) */
    sta->conn_cnm_token = (uint8_t)(sta->conn_cnm_token + 1u);
    if (sta->conn_cnm_token == 0u) sta->conn_cnm_token = 1u;
    sta->conn_cnm_cmd_seq = mt6639_next_seq(hw);
    clen = mt6639_build_uni_cnm_ch_req(
        cmd, sizeof(cmd), sta->conn_cnm_cmd_seq, 0u, sta->conn_cnm_token,
        sta->conn_band, sta->conn_channel, sta->conn_hw_band, sta->conn_join_channel,
        MT6639_JOIN_CHANNEL_INTERVAL_MS);
    if (mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u) != MT6639_OK) {
        return MT6639_JOIN_FAILED;
    }
    sta->conn_cnm_active = true;
    sta->conn_cnm_retried = false;
    sta->conn_cnm_deadline_ms = 0u;
    sta->conn_state = MT6639_CONN_WAIT_CH_GRANT;
    sta->conn_state_ms = now_ms;
    return MT6639_JOIN_OK;
}

static inline int mt6639_sta_send_first_auth(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta, uint64_t now_ms, const Mt6639StaCallbacks *cb)
{
    uint8_t cmd[384];
    /* Keep the granted channel during authentication. Like Android's
     * aisUpdateBssInfoForJOIN, send the full BSS configuration after AssocResp. */
    sta->auth_channel_beacons = 0u;
    sta->auth_target_beacons = 0u;
    sta->auth_first_target_beacon_ms = 0u;
    sta->auth_last_target_beacon_ms = 0u;
    sta->conn_state = sta->conn_use_sae ? MT6639_CONN_SAE_COMMIT : MT6639_CONN_AUTH_SENT;

    /* Bind BSS0 to the granted channel while it is still disconnected. */
    uint32_t clen = mt6639_build_uni_bssinfo_join_rlm(cmd, sizeof(cmd), mt6639_next_seq(hw),
        sta->conn_band, sta->conn_channel, sta->conn_granted_channel);
    if (mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u) != MT6639_OK) {
        return MT6639_JOIN_FAILED;
    }

    /* Create the AP peer before sending the Authentication Request. */
    clen = mt6639_build_uni_starec_update_sta(
        cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, MT6639_STA_AP_WLAN_IDX,
        0u, true, sta);
    if (mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u) != MT6639_OK) {
        return MT6639_JOIN_FAILED;
    }

    if (cb && cb->on_auth_start) {
        cb->on_auth_start(ops, sta->conn_hw_band, sta->conn_cnm_token);
    }

    if (sta->conn_use_sae) {
        uint8_t seed_in[64], seed32[32];
        memset(seed_in, 0, sizeof(seed_in));
        memcpy(seed_in + 0u, sta->mac, 6u);
        memcpy(seed_in + 6u, sta->conn_bssid, 6u);
        memcpy(seed_in + 12u, &now_ms, 8u);
        sta->conn_nonce_ctr++;
        memcpy(seed_in + 20u, &sta->conn_nonce_ctr, 4u);
        uint8_t plen = (sta->conn_pass_len <= 40u) ? sta->conn_pass_len : 40u;
        memcpy(seed_in + 24u, sta->conn_pass, plen);
        Mt6639Sha256Ctx sc;
        mt6639_sha256_init(&sc);
        mt6639_sha256_update(&sc, seed_in, sizeof(seed_in));
        mt6639_sha256_final(&sc, seed32);

        if (!mt6639_sae_prepare_commit(
                &sta->conn_sae, sta->conn_sae_h2e,
                sta->conn_ssid, sta->conn_ssid_len,
                sta->conn_pass, sta->conn_pass_len,
                sta->mac, sta->conn_bssid, seed32)) {
            return MT6639_JOIN_FAILED;
        }
        uint8_t sae_buf[224];
        uint32_t slen = mt6639_build_80211_sae_commit(
            sae_buf, sizeof(sae_buf), sta->conn_bssid, sta->mac, ++sta->mgmt_seq_num,
            sta->conn_sae_h2e, sta->conn_sae.own_scalar_be, sta->conn_sae.own_element_be,
            NULL, 0u, false);
        if (slen == 0u ||
            mt6639_sta_send_mgmt_tx15(ops, arena_va, pci_arena_base, hw, sta, sae_buf, slen, 11u) != MT6639_OK) {
            return MT6639_JOIN_FAILED;
        }
    } else {
        /* 802.11 Authentication Request (Open System, seq=1). */
        uint8_t auth[32];
        uint32_t alen = mt6639_build_80211_auth_req(auth, sizeof(auth), sta->conn_bssid, sta->mac, ++sta->mgmt_seq_num);
        if (mt6639_sta_send_mgmt_tx15(ops, arena_va, pci_arena_base, hw, sta, auth, alen, 11u) != MT6639_OK) {
            return MT6639_JOIN_FAILED;
        }
    }

    sta->conn_state_ms = now_ms;
    return MT6639_JOIN_OK;
}

static inline int mt6639_sta_join_target(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta, uint64_t now_ms, bool allow_scan)
{
    const Mt6639BssEntry *e = mt6639_sta_find_bss(
        sta, sta->conn_target_ssid, sta->conn_target_ssid_len,
        sta->conn_target_bssid, sta->conn_has_target_bssid);
    if (e) return mt6639_sta_request_join_channel(ops, arena_va, pci_arena_base, hw, sta, e, now_ms);
    if (!allow_scan) return MT6639_JOIN_NOT_FOUND;
    if (mt6639_sta_start_scan(
            ops, arena_va, pci_arena_base, hw, sta, sta->conn_target_ssid,
            sta->conn_target_ssid_len, NULL, 0u, now_ms) != MT6639_OK) {
        return MT6639_JOIN_FAILED;
    }
    sta->conn_state = MT6639_CONN_SCANNING_TARGET;
    sta->conn_state_ms = now_ms;
    return MT6639_JOIN_OK;
}

/* Initiate a station join (Open or WPA2-PSK). Returns MT6639_JOIN_OK if started, else immediate error. */
static inline int mt6639_sta_connect(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta,
    const uint8_t *ssid, uint8_t ssid_len, const uint8_t *bssid,
    const char *pass, uint8_t pass_len, uint64_t now_ms)
{
    if (!ops || !arena_va || !hw || !sta || !sta->activated || !sta->radio_on) {
        return MT6639_JOIN_FAILED;
    }
    if ((!ssid || ssid_len == 0u) && (!bssid || mt6639_mac_is_zero(bssid))) {
        return MT6639_JOIN_FAILED;
    }
    if (ssid_len > 32u || pass_len > 64u ||
        (ssid_len > 0u && !ssid) || (pass_len > 0u && !pass)) return MT6639_JOIN_FAILED;

    if (sta->conn_state != MT6639_CONN_IDLE) {
        mt6639_sta_disconnect(ops, arena_va, pci_arena_base, hw, sta);
    }

    memset(sta->conn_target_ssid, 0, sizeof(sta->conn_target_ssid));
    sta->conn_target_ssid_len = ssid_len;
    if (ssid && ssid_len > 0u) memcpy(sta->conn_target_ssid, ssid, ssid_len);
    sta->conn_has_target_bssid = (bssid && !mt6639_mac_is_zero(bssid));
    if (sta->conn_has_target_bssid) memcpy(sta->conn_target_bssid, bssid, 6u);
    else memset(sta->conn_target_bssid, 0, 6u);
    memset(sta->conn_pass, 0, sizeof(sta->conn_pass));
    sta->conn_pass_len = pass_len;
    if (pass && pass_len > 0u) memcpy(sta->conn_pass, pass, pass_len);
    sta->conn_started_ms = now_ms;
    sta->conn_state_ms = now_ms;

    int rc = MT6639_JOIN_OK;
    if (sta->scan_in_flight) {
        uint8_t cmd[80];
        uint32_t len = mt6639_build_uni_scan_cancel(
            cmd, sizeof(cmd), mt6639_next_seq(hw), sta->scan_seq);
        if (mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, len, 500u) == MT6639_OK) {
            /* Android's scnFsmMsgAbort closes the host scan after submitting
             * CANCEL. SCAN_DONE from firmware is optional for this path. */
            sta->scan_in_flight = false;
            sta->scans_cancelled++;
            sta->scanning = false;
        } else {
            rc = MT6639_JOIN_FAILED;
        }
    }
    if (rc == MT6639_JOIN_OK) {
        rc = mt6639_sta_join_target(ops, arena_va, pci_arena_base, hw, sta, now_ms, true);
    }
    if (rc != MT6639_JOIN_OK) {
        sta->conn_last_result = rc;
        mt6639_sta_disconnect(ops, arena_va, pci_arena_base, hw, sta);
    }
    return rc;
}

/* Process pending RX-triggered actions and connection timers; fires callbacks outside hardware waits */
static inline void mt6639_sta_service_conn(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta, uint64_t now_ms,
    bool scan_finished, const Mt6639StaCallbacks *cb)
{
    if (!ops || !arena_va || !hw || !sta) return;

    /* 1. Handle RX-triggered Disconnect / Deauth / MIC failure */
    if (sta->pending_disconnect) {
        bool was_up = (sta->conn_state == MT6639_CONN_UP);
        int res = sta->pending_disconnect_result;
        int reason = sta->pending_disconnect_reason;
        sta->conn_last_result = res;
        sta->conn_last_reason = (uint16_t)reason;
        mt6639_sta_disconnect(ops, arena_va, pci_arena_base, hw, sta);
        if (was_up) {
            if (cb && cb->on_link_lost) cb->on_link_lost(cb->ctx, reason);
        } else {
            if (cb && cb->on_connect_done) cb->on_connect_done(cb->ctx, res);
        }
        return;
    }

    /* 2. Match Android ScanDone idle cleanup: deactivate BSS0 -> DEV0 when scan finishes while idle */
    if (scan_finished && sta->conn_state == MT6639_CONN_IDLE && sta->bss_active) {
        (void)mt6639_sta_set_bss_active(ops, arena_va, pci_arena_base, hw, sta, false);
    }

    int early_result = MT6639_JOIN_OK;
    if (sta->conn_state == MT6639_CONN_SCANNING_TARGET) {
        if (scan_finished) {
            early_result = mt6639_sta_join_target(ops, arena_va, pci_arena_base, hw, sta, now_ms, false);
        } else if (now_ms - sta->conn_state_ms >= MT6639_SCAN_TIMEOUT_MS) {
            early_result = MT6639_JOIN_TIMEOUT;
        }
    } else if (sta->conn_state == MT6639_CONN_WAIT_CH_GRANT) {
        if (sta->conn_cnm_deadline_ms > now_ms) {
            early_result = mt6639_sta_send_first_auth(ops, arena_va, pci_arena_base, hw, sta, now_ms, cb);
        } else if (sta->conn_cnm_deadline_ms != 0u ||
                   now_ms - sta->conn_state_ms >= MT6639_JOIN_GRANT_WAIT_MS) {
            early_result = MT6639_JOIN_TIMEOUT;
        }
    } else if (sta->conn_cnm_active && now_ms >= sta->conn_cnm_deadline_ms) {
        if (sta->conn_state < MT6639_CONN_EAPOL_M1) {
            early_result = MT6639_JOIN_TIMEOUT;
        } else {
            /* Already associated and awaiting EAPOL M1/M3: release expired join privilege
             * cleanly so the 6s EAPOL timeout can report BAD_KEY / TIMEOUT. */
            uint8_t cmd[80];
            uint32_t clen = mt6639_build_uni_cnm_ch_abort(
                cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, sta->conn_cnm_token, MT6639_DBDC_BAND_AUTO);
            (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);
            sta->conn_cnm_active = false;
        }
    }
    if (early_result != MT6639_JOIN_OK) {
        sta->conn_last_result = early_result;
        mt6639_sta_disconnect(ops, arena_va, pci_arena_base, hw, sta);
        if (cb && cb->on_connect_done) cb->on_connect_done(cb->ctx, early_result);
        return;
    }

    /* 3a. SAE Anti-Clogging Token retry (status=76 -> resend Commit with token) */
    if (sta->pending_sae_commit_retry && sta->conn_state == MT6639_CONN_SAE_COMMIT) {
        sta->pending_sae_commit_retry = false;
        uint8_t sae_buf[288];
        uint32_t slen = mt6639_build_80211_sae_commit(
            sae_buf, sizeof(sae_buf), sta->conn_bssid, sta->mac, ++sta->mgmt_seq_num,
            sta->conn_sae_h2e, sta->conn_sae.own_scalar_be, sta->conn_sae.own_element_be,
            sta->conn_sae_token, sta->conn_sae_token_len, sta->conn_sae_token_is_ie);
        if (slen > 0u) {
            (void)mt6639_sta_send_mgmt_tx15(ops, arena_va, pci_arena_base, hw, sta, sae_buf, slen, 11u);
        }
        sta->conn_retries = 0u;
        sta->conn_state_ms = now_ms;
        return;
    }

    /* 3b. Peer SAE Commit verified -> send SAE Confirm */
    if (sta->pending_sae_confirm && sta->conn_state == MT6639_CONN_SAE_COMMIT) {
        sta->pending_sae_confirm = false;
        sta->conn_sae.send_confirm++;
        uint8_t confirm[32], sae_buf[96];
        mt6639_sae_compute_confirm(&sta->conn_sae, sta->conn_sae.send_confirm, false, confirm);
        uint32_t slen = mt6639_build_80211_sae_confirm(
            sae_buf, sizeof(sae_buf), sta->conn_bssid, sta->mac, ++sta->mgmt_seq_num,
            sta->conn_sae.send_confirm, confirm);
        if (slen > 0u) {
            (void)mt6639_sta_send_mgmt_tx15(ops, arena_va, pci_arena_base, hw, sta, sae_buf, slen, 11u);
        }
        sta->conn_state = MT6639_CONN_SAE_CONFIRM;
        sta->conn_retries = 0u;
        sta->conn_state_ms = now_ms;
        return;
    }

    /* 3c. Transition-mode fallback: AP rejected SAE Commit -> fall back to WPA2-PSK seamlessly */
    if (sta->pending_sae_fallback_wpa2 && sta->conn_state == MT6639_CONN_SAE_COMMIT) {
        sta->pending_sae_fallback_wpa2 = false;
        if (!mt6639_derive_wpa2_pmk(sta->conn_ssid, sta->conn_ssid_len, sta->conn_pass, sta->conn_pass_len, sta->conn_pmk)) {
            sta->conn_last_result = MT6639_JOIN_BAD_KEY;
            mt6639_sta_disconnect(ops, arena_va, pci_arena_base, hw, sta);
            if (cb && cb->on_connect_done) cb->on_connect_done(cb->ctx, MT6639_JOIN_BAD_KEY);
            return;
        }
        sta->conn_use_sae = false;
        sta->conn_use_pmf = false;
        sta->conn_sae_h2e = false;
        sta->conn_sae_can_fallback_wpa2 = false;
        sta->conn_is_wpa2 = true;
        sta->conn_eapol_desc_ver = 2u;
        sta->conn_rsn_ie_len = mt6639_build_wpa2_rsn_ie(sta->conn_rsn_ie, sta->conn_group_cipher);
        uint8_t auth[32];
        uint32_t alen = mt6639_build_80211_auth_req(auth, sizeof(auth), sta->conn_bssid, sta->mac, ++sta->mgmt_seq_num);
        (void)mt6639_sta_send_mgmt_tx15(ops, arena_va, pci_arena_base, hw, sta, auth, alen, 11u);
        sta->conn_state = MT6639_CONN_AUTH_SENT;
        sta->conn_retries = 0u;
        sta->conn_state_ms = now_ms;
        return;
    }

    /* 3d. Auth Resp (Open or SAE Confirm) verified -> STAREC state=1 + send Assoc Req */
    if (sta->pending_send_assoc &&
        (sta->conn_state == MT6639_CONN_AUTH_SENT || sta->conn_state == MT6639_CONN_SAE_CONFIRM)) {
        sta->pending_send_assoc = false;
        uint8_t cmd[384];
        uint32_t clen = mt6639_build_uni_starec_update_sta(
            cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, MT6639_STA_AP_WLAN_IDX,
            1u, false, sta);
        (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);

        uint8_t assoc[512];
        const bool allow_40m  = (sta->conn_granted_channel.sco != 0u || sta->conn_granted_channel.width != 0u);
        const bool allow_80m  = (sta->conn_granted_channel.width >= 1u);
        const bool allow_160m = (sta->conn_granted_channel.width == 2u);
        uint32_t alen = mt6639_build_80211_assoc_req_v7(
            assoc, sizeof(assoc), sta->conn_bssid, sta->mac, ++sta->mgmt_seq_num,
            sta->conn_ssid, sta->conn_ssid_len, sta->conn_band,
            sta->conn_is_wpa2 || sta->conn_use_sae,
            sta->conn_has_ht, sta->conn_has_vht, sta->conn_has_he, sta->conn_has_eht,
            allow_40m, allow_80m, allow_160m, sta->conn_is_qos,
            sta->conn_rsn_ie, sta->conn_rsn_ie_len);
        (void)mt6639_sta_send_mgmt_tx15(ops, arena_va, pci_arena_base, hw, sta, assoc, alen, 0u);
        sta->conn_state = MT6639_CONN_ASSOC_SENT;
        sta->conn_retries = 0u;
        sta->conn_state_ms = now_ms;
        return;
    }

    /* 4. Assoc Resp received -> BSSINFO connected + EDCA + STAREC state=2.
     * Matches Android aisUpdateBssInfoForJOIN -> nicPmIndicateBssConnected -> nicConfigPowerSaveProfile
     * -> aisFsmReleaseCh: on Open links finish PM_ENABLE(0x16) -> POWER_SAVE(CAM) -> CNM CH_ABORT now;
     * on WPA2/WPA3-SAE hold CNM join privilege through 4-Way EAPOL + ADD_KEY_DONE, then enable PM! */
    if (sta->pending_assoc_done && sta->conn_state == MT6639_CONN_ASSOC_SENT) {
        sta->pending_assoc_done = false;
        uint8_t cmd[384];
        uint32_t clen = mt6639_build_uni_bssinfo_connect_sta(
            cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, 0u, sta);
        (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);

        /* Program WMM EDCA parameters (UNI_CMD_ID_EDCA_SET=0x04) when QoS BSS */
        if (sta->conn_is_qos) {
            clen = mt6639_build_uni_edca_set(
                cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, sta->conn_wmm_ac);
            (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);
        }

        clen = mt6639_build_uni_starec_update_sta(
            cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, MT6639_STA_AP_WLAN_IDX,
            2u, false, sta);
        (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);

        if (!sta->conn_is_wpa2 && !sta->conn_use_sae) {
            clen = mt6639_build_uni_bssinfo_pm_enable(
                cmd, sizeof(cmd), mt6639_next_seq(hw), 0u,
                sta->conn_beacon_int, sta->conn_dtim_period);
            (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);
            sta->conn_pm_enabled = true;

            clen = mt6639_build_uni_bssinfo_power_save(
                cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, 0u);
            (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);

            if (sta->conn_cnm_active) {
                clen = mt6639_build_uni_cnm_ch_abort(
                    cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, sta->conn_cnm_token, MT6639_DBDC_BAND_AUTO);
                (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);
                sta->conn_cnm_active = false;
            }

            sta->conn_state = MT6639_CONN_UP;
            sta->conn_last_result = MT6639_JOIN_OK;
            sta->conn_state_ms = now_ms;
            if (cb && cb->on_connect_done) cb->on_connect_done(cb->ctx, MT6639_JOIN_OK);
        } else {
            sta->conn_state = MT6639_CONN_EAPOL_M1;
            sta->conn_state_ms = now_ms;
        }
        return;
    }

    /* 5. EAPOL M2 transmit (unencrypted on TX0) */
    if (sta->pending_eapol_m2) {
        sta->pending_eapol_m2 = false;
        uint8_t eth[14u + 192u];
        memcpy(eth + 0u, sta->conn_bssid, 6u);
        memcpy(eth + 6u, sta->mac, 6u);
        eth[12] = 0x88u;
        eth[13] = 0x8Eu;
        const bool use_cmac = sta->conn_use_sae || sta->conn_eapol_desc_ver == 0u || sta->conn_eapol_desc_ver == 3u;
        size_t m2_len = mt6639_eapol_build_m2_ex(
            eth + 14u, sizeof(eth) - 14u, sta->conn_ptk, sta->conn_replay_ctr,
            sta->conn_snonce, sta->conn_rsn_ie, sta->conn_rsn_ie_len,
            sta->conn_eapol_desc_ver, use_cmac);
        if (m2_len > 0u) {
            if (mt6639_sta_send_eth_internal(
                    ops, arena_va, pci_arena_base, hw, sta, eth, (uint32_t)(14u + m2_len), false) == MT6639_OK) {
                sta->tx_eapol_sent++;
            }
        }
        return;
    }

    /* 6. EAPOL M4 transmit (unencrypted) + Install PTK, GTK & IGTK via STAREC_INSTALL_KEY_V3 -> UP! */
    if (sta->pending_eapol_m4) {
        sta->pending_eapol_m4 = false;
        uint8_t eth[14u + 128u];
        memcpy(eth + 0u, sta->conn_bssid, 6u);
        memcpy(eth + 6u, sta->mac, 6u);
        eth[12] = 0x88u;
        eth[13] = 0x8Eu;
        const bool use_cmac = sta->conn_use_sae || sta->conn_eapol_desc_ver == 0u || sta->conn_eapol_desc_ver == 3u;
        size_t m4_len = mt6639_eapol_build_m4_ex(
            eth + 14u, sizeof(eth) - 14u, sta->conn_ptk, sta->conn_replay_ctr,
            sta->conn_eapol_desc_ver, use_cmac);
        if (m4_len > 0u) {
            if (mt6639_sta_send_eth_internal(
                    ops, arena_va, pci_arena_base, hw, sta, eth, (uint32_t)(14u + m4_len), false) == MT6639_OK) {
                sta->tx_eapol_sent++;
            }
        }

        /* Give hardware sufficient time to emit M4 unencrypted before installing PTK */
        ops->delay_us(ops->ctx, 20000u);

        uint32_t add_key_before = sta->rx6_add_key_done_evts;
        uint8_t cmd[256];
        uint32_t clen = mt6639_build_uni_starec_install_key_v3_ex(
            cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, MT6639_STA_AP_WLAN_IDX,
            true, true, sta->conn_use_pmf, 0u, MT6639_CIPHER_CCMP, sta->conn_bssid,
            sta->conn_ptk + 32u, 16u, NULL, 0u);
        (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);
        sta->conn_ptk_installed = true;

        if (sta->pending_gtk_len >= 16u) {
            uint8_t galg = (sta->pending_gtk_len == 32u) ? MT6639_CIPHER_TKIP : MT6639_CIPHER_CCMP;
            clen = mt6639_build_uni_starec_install_key_v3_ex(
                cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, MT6639_STA_BMC_WLAN_IDX,
                true, false, false, sta->pending_gtk_id, galg, sta->conn_bssid,
                sta->pending_gtk, sta->pending_gtk_len, sta->pending_gtk_rsc, 8u);
            (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);
            sta->conn_gtk_installed = true;
            sta->conn_gtk_id = sta->pending_gtk_id;
        }

        if (sta->pending_igtk_valid) {
            sta->pending_igtk_valid = false;
            clen = mt6639_build_uni_starec_install_key_v3_ex(
                cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, MT6639_STA_BMC_WLAN_IDX,
                true, false, false, sta->pending_igtk_id, MT6639_CIPHER_BIP_CMAC_128, sta->conn_bssid,
                sta->pending_igtk, 16u, sta->pending_igtk_ipn, 6u);
            (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);
            sta->conn_igtk_installed = true;
            sta->conn_igtk_id = sta->pending_igtk_id;
        }

        /* Match Android nic_tx.c:5459 ("Avoid the data frame tx before the add key done"):
         * poll RX6 up to 250 ms (early-exits immediately on receipt) for UNI_EVENT_ID_ADD_KEY_DONE (0x12). */
        for (uint32_t w = 0u; w < 250u && sta->rx6_add_key_done_evts == add_key_before; ++w) {
            mt6639_sta_drain_rx6_nowait(ops, arena_va, pci_arena_base, hw, sta);
            if (sta->rx6_add_key_done_evts > add_key_before) break;
            if (ops->delay_us) ops->delay_us(ops->ctx, 1000u);
        }

        /* Enable BSS PM (0x16), latch CAM (0x15), then release CNM join channel privilege
         * (exact Android nicPmIndicateBssConnected -> nicConfigPowerSaveProfile -> aisFsmReleaseCh). */
        clen = mt6639_build_uni_bssinfo_pm_enable(
            cmd, sizeof(cmd), mt6639_next_seq(hw), 0u,
            sta->conn_beacon_int, sta->conn_dtim_period);
        (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);
        sta->conn_pm_enabled = true;

        clen = mt6639_build_uni_bssinfo_power_save(
            cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, 0u);
        (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);

        if (sta->conn_cnm_active) {
            clen = mt6639_build_uni_cnm_ch_abort(
                cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, sta->conn_cnm_token, MT6639_DBDC_BAND_AUTO);
            (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);
            sta->conn_cnm_active = false;
        }

        sta->conn_state = MT6639_CONN_UP;
        sta->conn_last_result = MT6639_JOIN_OK;
        sta->conn_state_ms = now_ms;
        if (cb && cb->on_connect_done) cb->on_connect_done(cb->ctx, MT6639_JOIN_OK);
        return;
    }

    /* 7. Group Key Handshake M2 (encrypted) + Install rotated GTK / IGTK */
    if (sta->pending_group_m2 && sta->conn_state == MT6639_CONN_UP) {
        sta->pending_group_m2 = false;
        uint8_t eth[14u + 128u];
        memcpy(eth + 0u, sta->conn_bssid, 6u);
        memcpy(eth + 6u, sta->mac, 6u);
        eth[12] = 0x88u;
        eth[13] = 0x8Eu;
        const bool use_cmac = sta->conn_use_sae || sta->conn_eapol_desc_ver == 0u || sta->conn_eapol_desc_ver == 3u;
        size_t g2_len = mt6639_eapol_build_group_m2_ex(
            eth + 14u, sizeof(eth) - 14u, sta->conn_ptk, sta->pending_group_replay,
            sta->conn_eapol_desc_ver, use_cmac);
        if (g2_len > 0u) {
            if (mt6639_sta_send_eth_internal(
                    ops, arena_va, pci_arena_base, hw, sta, eth, (uint32_t)(14u + g2_len), true) == MT6639_OK) {
                sta->tx_eapol_sent++;
            }
        }
        if (sta->pending_gtk_len >= 16u) {
            uint8_t cmd[256];
            uint8_t galg = (sta->pending_gtk_len == 32u) ? MT6639_CIPHER_TKIP : MT6639_CIPHER_CCMP;
            uint32_t clen = mt6639_build_uni_starec_install_key_v3_ex(
                cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, MT6639_STA_BMC_WLAN_IDX,
                true, false, false, sta->pending_gtk_id, galg, sta->conn_bssid,
                sta->pending_gtk, sta->pending_gtk_len, sta->pending_gtk_rsc, 8u);
            (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);
            sta->conn_gtk_installed = true;
            sta->conn_gtk_id = sta->pending_gtk_id;
        }
        if (sta->pending_igtk_valid) {
            sta->pending_igtk_valid = false;
            uint8_t cmd[256];
            uint32_t clen = mt6639_build_uni_starec_install_key_v3_ex(
                cmd, sizeof(cmd), mt6639_next_seq(hw), 0u, MT6639_STA_BMC_WLAN_IDX,
                true, false, false, sta->pending_igtk_id, MT6639_CIPHER_BIP_CMAC_128, sta->conn_bssid,
                sta->pending_igtk, 16u, sta->pending_igtk_ipn, 6u);
            (void)mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, hw, cmd, clen, 500u);
            sta->conn_igtk_installed = true;
            sta->conn_igtk_id = sta->pending_igtk_id;
        }
        return;
    }

    /* 8. Retries and timeouts */
    if (sta->conn_state == MT6639_CONN_SAE_COMMIT && now_ms > sta->conn_state_ms + 400ULL) {
        if (sta->conn_retries < 5u) {
            sta->conn_retries++;
            sta->conn_state_ms = now_ms;
            uint8_t sae_buf[288];
            uint32_t slen = mt6639_build_80211_sae_commit(
                sae_buf, sizeof(sae_buf), sta->conn_bssid, sta->mac, ++sta->mgmt_seq_num,
                sta->conn_sae_h2e, sta->conn_sae.own_scalar_be, sta->conn_sae.own_element_be,
                sta->conn_sae_token_len > 0u ? sta->conn_sae_token : NULL,
                sta->conn_sae_token_len, sta->conn_sae_token_is_ie);
            if (slen > 0u) {
                (void)mt6639_sta_send_mgmt_tx15(ops, arena_va, pci_arena_base, hw, sta, sae_buf, slen, 11u);
            }
        } else {
            sta->conn_last_result = MT6639_JOIN_TIMEOUT;
            mt6639_sta_disconnect(ops, arena_va, pci_arena_base, hw, sta);
            if (cb && cb->on_connect_done) cb->on_connect_done(cb->ctx, MT6639_JOIN_TIMEOUT);
        }
        return;
    }
    if (sta->conn_state == MT6639_CONN_SAE_CONFIRM && now_ms > sta->conn_state_ms + 400ULL) {
        if (sta->conn_retries < 5u) {
            sta->conn_retries++;
            sta->conn_state_ms = now_ms;
            sta->conn_sae.send_confirm++;
            uint8_t confirm[32], sae_buf[96];
            mt6639_sae_compute_confirm(&sta->conn_sae, sta->conn_sae.send_confirm, false, confirm);
            uint32_t slen = mt6639_build_80211_sae_confirm(
                sae_buf, sizeof(sae_buf), sta->conn_bssid, sta->mac, ++sta->mgmt_seq_num,
                sta->conn_sae.send_confirm, confirm);
            if (slen > 0u) {
                (void)mt6639_sta_send_mgmt_tx15(ops, arena_va, pci_arena_base, hw, sta, sae_buf, slen, 11u);
            }
        } else {
            sta->conn_last_result = MT6639_JOIN_TIMEOUT;
            mt6639_sta_disconnect(ops, arena_va, pci_arena_base, hw, sta);
            if (cb && cb->on_connect_done) cb->on_connect_done(cb->ctx, MT6639_JOIN_TIMEOUT);
        }
        return;
    }
    if (sta->conn_state == MT6639_CONN_AUTH_SENT && now_ms > sta->conn_state_ms + 400ULL) {
        if (sta->conn_retries < 5u) {
            sta->conn_retries++;
            sta->conn_state_ms = now_ms;
            uint8_t auth[32];
            uint32_t alen = mt6639_build_80211_auth_req(
                auth, sizeof(auth), sta->conn_bssid, sta->mac, ++sta->mgmt_seq_num);
            (void)mt6639_sta_send_mgmt_tx15(ops, arena_va, pci_arena_base, hw, sta, auth, alen, 11u);
        } else {
            sta->conn_last_result = MT6639_JOIN_TIMEOUT;
            mt6639_sta_disconnect(ops, arena_va, pci_arena_base, hw, sta);
            if (cb && cb->on_connect_done) cb->on_connect_done(cb->ctx, MT6639_JOIN_TIMEOUT);
        }
        return;
    }
    if (sta->conn_state == MT6639_CONN_ASSOC_SENT && now_ms > sta->conn_state_ms + 400ULL) {
        if (sta->conn_retries < 5u) {
            sta->conn_retries++;
            sta->conn_state_ms = now_ms;
            uint8_t assoc[512];
            const bool allow_40m  = (sta->conn_granted_channel.sco != 0u || sta->conn_granted_channel.width != 0u);
            const bool allow_80m  = (sta->conn_granted_channel.width >= 1u);
            const bool allow_160m = (sta->conn_granted_channel.width == 2u);
            uint32_t alen = mt6639_build_80211_assoc_req_v7(
                assoc, sizeof(assoc), sta->conn_bssid, sta->mac, ++sta->mgmt_seq_num,
                sta->conn_ssid, sta->conn_ssid_len, sta->conn_band,
                sta->conn_is_wpa2 || sta->conn_use_sae,
                sta->conn_has_ht, sta->conn_has_vht, sta->conn_has_he, sta->conn_has_eht,
                allow_40m, allow_80m, allow_160m, sta->conn_is_qos,
                sta->conn_rsn_ie, sta->conn_rsn_ie_len);
            (void)mt6639_sta_send_mgmt_tx15(ops, arena_va, pci_arena_base, hw, sta, assoc, alen, 0u);
        } else {
            sta->conn_last_result = MT6639_JOIN_TIMEOUT;
            mt6639_sta_disconnect(ops, arena_va, pci_arena_base, hw, sta);
            if (cb && cb->on_connect_done) cb->on_connect_done(cb->ctx, MT6639_JOIN_TIMEOUT);
        }
        return;
    }
    if ((sta->conn_state == MT6639_CONN_EAPOL_M1 || sta->conn_state == MT6639_CONN_EAPOL_M3) &&
        now_ms > sta->conn_state_ms + 6000ULL) {
        int res = (sta->conn_state == MT6639_CONN_EAPOL_M3) ? MT6639_JOIN_BAD_KEY : MT6639_JOIN_TIMEOUT;
        sta->conn_last_result = res;
        mt6639_sta_disconnect(ops, arena_va, pci_arena_base, hw, sta);
        if (cb && cb->on_connect_done) cb->on_connect_done(cb->ctx, res);
    }
}

/* Drain up to max_pkts from RX4, RX5, RX6, RX7 (batch CIDX commit, zero scratch copy)
 * + service connection state machine. Returns true if SCAN_DONE arrived. */
static inline bool mt6639_sta_poll_rings_cb(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta,
    uint8_t *scratch_buf, uint32_t scratch_cap, uint32_t max_pkts, uint64_t now_ms,
    const Mt6639StaCallbacks *cb)
{
    (void)scratch_buf;
    (void)scratch_cap;
    bool scan_finished = false;
    uint32_t slot = 0u, rx_len = 0u;
    const uint8_t *ptr = NULL;

    uint32_t rx4_n = 0u;
    for (uint32_t i = 0u; i < max_pkts; ++i) {
        if (!mt6639_rx_data_peek(ops, arena_va, hw, 4u, &slot, &ptr, &rx_len)) break;
        if (rx_len <= MT6639_RX_BUF_BYTES) {
            (void)mt6639_sta_ingest_rx_frame_cb(sta, ptr, rx_len, now_ms, cb);
        }
        mt6639_rx_data_rearm(ops, arena_va, pci_arena_base, hw, 4u, slot);
        rx4_n++;
    }
    if (rx4_n > 0u) mt6639_rx_data_commit_cidx(ops, hw, 4u);

    uint32_t rx5_n = 0u;
    for (uint32_t i = 0u; i < max_pkts; ++i) {
        if (!mt6639_rx_data_peek(ops, arena_va, hw, 5u, &slot, &ptr, &rx_len)) break;
        if (rx_len <= MT6639_RX_BUF_BYTES) {
            (void)mt6639_sta_ingest_rx_frame_cb(sta, ptr, rx_len, now_ms, cb);
        }
        mt6639_rx_data_rearm(ops, arena_va, pci_arena_base, hw, 5u, slot);
        rx5_n++;
    }
    if (rx5_n > 0u) mt6639_rx_data_commit_cidx(ops, hw, 5u);

    uint32_t rx6_n = 0u;
    for (uint32_t i = 0u; i < max_pkts * 4u; ++i) {
        if (!mt6639_rx6_peek(ops, arena_va, hw, &slot, &ptr, &rx_len)) break;
        if (rx_len <= MT6639_RX_BUF_BYTES &&
            mt6639_sta_ingest_rx6_pkt_cb(sta, ptr, rx_len, now_ms, cb)) {
            scan_finished = true;
        }
        mt6639_rx6_rearm(ops, arena_va, pci_arena_base, hw, slot);
        rx6_n++;
    }
    if (rx6_n > 0u) mt6639_rx6_commit_cidx(ops, hw);

    /* Drain RX7 (Band 1 TxFreeDone) with a single CIDX commit */
    (void)mt6639_rx7_drain_batch(ops, arena_va, pci_arena_base, hw, max_pkts);

    /* The host may notify wifid of a timeout while the firmware scan is outstanding. */
    bool scan_timed_out = sta->scanning && now_ms - sta->scan_started_ms >= MT6639_SCAN_TIMEOUT_MS;
    if (scan_timed_out) {
        sta->scanning = false;
        sta->scans_timed_out++;
    }

    mt6639_sta_service_conn(ops, arena_va, pci_arena_base, hw, sta, now_ms, scan_finished, cb);
    return scan_finished || scan_timed_out;
}

static inline bool mt6639_sta_poll_rings(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *hw, Mt6639StaState *sta,
    uint8_t *scratch_buf, uint32_t scratch_cap, uint32_t max_pkts, uint64_t now_ms)
{
    return mt6639_sta_poll_rings_cb(
        ops, arena_va, pci_arena_base, hw, sta, scratch_buf, scratch_cap, max_pkts, now_ms, NULL);
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_MT6639_STA_H */
