/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host ASan + UBSan unit tests for XringMt6639Sta.h (Phase 2B-2A + 2B-2B):
 *   - DMASHDL register writes (exact PCIe hal_dmashdl_mt6639.c values)
 *   - UNI_CMD_ID_DEVINFO / BSSINFO / BAND_CONFIG / SCAN_REQ (incl. 5 GHz auto-append)
 *   - Connac3x nic_rxd_v3 RX4/RX5/RX6/RX7 parsing across all GROUP_VLD combinations + HEADER_OFFSET
 *   - Full Open + WPA2-PSK connection state machine (CNM + BSSINFO + STAREC + Auth + Assoc +
 *     EAPOL M1/M2/M3/M4 + RFC 3394 GTK unwrap + INSTALL_KEY_V3 + Deauth link_lost)
 *   - TX0 cut-through Ethernet-II TX (unencrypted & encrypted) + RX HDR_TRAN=1 and 802.11 LLC/SNAP
 */
#include "XringMt6639Sta.h"
#include "wifi/WifiScan.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct MockHw {
    uint8_t *arena;
    bool     rings_ready;
    uint32_t tx15_cmds;
    uint8_t  last_tx15_pkt[1600];
    uint32_t last_tx15_len;
    uint32_t scan_cancel_tx_order;
    uint32_t join_channel_tx_order;
    uint8_t scan_cancel[12];
    uint32_t wsys_cmds;
    uint32_t wsys_cmd_order;
    uint32_t nvram_cmds;
    uint32_t first_nvram_cmd_order;
    uint8_t  nvram_frag0[1556];
    uint32_t nvram_frag0_len;
    uint32_t mbmc_cmds;
    uint32_t mbmc_cmd_order;
    uint8_t  last_mbmc_cmd[64];
    uint32_t last_mbmc_len;
    uint32_t cnm_ch_reqs;
    uint8_t  last_cnm_ch_req_hw_band;
    uint32_t cnm_aborts;
    uint8_t  last_cnm_abort_opt;
    uint8_t  last_cnm_abort_band;
    uint32_t cnm_abort_tx_order;
    uint32_t domain_cmds;
    uint32_t first_domain_cmd_order;
    uint32_t domain_cmd_order;
    uint8_t  last_domain_cmd[712];
    uint32_t last_domain_len;
    uint32_t bss_ops_cnt;
    uint16_t bss_ops_log[16]; /* (cid << 8) | active_flag */
    uint32_t p2p_ops_cnt;
    uint16_t p2p_ops_log[4]; /* (cid << 8) | active_flag */
    uint8_t  last_bssinfo_activate[56];
    uint32_t last_bssinfo_activate_len;
    uint32_t join_rlm_tx_order;
    uint8_t join_rlm[4u + MT6639_BSS_RLM_TAG_BYTES];
    uint8_t  last_bssinfo_connect[256];
    uint32_t last_bssinfo_connect_len;
    uint8_t  last_bssinfo_ps[16];
    uint32_t last_bssinfo_ps_len;
    uint32_t ps_tx_order;
    uint32_t bssinfo_pm_enable_cnt;
    uint32_t pm_enable_tx_order;
    uint8_t  last_bssinfo_pm_enable[16];
    uint8_t  last_bssinfo_pm_enable_opt;
    uint32_t bssinfo_pm_disable_cnt;
    uint8_t  last_bssinfo_pm_disable_opt;
    uint8_t  last_edca_set[64];
    uint32_t last_edca_set_len;
    uint8_t  last_starec_update[256];
    uint32_t last_starec_update_len;
    uint8_t  last_auth_frame[256];
    uint32_t last_auth_frame_len;
    uint8_t  last_assoc_req[512];
    uint32_t last_assoc_req_len;
    uint32_t tx15_key_installs;
    uint8_t  installed_ptk[16];
    uint8_t  installed_ptk_pmf;
    uint8_t  installed_gtk[16];
    uint8_t  installed_gtk_id;
    uint8_t  installed_igtk[16];
    uint8_t  installed_igtk_id;
    uint8_t  installed_igtk_alg;
    uint8_t  installed_igtk_ipn[6];
    uint32_t tx0_pkts;
    uint8_t  last_tx0_txd[32];
    uint8_t  last_tx0_append[32];
    uint8_t  last_tx0_frame[1600];
    uint32_t last_tx0_frame_len;
    uint32_t dmashdl_pkt_max;
    uint32_t dmashdl_refill;
    uint32_t dmashdl_opt;
    uint32_t dmashdl_grp0;
    uint32_t dmashdl_grp15;
    uint32_t rx4_cidx_wr;
    uint32_t rx5_cidx_wr;
    uint32_t rx6_cidx_wr;
    uint32_t rx7_cidx_wr;
} MockHw;

typedef struct MockCbState {
    uint32_t eth_rx_count;
    uint8_t  last_eth_rx[2048];
    uint32_t last_eth_rx_len;
    uint32_t conn_done_count;
    int      last_conn_res;
    uint32_t link_lost_count;
    int      last_link_reason;
} MockCbState;

static void mock_on_eth_rx(void *ctx, const uint8_t *eth, uint32_t len)
{
    MockCbState *c = (MockCbState *)ctx;
    c->eth_rx_count++;
    assert(len <= sizeof(c->last_eth_rx));
    memcpy(c->last_eth_rx, eth, len);
    c->last_eth_rx_len = len;
}

static void mock_on_conn_done(void *ctx, int res)
{
    MockCbState *c = (MockCbState *)ctx;
    c->conn_done_count++;
    c->last_conn_res = res;
}

static void mock_on_link_lost(void *ctx, int reason)
{
    MockCbState *c = (MockCbState *)ctx;
    c->link_lost_count++;
    c->last_link_reason = reason;
}

static uint32_t mock_rd32(void *ctx, uint32_t off)
{
    (void)ctx;
    (void)off;
    return 0u;
}

static void mock_wr32(void *ctx, uint32_t off, uint32_t val)
{
    MockHw *m = (MockHw *)ctx;
    if (off == 0x0D601Cu) m->dmashdl_pkt_max = val;
    else if (off == 0x0D6010u) m->dmashdl_refill = val;
    else if (off == 0x0D6008u) m->dmashdl_opt = val;
    else if (off == 0x0D6020u) m->dmashdl_grp0 = val;
    else if (off == 0x0D605Cu) m->dmashdl_grp15 = val;
    else if (off == 0x0D4548u) m->rx4_cidx_wr = val;
    else if (off == 0x0D4558u) m->rx5_cidx_wr = val;
    else if (off == 0x0D4568u) m->rx6_cidx_wr = val;
    else if (off == 0x0D4578u) m->rx7_cidx_wr = val;
    else if (off == 0x0D43F8u) {
        /* TX15 CIDX kick */
        uint32_t prev = (val + MT6639_TX15_DESC_COUNT - 1u) % MT6639_TX15_DESC_COUNT;
        Mt6639WfdmaDesc *tx15 = (Mt6639WfdmaDesc *)(m->arena + MT6639_OFF_TX15_RING);
        uint32_t len = (tx15[prev].ctrl >> 16u) & 0x3FFFu;
        uint32_t boff = tx15[prev].sdp0 - MT6639_DMA_PCI_BASE;
        if (len <= sizeof(m->last_tx15_pkt)) {
            memcpy(m->last_tx15_pkt, m->arena + boff, len);
            m->last_tx15_len = len;
        }
        uint16_t ucid = mt6639_le16(m->last_tx15_pkt + 34u);
        if (len == 48u + sizeof(m->scan_cancel) && ucid == MT6639_UNI_CMD_ID_SCAN_REQ &&
            mt6639_le16(m->last_tx15_pkt + 52u) == MT6639_UNI_SCAN_TAG_CANCEL) {
            assert(m->last_tx15_pkt[43] == 0x06u);
            memcpy(m->scan_cancel, m->last_tx15_pkt + 48u, sizeof(m->scan_cancel));
            m->scan_cancel_tx_order = m->tx15_cmds + 1u;
        }
        if (len == 76u && ucid == MT6639_UNI_CMD_ID_CNM) {
            m->join_channel_tx_order = m->tx15_cmds + 1u;
            m->cnm_ch_reqs++;
            m->last_cnm_ch_req_hw_band = m->last_tx15_pkt[72];
        }
        if (len == 64u && ucid == MT6639_UNI_CMD_ID_CNM &&
            mt6639_le16(m->last_tx15_pkt + 52u) == MT6639_UNI_CNM_TAG_CH_PRIVILEGE_ABORT) {
            m->cnm_aborts++;
            m->last_cnm_abort_opt = m->last_tx15_pkt[43];
            m->last_cnm_abort_band = m->last_tx15_pkt[58];
            m->cnm_abort_tx_order = m->tx15_cmds + 1u;
        }
        if (len == 64u && ucid == MT6639_UNI_CMD_ID_WSYS_CONFIG) {
            m->wsys_cmds++;
            m->wsys_cmd_order = m->tx15_cmds + 1u;
            assert((m->last_tx15_pkt[43] & MT6639_UNI_CMD_OPT_ACK) != 0u);
            assert(mt6639_le16(m->last_tx15_pkt + 52u) == MT6639_UNI_WSYS_TAG_FW_BASIC_CONFIG);
        }
        if (len == 1556u && ucid == MT6639_UNI_CMD_ID_NVRAM_SETTINGS) {
            assert(m->last_tx15_pkt[43] == 0x06u); /* unified SET with no response requested */
            assert(mt6639_le16(m->last_tx15_pkt + 52u) == MT6639_UNI_NVRAM_TAG_FRAGMENT);
            assert(mt6639_le16(m->last_tx15_pkt + 54u) == 1504u);
            if (m->nvram_cmds == 0u) {
                m->first_nvram_cmd_order = m->tx15_cmds + 1u;
                memcpy(m->nvram_frag0, m->last_tx15_pkt, len);
                m->nvram_frag0_len = len;
            }
            m->nvram_cmds++;
        }
        if (ucid == MT6639_UNI_CMD_ID_MBMC) {
            assert(len == 60u);
            m->mbmc_cmds++;
            m->mbmc_cmd_order = m->tx15_cmds + 1u;
            memcpy(m->last_mbmc_cmd, m->last_tx15_pkt, len);
            m->last_mbmc_len = len;
            /* Simulate firmware async UNI_EVENT_ID_MBMC (SWITCH_DONE) on RX6 slot 0 */
            uint8_t mbmc_done[56] = {0};
            mt6639_put_le32(mbmc_done, (uint32_t)sizeof(mbmc_done) | (0x3800u << 16u));
            mt6639_put_le16(mbmc_done + 32u, (uint16_t)(sizeof(mbmc_done) - 32u));
            mt6639_put_le16(mbmc_done + 34u, 0x3800u);
            mbmc_done[36] = MT6639_UNI_EVENT_ID_MBMC;
            mbmc_done[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
            mt6639_put_le16(mbmc_done + 48u, MT6639_UNI_EVT_MBMC_TAG_SWITCH_DONE);
            mt6639_put_le16(mbmc_done + 50u, 8u);
            mbmc_done[52] = 1u;
            mbmc_done[53] = 0x01u;
            mt6639_put_le16(mbmc_done + 54u, 0x0003u);
            uint32_t boff0 = MT6639_OFF_RX6_BUFS;
            memcpy(m->arena + boff0, mbmc_done, sizeof(mbmc_done));
            Mt6639WfdmaDesc *rx6 = (Mt6639WfdmaDesc *)(m->arena + MT6639_OFF_RX6_RING);
            rx6[0].sdp0 = MT6639_DMA_PCI_BASE + boff0;
            rx6[0].ctrl = (1u << 31u) | (1u << 30u) | ((uint32_t)sizeof(mbmc_done) << 16u);
        }
        if (len <= sizeof(m->last_domain_cmd) && ucid == MT6639_UNI_CMD_ID_SET_DOMAIN_INFO) {
            if (m->domain_cmds++ == 0u) {
                m->first_domain_cmd_order = m->tx15_cmds + 1u;
            } else {
                assert(m->last_domain_len == len);
                assert(memcmp(m->last_domain_cmd + 48u, m->last_tx15_pkt + 48u, len - 48u) == 0);
            }
            memcpy(m->last_domain_cmd, m->last_tx15_pkt, len);
            m->last_domain_len = len;
            m->domain_cmd_order = m->tx15_cmds + 1u;
            assert((m->last_tx15_pkt[43] & MT6639_UNI_CMD_OPT_ACK) != 0u);
        }
        bool devinfo = len == 48u + 16u && ucid == MT6639_UNI_CMD_ID_DEVINFO;
        bool bss_activate = len == 48u + sizeof(m->last_bssinfo_activate) && ucid == MT6639_UNI_CMD_ID_BSSINFO;
        if (devinfo || bss_activate) {
            const uint8_t *p = m->last_tx15_pkt + 48u;
            uint16_t operation = (uint16_t)((ucid << 8u) | p[8]);
            assert(m->last_tx15_pkt[43] == 0x06u); /* gen4m BSS_ACTIVATE_CTRL: SET, fgNeedResp=false */
            if (p[0] == 4u) {
                const uint8_t p2p_mac[6] = { 0x02u, 0x66u, 0x39u, 0x81u, 0x54u, 0x00u };
                const uint8_t zero_mac[6] = {0};
                assert(m->p2p_ops_cnt < 4u);
                assert(m->tx15_cmds == 26u + m->p2p_ops_cnt);
                m->p2p_ops_log[m->p2p_ops_cnt++] = operation;
                if (devinfo) {
                    assert(p[1] == 0xFEu && p[9] == 0u);
                    assert(memcmp(p + 10u, p[8] ? p2p_mac : zero_mac, sizeof(p2p_mac)) == 0);
                } else {
                    assert(p[9] == 4u && p[10] == 4u && p[11] == 0xFFu);
                    assert(mt6639_le32(p + 12u) == 0x00020000u);
                    assert(p[16] == 1u && p[17] == 3u);
                    assert(memcmp(p + 18u, p2p_mac, sizeof(p2p_mac)) == 0);
                    assert(mt6639_le16(p + 24u) == 0u && p[29] == 0x3Cu);
                    assert(mt6639_le16(p + 32u) == 2u && p[34] == 0u && p[35] == 0u);
                    assert(p[40] == 0xFFu && p[41] == 36u);
                    assert(memcmp(p + 42u, p2p_mac, sizeof(p2p_mac)) == 0);
                }
            } else {
                assert(p[0] == 0u);
                if (m->bss_ops_cnt < 16u) m->bss_ops_log[m->bss_ops_cnt++] = operation;
                if (bss_activate) {
                    memcpy(m->last_bssinfo_activate, p, sizeof(m->last_bssinfo_activate));
                    m->last_bssinfo_activate_len = sizeof(m->last_bssinfo_activate);
                }
            }
        }
        if (len == 48u + sizeof(m->join_rlm) && ucid == MT6639_UNI_CMD_ID_BSSINFO) {
            assert(m->last_tx15_pkt[43] == 0x06u);
            memcpy(m->join_rlm, m->last_tx15_pkt + 48u, sizeof(m->join_rlm));
            m->join_rlm_tx_order = m->tx15_cmds + 1u;
        }
        if (len == 48u + 12u && ucid == MT6639_UNI_CMD_ID_BSSINFO &&
            mt6639_le16(m->last_tx15_pkt + 48u + 4u) == MT6639_UNI_BSSINFO_TAG_POWER_SAVE) {
            memcpy(m->last_bssinfo_ps, m->last_tx15_pkt + 48u, 12u);
            m->last_bssinfo_ps_len = 12u;
            m->ps_tx_order = m->tx15_cmds + 1u;
        }
        if (len == 48u + 16u && ucid == MT6639_UNI_CMD_ID_BSSINFO &&
            mt6639_le16(m->last_tx15_pkt + 48u + 4u) == MT6639_UNI_BSSINFO_TAG_PM_ENABLE) {
            memcpy(m->last_bssinfo_pm_enable, m->last_tx15_pkt + 48u, 16u);
            m->last_bssinfo_pm_enable_opt = m->last_tx15_pkt[43];
            m->bssinfo_pm_enable_cnt++;
            m->pm_enable_tx_order = m->tx15_cmds + 1u;
        }
        if (len == 48u + 8u && ucid == MT6639_UNI_CMD_ID_BSSINFO &&
            mt6639_le16(m->last_tx15_pkt + 48u + 4u) == MT6639_UNI_BSSINFO_TAG_PM_DISABLE) {
            assert(mt6639_le16(m->last_tx15_pkt + 48u + 6u) == 4u);
            m->last_bssinfo_pm_disable_opt = m->last_tx15_pkt[43];
            m->bssinfo_pm_disable_cnt++;
        }
        if (len == 48u + 52u && ucid == MT6639_UNI_CMD_ID_EDCA_SET) {
            memcpy(m->last_edca_set, m->last_tx15_pkt + 48u, 52u);
            m->last_edca_set_len = 52u;
        }
        if (len >= 48u + 132u && len <= 48u + sizeof(m->last_bssinfo_connect) && ucid == MT6639_UNI_CMD_ID_BSSINFO) {
            memcpy(m->last_bssinfo_connect, m->last_tx15_pkt + 48u, len - 48u);
            m->last_bssinfo_connect_len = len - 48u;
        }
        if (len >= 48u + 72u && len <= 48u + sizeof(m->last_starec_update) && ucid == 0x03u &&
            mt6639_le16(m->last_tx15_pkt + 48u + 8u) == MT6639_UNI_STAREC_TAG_BASIC) {
            memcpy(m->last_starec_update, m->last_tx15_pkt + 48u, len - 48u);
            m->last_starec_update_len = len - 48u;
        }
        if (len >= 32u + 30u && len <= 32u + sizeof(m->last_auth_frame) &&
            mt6639_le16(m->last_tx15_pkt + 32u) == 0x00B0u &&
            ((mt6639_le32(m->last_tx15_pkt + 4u) >> 14u) & 3u) == MT6639_TXD_HDR_FMT_80211_NORMAL) {
            memcpy(m->last_auth_frame, m->last_tx15_pkt + 32u, len - 32u);
            m->last_auth_frame_len = len - 32u;
        }
        if (len >= 32u + 28u && len <= 32u + sizeof(m->last_assoc_req) &&
            mt6639_le16(m->last_tx15_pkt + 32u) == 0x0000u &&
            ((mt6639_le32(m->last_tx15_pkt + 4u) >> 14u) & 3u) == MT6639_TXD_HDR_FMT_80211_NORMAL) {
            memcpy(m->last_assoc_req, m->last_tx15_pkt + 32u, len - 32u);
            m->last_assoc_req_len = len - 32u;
        }
        /* Capture INSTALL_KEY_V3 commands for verification */
        if (len >= 48u + 8u + 68u &&
            mt6639_le16(m->arena + boff + 34u) == MT6639_UNI_CMD_ID_STAREC &&
            mt6639_le16(m->arena + boff + 48u + 8u) == MT6639_UNI_STAREC_TAG_INSTALL_KEY_V3) {
            const uint8_t *t = m->arena + boff + 48u + 8u;
            if (t[4] == 1u) { /* ADD */
                m->tx15_key_installs++;
                if (t[6] == 1u) { /* Pairwise PTK */
                    memcpy(m->installed_ptk, t + 20u, 16u);
                    m->installed_ptk_pmf = t[19];
                    /* Simulate firmware UNI_EVENT_ID_ADD_KEY_DONE (0x12) on next RX6 slot */
                    uint32_t rslot = (m->rx6_cidx_wr + 1u) % MT6639_RX6_DESC_COUNT;
                    uint8_t ak_evt[52] = {0};
                    mt6639_put_le32(ak_evt, (uint32_t)sizeof(ak_evt) | (0x3800u << 16u));
                    mt6639_put_le16(ak_evt + 32u, (uint16_t)(sizeof(ak_evt) - 32u));
                    mt6639_put_le16(ak_evt + 34u, 0x3800u);
                    ak_evt[36] = MT6639_UNI_EVENT_ID_ADD_KEY_DONE;
                    ak_evt[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
                    uint32_t rboff = MT6639_OFF_RX6_BUFS + rslot * MT6639_RX_BUF_BYTES;
                    memcpy(m->arena + rboff, ak_evt, sizeof(ak_evt));
                    Mt6639WfdmaDesc *rx6 = (Mt6639WfdmaDesc *)(m->arena + MT6639_OFF_RX6_RING);
                    rx6[rslot].sdp0 = MT6639_DMA_PCI_BASE + rboff;
                    rx6[rslot].ctrl = (1u << 31u) | (1u << 30u) | ((uint32_t)sizeof(ak_evt) << 16u);
                } else if (t[15] == MT6639_CIPHER_BIP_CMAC_128) { /* Group IGTK */
                    memcpy(m->installed_igtk, t + 20u, 16u);
                    m->installed_igtk_id = t[16];
                    m->installed_igtk_alg = t[15];
                    memcpy(m->installed_igtk_ipn, t + 52u, 6u);
                } else { /* Group GTK */
                    memcpy(m->installed_gtk, t + 20u, 16u);
                    m->installed_gtk_id = t[16];
                }
            }
        }
        tx15[prev].ctrl |= (1u << 31u);
        m->tx15_cmds++;
    } else if (off == 0x0D4308u) {
        if (!m->rings_ready) return;
        /* TX0 CIDX kick */
        uint32_t prev = (val + MT6639_TX0_DESC_COUNT - 1u) % MT6639_TX0_DESC_COUNT;
        Mt6639WfdmaDesc *tx0 = (Mt6639WfdmaDesc *)(m->arena + MT6639_OFF_TX0_RING);
        uint32_t dmad_len = (tx0[prev].ctrl >> 16u) & 0x3FFFu;
        assert(dmad_len == 64u);
        uint32_t boff = tx0[prev].sdp0 - MT6639_DMA_PCI_BASE;
        memcpy(m->last_tx0_txd, m->arena + boff, 32u);
        memcpy(m->last_tx0_append, m->arena + boff + 32u, 32u);
        uint32_t ptr0 = mt6639_le32(m->last_tx0_append + 8u);
        uint16_t len0 = mt6639_le16(m->last_tx0_append + 12u);
        assert((len0 & 0x8000u) != 0u);
        uint32_t flen = (uint32_t)(len0 & 0x0FFFu);
        assert(ptr0 == tx0[prev].sdp0 + 64u);
        assert(flen <= sizeof(m->last_tx0_frame));
        memcpy(m->last_tx0_frame, m->arena + (ptr0 - MT6639_DMA_PCI_BASE), flen);
        m->last_tx0_frame_len = flen;
        tx0[prev].ctrl |= (1u << 31u);
        m->tx0_pkts++;
    }
}

static void mock_delay(void *ctx, uint32_t us) { (void)ctx; (void)us; }
static void mock_flush(void *ctx, uint32_t off, uint32_t len)
{
    (void)ctx;
    assert(off + len <= MT6639_DMA_ARENA_BYTES);
}

static uint32_t build_mock_rxd_beacon(
    uint8_t *out, size_t cap, uint8_t fsub,
    uint8_t group_vld, uint8_t hdr_off_words, uint8_t rxd_ch, uint8_t rcpi0,
    const uint8_t bssid[6], const char *ssid, uint8_t ds_ch,
    bool wpa2, bool wpa3, bool wpa1, uint16_t extra_vendor_pad)
{
    memset(out, 0, cap);
    uint32_t off = MT6639_RXD_SIZE;
    if (group_vld & MT6639_RXD_GROUP4_VALID) off += 16u;
    if (group_vld & MT6639_RXD_GROUP1_VALID) off += 16u;
    if (group_vld & MT6639_RXD_GROUP2_VALID) off += 16u;
    if (group_vld & MT6639_RXD_GROUP3_VALID) {
        mt6639_put_le32(out + off + 12u, (uint32_t)rcpi0);
        off += 16u;
    }
    if (group_vld & MT6639_RXD_GROUP5_VALID) off += 96u;
    off += (uint32_t)hdr_off_words * 2u;

    uint32_t fpos = off;
    uint16_t fc = (uint16_t)((uint16_t)fsub << 4u);
    mt6639_put_le16(out + fpos + 0u, fc);
    memset(out + fpos + 4u, 0xFF, 6u);
    memcpy(out + fpos + 10u, bssid, 6u);
    memcpy(out + fpos + 16u, bssid, 6u);
    mt6639_put_le16(out + fpos + 32u, 100u);
    uint16_t caps = 0x0401u | ((wpa2 || wpa1) ? (1u << 4u) : 0u);
    mt6639_put_le16(out + fpos + 34u, caps);
    fpos += 36u;

    size_t slen = ssid ? strlen(ssid) : 0u;
    out[fpos++] = 0u;
    out[fpos++] = (uint8_t)slen;
    if (slen > 0u) {
        memcpy(out + fpos, ssid, slen);
        fpos += (uint32_t)slen;
    }

    if (ds_ch >= 1u && ds_ch <= 14u) {
        out[fpos++] = 3u;
        out[fpos++] = 1u;
        out[fpos++] = ds_ch;
    } else if (ds_ch >= 36u) {
        out[fpos++] = 61u;
        out[fpos++] = 22u;
        out[fpos] = ds_ch;
        fpos += 22u;
    }

    if (wpa2 || wpa3) {
        static const uint8_t rsn_wpa2[] = {
            0x01, 0x00,
            0x00, 0x0F, 0xAC, 0x04,
            0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04,
            0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02
        };
        uint8_t rsn[sizeof(rsn_wpa2)];
        memcpy(rsn, rsn_wpa2, sizeof(rsn));
        if (wpa3) rsn[sizeof(rsn) - 1u] = 0x08u; /* SAE only */
        out[fpos++] = 48u;
        out[fpos++] = (uint8_t)sizeof(rsn);
        memcpy(out + fpos, rsn, sizeof(rsn));
        fpos += (uint32_t)sizeof(rsn);
    }

    if (wpa1) {
        static const uint8_t v_wpa[] = { 0x00, 0x50, 0xF2, 0x01, 0x01, 0x00 };
        out[fpos++] = 221u;
        out[fpos++] = (uint8_t)sizeof(v_wpa);
        memcpy(out + fpos, v_wpa, sizeof(v_wpa));
        fpos += (uint32_t)sizeof(v_wpa);
    }

    if (extra_vendor_pad > 0u) {
        uint16_t rem = extra_vendor_pad;
        while (rem >= 4u) {
            uint8_t chunk = (rem > 200u) ? 200u : (uint8_t)(rem - 2u);
            out[fpos++] = 221u;
            out[fpos++] = chunk;
            memset(out + fpos, 0x5Au, chunk);
            fpos += chunk;
            rem = (uint16_t)(rem - (2u + chunk));
        }
    }

    uint32_t dw0 = (fpos & 0xFFFFu) | (MT6639_RX_PKT_TYPE_NORMAL_RX << 27u);
    uint32_t dw1 = ((uint32_t)group_vld << 16u);
    uint32_t dw2 = ((uint32_t)(hdr_off_words & 7u) << 13u);
    uint32_t dw3 = ((uint32_t)rxd_ch << 8u);
    mt6639_put_le32(out + 0u, dw0);
    mt6639_put_le32(out + 4u, dw1);
    mt6639_put_le32(out + 8u, dw2);
    mt6639_put_le32(out + 12u, dw3);
    assert(fpos <= cap);
    return fpos;
}

static uint32_t build_mock_rxd_raw_frame(
    uint8_t *out, size_t cap, bool hdr_tran, const uint8_t *payload, uint32_t plen)
{
    assert(32u + plen <= cap);
    memset(out, 0, 32u);
    uint32_t total = 32u + plen;
    uint32_t dw0 = (total & 0xFFFFu) | (MT6639_RX_PKT_TYPE_NORMAL_RX << 27u);
    uint32_t dw2 = hdr_tran ? (1u << 7u) : 0u;
    mt6639_put_le32(out + 0u, dw0);
    mt6639_put_le32(out + 8u, dw2);
    memcpy(out + 32u, payload, plen);
    return total;
}

static void inject_rx_desc(uint8_t *arena, uint32_t ring_off, uint32_t bufs_off, uint32_t slot,
                           const uint8_t *pkt, uint32_t pkt_len)
{
    uint32_t boff = bufs_off + slot * MT6639_RX_BUF_BYTES;
    memcpy(arena + boff, pkt, pkt_len);
    Mt6639WfdmaDesc *ring = (Mt6639WfdmaDesc *)(arena + ring_off);
    ring[slot].sdp0 = MT6639_DMA_PCI_BASE + boff;
    ring[slot].ctrl = (1u << 31u) | (1u << 30u) | ((pkt_len & 0x3FFFu) << 16u);
}

static void inject_cnm_grant(uint8_t *arena, const Mt6639State *hw,
                             const Mt6639StaState *sta, uint8_t token, uint8_t hw_band)
{
    uint8_t evt[68] = {0};
    mt6639_put_le32(evt, (uint32_t)sizeof(evt) | (0x3800u << 16u));
    mt6639_put_le16(evt + 32u, (uint16_t)(sizeof(evt) - 32u));
    mt6639_put_le16(evt + 34u, 0x3800u);
    evt[36] = 0x27u;
    evt[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    mt6639_put_le16(evt + 50u, 20u);
    evt[53] = token;
    evt[55] = sta->conn_channel;
    evt[57] = sta->conn_band;
    evt[62] = hw_band;
    mt6639_put_le32(evt + 64u, 3500u);
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS,
                   hw->rx6_next, evt, sizeof(evt));
}

/* Simple AES-128 Key Wrap (RFC 3394) for mock AP to wrap GTK into EAPOL M3 */
static void test_aes128_enc_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    static const uint8_t sbox[256] = {
        0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
        0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
        0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
        0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
        0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
        0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
        0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
        0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
        0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
        0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
        0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
        0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
        0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
        0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
        0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
        0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
    };
    uint8_t rk[176];
    mt6639_aes128_expand_key(key, rk);
    uint8_t s[16];
    for (int i = 0; i < 16; ++i) s[i] = (uint8_t)(in[i] ^ rk[i]);
    for (int r = 1; r <= 10; ++r) {
        uint8_t t[16];
        for (int i = 0; i < 16; ++i) s[i] = sbox[s[i]];
        t[0]=s[0]; t[4]=s[4]; t[8]=s[8];   t[12]=s[12];
        t[1]=s[5]; t[5]=s[9]; t[9]=s[13];  t[13]=s[1];
        t[2]=s[10];t[6]=s[14];t[10]=s[2];  t[14]=s[6];
        t[3]=s[15];t[7]=s[3]; t[11]=s[7];  t[15]=s[11];
        memcpy(s, t, 16u);
        if (r < 10) {
            for (int c = 0; c < 4; ++c) {
                uint8_t *col = s + c * 4;
                uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                col[0] = (uint8_t)(mt6639_gf_mul(a0, 2) ^ mt6639_gf_mul(a1, 3) ^ a2 ^ a3);
                col[1] = (uint8_t)(a0 ^ mt6639_gf_mul(a1, 2) ^ mt6639_gf_mul(a2, 3) ^ a3);
                col[2] = (uint8_t)(a0 ^ a1 ^ mt6639_gf_mul(a2, 2) ^ mt6639_gf_mul(a3, 3));
                col[3] = (uint8_t)(mt6639_gf_mul(a0, 3) ^ a1 ^ a2 ^ mt6639_gf_mul(a3, 2));
            }
        }
        for (int i = 0; i < 16; ++i) s[i] ^= rk[r * 16 + i];
    }
    memcpy(out, s, 16u);
}

static void test_aes_key_wrap(const uint8_t kek[16], const uint8_t *plain, size_t n_blocks, uint8_t *out)
{
    uint8_t a[8];
    memset(a, 0xA6, 8u);
    memcpy(out + 8u, plain, n_blocks * 8u);
    for (uint32_t j = 0u; j < 6u; ++j) {
        for (uint32_t i = 1u; i <= (uint32_t)n_blocks; ++i) {
            uint8_t inb[16], b[16];
            memcpy(inb, a, 8u);
            memcpy(inb + 8u, out + i * 8u, 8u);
            test_aes128_enc_block(kek, inb, b);
            uint64_t t = (uint64_t)n_blocks * (uint64_t)j + (uint64_t)i;
            memcpy(a, b, 8u);
            for (int k = 0; k < 8; ++k) a[7 - k] ^= (uint8_t)((t >> (8u * (unsigned)k)) & 0xFFu);
            memcpy(out + i * 8u, b + 8u, 8u);
        }
    }
    memcpy(out, a, 8u);
}

static const uint8_t *find_tlv(const uint8_t *buf, uint32_t len, uint32_t start_off, uint16_t want_tag, uint16_t *out_len)
{
    uint32_t off = start_off;
    while (off + 4u <= len) {
        uint16_t tag = mt6639_le16(buf + off);
        uint16_t tlen = mt6639_le16(buf + off + 2u);
        if (tlen < 4u || off + tlen > len) return NULL;
        if (tag == want_tag) {
            if (out_len) *out_len = tlen;
            return buf + off;
        }
        off += tlen;
    }
    return NULL;
}

static void assert_starec_update(
    const MockHw *m, const uint8_t bssid[6], uint8_t sta_state, uint16_t aid, uint16_t extra_info,
    uint8_t band)
{
    const uint8_t *payload = m->last_starec_update;
    uint16_t tlen = 0u;
    const uint8_t *basic = find_tlv(payload, m->last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_BASIC, &tlen);
    assert(basic && tlen == 20u);
    const uint8_t *state = find_tlv(payload, m->last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_STATE_CHANGED, &tlen);
    assert(state && tlen == 16u);
    const uint8_t *phy = find_tlv(payload, m->last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_PHY_INFO, &tlen);
    assert(phy && tlen == 12u);
    const uint8_t *ra = find_tlv(payload, m->last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_RA, &tlen);
    assert(ra && tlen == 16u);
    assert(basic < state && state < phy && phy < ra);
    assert(payload[0] == 0u && payload[1] == MT6639_STA_AP_WLAN_IDX); /* BSS index and AP WCID=2 */
    assert(basic[8] == 1u); /* BASIC.ucConnectionState = STATE_CONNECTED */
    assert(mt6639_le16(basic + 10u) == aid);
    assert(memcmp(basic + 12u, bssid, 6u) == 0);
    assert(mt6639_le16(basic + 18u) == extra_info);
    assert(state[4] == sta_state); /* STATE_CHANGED.ucStaState */
    assert(mt6639_le16(phy + 4u) == ((band == MT6639_BAND_5G) ? MT6639_RATE_SET_BASIC_5G : MT6639_RATE_SET_BASIC_2G4));
    assert(phy[8] == 3u); /* PHY_INFO.ucRtsPolicy = RTS_POLICY_LEGACY */
    assert(mt6639_le16(ra + 4u) == ((band == MT6639_BAND_5G) ? MT6639_RATE_SET_OP_5G : MT6639_RATE_SET_OP_2G4));
    assert(ra[6] == 0xFFu);
}

static void test_join_channel_geometry(void)
{
    Mt6639BssEntry entry = {0};
    uint8_t cmd[76];
    const uint8_t ies[31] = {61u, 22u, 153u, 7u,
                             [24] = 192u, 5u, 1u, 155u, 0u};
    memcpy(entry.ie, ies, sizeof(ies));
    entry.ie_len = sizeof(ies);
    entry.channel = 153u;
    entry.band = MT6639_BAND_5G;
    Mt6639JoinChannel channel = mt6639_bss_join_channel(&entry);
    assert(channel.width == 1u && channel.sco == 3u && channel.center1 == 155u);
    assert(mt6639_build_uni_cnm_ch_req(cmd, sizeof(cmd), 51u, 0u, 1u, entry.band,
                                      entry.channel, MT6639_DBDC_BAND_AUTO, channel,
                                      MT6639_JOIN_CHANNEL_INTERVAL_MS) == sizeof(cmd));
    assert(cmd[43] == (MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY));
    assert(cmd[58] == 153u && cmd[59] == 3u && cmd[61] == 1u && cmd[62] == 155u);
    assert(cmd[63] == 0u && cmd[64] == 1u && cmd[65] == 155u && cmd[66] == 0u);

    entry.ie[28] = 171u; /* Second segment signifies a different VHT mode. */
    channel = mt6639_bss_join_channel(&entry);
    assert(channel.width == 0u && channel.sco == 0u && channel.center1 == 153u);
    entry.ie[28] = 0u;
    entry.ie[27] = 154u; /* Invalid primary and center relationship. */
    channel = mt6639_bss_join_channel(&entry);
    assert(channel.width == 0u && channel.sco == 0u && channel.center1 == 153u);
    entry.ie[27] = 155u;
    entry.ie_len--;
    channel = mt6639_bss_join_channel(&entry);
    assert(channel.width == 0u && channel.sco == 0u && channel.center1 == 153u);

    entry.ie_len = sizeof(ies);
    entry.channel = entry.ie[2] = 44u;
    entry.ie[3] = 5u; /* HT40, secondary above. */
    entry.ie[26] = 0u; /* VHT advertises 20/40 MHz operation. */
    entry.ie[27] = 46u;
    channel = mt6639_bss_join_channel(&entry);
    assert(channel.width == 0u && channel.sco == 1u && channel.center1 == 46u);
    assert(mt6639_build_uni_cnm_ch_req(cmd, sizeof(cmd), 52u, 0u, 1u, entry.band,
                                      entry.channel, MT6639_DBDC_BAND_AUTO, channel,
                                      MT6639_JOIN_CHANNEL_INTERVAL_MS) == sizeof(cmd));
    assert(cmd[58] == 44u && cmd[59] == 1u && cmd[61] == 0u && cmd[62] == 46u);
    assert(cmd[63] == 0u && cmd[64] == 0u && cmd[65] == 46u && cmd[66] == 0u);

    entry.ie_len = 24u; /* HT-only BSS. */
    entry.channel = entry.ie[2] = 48u;
    channel = mt6639_bss_join_channel(&entry);
    assert(channel.width == 0u && channel.sco == 0u && channel.center1 == 48u);
    entry.ie[3] = 7u; /* HT40, secondary below. */
    channel = mt6639_bss_join_channel(&entry);
    assert(channel.width == 0u && channel.sco == 3u && channel.center1 == 46u);

    /* 160 MHz AP (e.g. ZTE_2F31B7_5G ch44, vht[0]=1, center0=42, center1=50) -> primary 80 MHz (width=1, center1=42)
     * to avoid MT6639 ROM assert (0x0080dcac) on CNM CH_REQ width=2 while preserving full EHT80 Wi-Fi 7! */
    entry.ie_len = sizeof(ies);
    entry.channel = entry.ie[2] = 44u;
    entry.ie[3] = 5u; /* HT40+, secondary above */
    entry.ie[26] = 1u; /* VHT80/160 */
    entry.ie[27] = 42u; /* primary 80 MHz center */
    entry.ie[28] = 50u; /* 160 MHz center (|50 - 42| == 8) */
    channel = mt6639_bss_join_channel(&entry);
    assert(channel.width == 1u && channel.sco == 1u && channel.center1 == 42u);
}

static void test_v66_phy_txd_wifi56(void)
{
    /* 1. Exact PHY_TYPE_BIT -> WMODE mapping (matching gen4m nicUniCmdBssInfoPhyMode) */
    assert(mt6639_phy_type_to_wmode(MT6639_PHY_TYPE_BIT_OFDM) == MT6639_WMODE_A);
    assert(mt6639_phy_type_to_wmode(MT6639_PHY_TYPE_BIT_OFDM | MT6639_PHY_TYPE_BIT_HT) ==
           (MT6639_WMODE_A | MT6639_WMODE_GN | MT6639_WMODE_AN));
    assert(mt6639_phy_type_to_wmode(MT6639_PHY_TYPE_BIT_OFDM | MT6639_PHY_TYPE_BIT_HT | MT6639_PHY_TYPE_BIT_VHT) ==
           (MT6639_WMODE_A | MT6639_WMODE_GN | MT6639_WMODE_AN | MT6639_WMODE_AC));
    uint16_t wm_ax = mt6639_phy_type_to_wmode(
        MT6639_PHY_TYPE_BIT_OFDM | MT6639_PHY_TYPE_BIT_HT | MT6639_PHY_TYPE_BIT_VHT | MT6639_PHY_TYPE_BIT_HE);
    assert((wm_ax & 0xFFu) == (MT6639_WMODE_A | MT6639_WMODE_GN | MT6639_WMODE_AN | MT6639_WMODE_AC |
                               MT6639_WMODE_AX_24G | MT6639_WMODE_AX_5G));
    assert(((wm_ax >> 8u) & 0xFFu) == 0x01u); /* WMODE_AX_6G only; NEVER spurious WMODE_BE_*! */

    /* 2. Critical control frames (DHCP/ARP/EAPOL) MUST set FIXED_RATE + BA_DISABLE + VTA=0 */
    uint8_t txd[32];
    mt6639_compose_txd_v3_eth_band(txd, 342u, 2u, 1u, MT6639_BAND_5G, 0u, true, true, true);
    assert((mt6639_le32(txd + 4u) & (1u << 31u)) != 0u);  /* FIXED_RATE = 1 */
    assert((mt6639_le32(txd + 12u) & (1u << 1u)) != 0u);  /* PROTECTED = 1 */
    assert((mt6639_le32(txd + 12u) & (1u << 28u)) != 0u); /* BA_DISABLE = 1 */
    assert(((mt6639_le32(txd + 24u) >> 16u) & 0x3Fu) == MT6639_TXD_FIXED_RATE_OFDM_6M_SPE);
    assert(((mt6639_le32(txd + 24u) >> 22u) & 0xFu) == MT6639_TXD_FR_BW_20M);
    assert((mt6639_le32(txd + 24u) & (1u << 28u)) == 0u); /* VTA = 0 when FIXED_RATE = 1 */

    mt6639_compose_txd_v3_eth_band(txd, 60u, 2u, 0u, MT6639_BAND_2G4, 0u, true, true, true);
    assert((mt6639_le32(txd + 4u) & (1u << 31u)) != 0u);
    assert(((mt6639_le32(txd + 24u) >> 16u) & 0x3Fu) == MT6639_TXD_FIXED_RATE_CCK_1M_SPE);
    assert((mt6639_le32(txd + 24u) & (1u << 28u)) == 0u);

    /* Normal data frame MUST keep FIXED_RATE=0, BA_DISABLE=0, VTA=1 */
    mt6639_compose_txd_v3_eth_band(txd, 1500u, 2u, 1u, MT6639_BAND_5G, 0u, true, true, false);
    assert((mt6639_le32(txd + 4u) & (1u << 31u)) == 0u);
    assert((mt6639_le32(txd + 12u) & (1u << 28u)) == 0u);
    assert((mt6639_le32(txd + 24u) & (1u << 28u)) != 0u);

    /* 3. Full 5 GHz Wi-Fi 6 (HE80 2x2) association: AssocReq IEs, AssocResp parsing, BSSINFO + STAREC */
    uint8_t *arena = (uint8_t *)calloc(1u, MT6639_DMA_ARENA_BYTES);
    assert(arena != NULL);
    MockHw m;
    memset(&m, 0, sizeof(m));
    m.arena = arena;
    Mt6639Ops ops = { &m, mock_rd32, mock_wr32, mock_delay, mock_flush, NULL, 0u, NULL, NULL, NULL };
    Mt6639State hw;
    memset(&hw, 0, sizeof(hw));
    assert(mt6639_wfdma_init_rings(&ops, arena, MT6639_DMA_PCI_BASE, &hw) == MT6639_OK);
    m.rings_ready = true;
    m.tx15_cmds = 0u;
    const uint8_t mac[6] = { 0x02u, 0x66u, 0x39u, 0x81u, 0x54u, 0x01u };
    const uint8_t ap_bssid[6] = { 0x88u, 0x9Eu, 0x96u, 0x37u, 0x31u, 0xB7u };
    Mt6639StaState sta;
    assert(mt6639_sta_activate(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, mac) == MT6639_OK);

    /* Build realistic 5 GHz ch44 80/160 MHz Wi-Fi 6 Beacon (HT + HT_OP + VHT + VHT_OP + HE_CAP + WMM) */
    uint8_t bcn[512];
    memset(bcn, 0, sizeof(bcn));
    uint32_t fpos = MT6639_RXD_SIZE;
    mt6639_put_le16(bcn + fpos, 0x0080u); /* Beacon */
    memset(bcn + fpos + 4u, 0xFF, 6u);
    memcpy(bcn + fpos + 10u, ap_bssid, 6u);
    memcpy(bcn + fpos + 16u, ap_bssid, 6u);
    mt6639_put_le16(bcn + fpos + 32u, 100u);
    mt6639_put_le16(bcn + fpos + 34u, 0x0401u); /* Open ESS for direct AssocResp -> UP test */
    fpos += 36u;
    /* SSID */
    const char *ssid = "ZTE_WiFi6_5G";
    bcn[fpos++] = 0u; bcn[fpos++] = 12u; memcpy(bcn + fpos, ssid, 12u); fpos += 12u;
    /* HT Cap (Tag 45, 26B): 40MHz, 2x2 MCS 0..15 */
    bcn[fpos++] = 45u; bcn[fpos++] = 26u;
    bcn[fpos + 0u] = 0xEFu; bcn[fpos + 1u] = 0x09u; bcn[fpos + 2u] = 0x1Bu;
    bcn[fpos + 3u] = 0xFFu; bcn[fpos + 4u] = 0xFFu;
    fpos += 26u;
    /* HT Op (Tag 61, 22B): ch44, HT40+ (sco=1 | bw40=4 = 5) */
    bcn[fpos++] = 61u; bcn[fpos++] = 22u; bcn[fpos + 0u] = 44u; bcn[fpos + 1u] = 5u;
    fpos += 22u;
    /* VHT Cap (Tag 191, 12B): 2x2 MCS 0..9 */
    bcn[fpos++] = 191u; bcn[fpos++] = 12u;
    mt6639_put_le32(bcn + fpos + 0u, 0x038001B1u);
    mt6639_put_le16(bcn + fpos + 4u, 0xFFAAu);
    mt6639_put_le16(bcn + fpos + 8u, 0xFFAAu);
    fpos += 12u;
    /* VHT Op (Tag 192, 5B): 160 MHz (w=1, c0=42, c1=50) */
    bcn[fpos++] = 192u; bcn[fpos++] = 5u; bcn[fpos + 0u] = 1u; bcn[fpos + 1u] = 42u; bcn[fpos + 2u] = 50u;
    fpos += 5u;
    /* HE Cap (Tag 255, ExtID 35, 22B) */
    bcn[fpos++] = 255u; bcn[fpos++] = 22u; bcn[fpos++] = 35u;
    bcn[fpos + 0u] = 0x09u; /* MAC Cap */
    bcn[fpos + 6u] = 0x04u; /* PHY Cap byte 0: 40/80 MHz 5G */
    bcn[fpos + 7u] = 0x60u; /* PHY Cap byte 1: LDPC | 1xLTF */
    mt6639_put_le16(bcn + fpos + 17u, 0xFFAAu); /* Rx HE-MCS 2x2 0..11 */
    mt6639_put_le16(bcn + fpos + 19u, 0xFFAAu); /* Tx HE-MCS 2x2 0..11 */
    fpos += 21u;
    /* WMM IE */
    static const uint8_t kWmm[] = { 221u, 24u, 0x00u, 0x50u, 0xF2u, 0x02u, 0x01u, 0x01u };
    memcpy(bcn + fpos, kWmm, sizeof(kWmm)); fpos += 26u;
    mt6639_put_le32(bcn + 0u, (fpos & 0xFFFFu) | (MT6639_RX_PKT_TYPE_NORMAL_RX << 27u));
    mt6639_put_le32(bcn + 12u, (44u << 8u));
    assert(mt6639_sta_ingest_rx_frame(&sta, bcn, fpos, 100ULL));
    assert(sta.bss_count == 1u && sta.bss[0].has_ht && sta.bss[0].has_vht && sta.bss[0].has_he && sta.bss[0].has_wmm);

    MockCbState cbs = {0};
    Mt6639StaCallbacks cb = { &cbs, mock_on_eth_rx, mock_on_conn_done, mock_on_link_lost, NULL };
    uint8_t scratch[4096];
    assert(mt6639_sta_connect(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                              (const uint8_t *)ssid, 12u, NULL, NULL, 0u, 200ULL) == MT6639_JOIN_OK);
    /* Selects primary 80 MHz (width=1, sco=1, center1=42) for 160 MHz AP */
    assert(sta.conn_join_channel.width == 1u && sta.conn_join_channel.sco == 1u && sta.conn_join_channel.center1 == 42u);

    /* Grant VHT80 channel matching request */
    uint8_t grant[68] = {0};
    mt6639_put_le32(grant, (uint32_t)sizeof(grant) | (0x3800u << 16u));
    mt6639_put_le16(grant + 32u, (uint16_t)(sizeof(grant) - 32u));
    mt6639_put_le16(grant + 34u, 0x3800u);
    grant[36] = 0x27u; grant[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    mt6639_put_le16(grant + 50u, 20u);
    grant[53] = sta.conn_cnm_token;
    grant[55] = 44u; grant[56] = 1u; grant[57] = MT6639_BAND_5G;
    grant[58] = 1u; grant[59] = 42u; grant[60] = 0u; grant[62] = 1u;
    mt6639_put_le32(grant + 64u, 3500u);
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS, hw.rx6_next, grant, sizeof(grant));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, scratch, sizeof(scratch), 16u, 201ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_AUTH_SENT);
    assert(sta.conn_granted_channel.width == 1u && sta.conn_granted_channel.center1 == 42u);

    /* Auth Resp -> AssocReq must carry HT(2x2 40M), ExtCap(127), VHT(191), and HE(255/35)! */
    uint8_t auth_r[30] = {0};
    mt6639_put_le16(auth_r, 0x00B0u);
    memcpy(auth_r + 4u, mac, 6u); memcpy(auth_r + 10u, ap_bssid, 6u); memcpy(auth_r + 16u, ap_bssid, 6u);
    mt6639_put_le16(auth_r + 26u, 2u);
    uint8_t pkt[512];
    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 0u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, auth_r, sizeof(auth_r)));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, scratch, sizeof(scratch), 16u, 210ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_ASSOC_SENT);
    assert(m.last_assoc_req_len > 80u);
    bool seen_ht = false, seen_vht = false, seen_he = false;
    for (uint32_t o = 28u; o + 2u <= m.last_assoc_req_len;) {
        uint8_t id = m.last_assoc_req[o], el = m.last_assoc_req[o + 1u];
        assert(o + 2u + el <= m.last_assoc_req_len);
        if (id == 45u && el == 26u) {
            seen_ht = true;
            assert((m.last_assoc_req[o + 2u] & 0x02u) != 0u); /* 40 MHz */
            assert(m.last_assoc_req[o + 5u] == 0xFFu && m.last_assoc_req[o + 6u] == 0xFFu); /* 2x2 MCS */
        } else if (id == 191u && el == 12u) {
            seen_vht = true;
            assert(mt6639_le16(m.last_assoc_req + o + 6u) == 0xFFFAu); /* 2x2 STA MCS 0..9 */
        } else if (id == 255u && el >= 22u && m.last_assoc_req[o + 2u] == 35u) {
            seen_he = true;
            assert(mt6639_le16(m.last_assoc_req + o + 20u) == 0xFFFAu); /* 2x2 STA MCS 0..11 */
        }
        o += 2u + el;
    }
    assert(seen_ht && seen_vht && seen_he);

    /* AssocResp with HT + VHT + HE Cap + HE Op (BSS Color = 19, enabled) */
    uint8_t ar[256] = {0};
    mt6639_put_le16(ar, 0x0010u);
    memcpy(ar + 4u, mac, 6u); memcpy(ar + 10u, ap_bssid, 6u); memcpy(ar + 16u, ap_bssid, 6u);
    mt6639_put_le16(ar + 26u, 0u); mt6639_put_le16(ar + 28u, 0xC012u); /* AID 18 */
    uint32_t ao = 30u;
    ar[ao++] = 45u; ar[ao++] = 26u; ar[ao + 0u] = 0xEFu; ar[ao + 1u] = 0x09u; ar[ao + 2u] = 0x1Bu;
    ar[ao + 3u] = 0xFFu; ar[ao + 4u] = 0xFFu; ao += 26u;
    ar[ao++] = 191u; ar[ao++] = 12u;
    mt6639_put_le32(ar + ao + 0u, 0x038001B1u);
    mt6639_put_le16(ar + ao + 4u, 0xFFAAu); mt6639_put_le16(ar + ao + 8u, 0xFFAAu); ao += 12u;
    ar[ao++] = 255u; ar[ao++] = 22u; ar[ao++] = 35u;
    ar[ao + 0u] = 0x09u; ar[ao + 6u] = 0x04u; ar[ao + 7u] = 0x60u;
    mt6639_put_le16(ar + ao + 17u, 0xFFAAu); mt6639_put_le16(ar + ao + 19u, 0xFFAAu); ao += 21u;
    /* HE Operation (Tag 255, ExtID 36, 7B): params[3]={0xF4, 0x3F, 0x00}, bss_color=19 (enable), basic_mcs=0xFFFC */
    ar[ao++] = 255u; ar[ao++] = 7u; ar[ao++] = 36u;
    ar[ao++] = 0xF4u; ar[ao++] = 0x3Fu; ar[ao++] = 0x00u;
    ar[ao++] = 19u; /* color 19, disable=0 */
    ar[ao++] = 0xFCu; ar[ao++] = 0xFFu;

    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 1u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, ar, ao));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, scratch, sizeof(scratch), 16u, 220ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_UP);
    assert(sta.conn_phy_mode == 0x100u); /* APPLE80211_MODE_11AX (Wi-Fi 6)! */
    assert(sta.conn_nss == 2u);
    assert(sta.conn_tx_rate_100kbps == 12010u);

    /* Verify BSSINFO_CONNECT preserved 80 MHz RLM + 2x2 streams + exact WMODE + BSS_COLOR(0x04) + HE(0x05)! */
    uint16_t tlen = 0u;
    const uint8_t *b_basic = find_tlv(m.last_bssinfo_connect, m.last_bssinfo_connect_len, 4u, MT6639_UNI_BSSINFO_TAG_BASIC, &tlen);
    assert(b_basic && tlen == 32u);
    assert(b_basic[25] == (uint8_t)(wm_ax & 0xFFu) && b_basic[30] == 0x01u);
    const uint8_t *b_rlm = find_tlv(m.last_bssinfo_connect, m.last_bssinfo_connect_len, 4u, MT6639_UNI_BSSINFO_TAG_RLM, &tlen);
    assert(b_rlm && tlen == 16u);
    assert(b_rlm[4] == 44u && b_rlm[5] == 42u && b_rlm[7] == 2u); /* BW_80 */
    assert(b_rlm[8] == 2u && b_rlm[9] == 2u); /* 2x2 MIMO */
    const uint8_t *b_col = find_tlv(m.last_bssinfo_connect, m.last_bssinfo_connect_len, 4u, MT6639_UNI_BSSINFO_TAG_BSS_COLOR, &tlen);
    assert(b_col && tlen == 8u && b_col[4] == 1u && b_col[5] == 19u);
    const uint8_t *b_he = find_tlv(m.last_bssinfo_connect, m.last_bssinfo_connect_len, 4u, MT6639_UNI_BSSINFO_TAG_HE, &tlen);
    assert(b_he && tlen == 16u && mt6639_le16(b_he + 8u) == 0xFFFCu);

    /* Verify STAREC post-AssocResp has gen4m TLV order + PHY=0x78 + HT/VHT/HE/BA/RA! */
    const uint8_t *s_basic = find_tlv(m.last_starec_update, m.last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_BASIC, &tlen);
    const uint8_t *s_ht = find_tlv(m.last_starec_update, m.last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_HT_BASIC, &tlen);
    assert(s_ht && tlen == 8u && mt6639_le16(s_ht + 4u) == 0x09EFu);
    const uint8_t *s_vht = find_tlv(m.last_starec_update, m.last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_VHT_BASIC, &tlen);
    assert(s_vht && tlen == 16u && mt6639_le16(s_vht + 8u) == 0xFFFAu); /* 4x4 AP clamped to 2x2 */
    const uint8_t *s_he = find_tlv(m.last_starec_update, m.last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_HE_BASIC, &tlen);
    assert(s_he && tlen == 28u && s_he[21] == 2u && mt6639_le16(s_he + 22u) == 0xFFFAu);
    const uint8_t *s_st = find_tlv(m.last_starec_update, m.last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_STATE_CHANGED, &tlen);
    const uint8_t *s_phy = find_tlv(m.last_starec_update, m.last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_PHY_INFO, &tlen);
    assert(s_phy && tlen == 12u && s_phy[6] == 0x78u && s_phy[7] == 0x1Bu);
    const uint8_t *s_ra = find_tlv(m.last_starec_update, m.last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_RA, &tlen);
    assert(s_ra && tlen == 16u && s_ra[6] == 0xFFu && s_ra[7] == 0xFFu);
    const uint8_t *s_ba = find_tlv(m.last_starec_update, m.last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_BA_OFFLOAD, &tlen);
    assert(s_ba && tlen == 16u && s_ba[4] == 1u && s_ba[5] == 1u &&
           mt6639_le16(s_ba + 12u) == 64u && mt6639_le16(s_ba + 14u) == 64u);
    assert(s_basic < s_ht && s_ht < s_vht && s_vht < s_he && s_he < s_st && s_st < s_phy && s_phy < s_ra && s_ra < s_ba);
    /* Verify V67 stability fixes on 5 GHz BSSINFO: NonHTBasicPhyType=OFDM(3) + PowerSave CAM(0) + EDCA(0x04) */
    assert(mt6639_le16(b_basic + 28u) == MT6639_NONHT_PHY_OFDM);
    assert(m.last_bssinfo_ps_len == 12u && m.last_bssinfo_ps[8] == 0u);
    assert(m.last_edca_set_len == 52u && m.last_edca_set[0] == 0u);

    free(arena);
}

static void test_v67_wifi7_160m_sae_pmf_stability(void)
{
    /* 1. Apple80211 kCardCaps bit 75 (SHENG_WIFI_CAP_WPA3_SAE) */
    uint8_t caps[SHENG_WIFI_CAPS_BYTES];
    sheng_wifi_caps_fill(caps);
    assert((caps[75u / 8u] & (1u << (75u % 8u))) != 0u);

    /* 2. EHT WMODE mapping */
    uint16_t wm_be = mt6639_phy_type_to_wmode(
        MT6639_PHY_TYPE_BIT_OFDM | MT6639_PHY_TYPE_BIT_HT | MT6639_PHY_TYPE_BIT_VHT |
        MT6639_PHY_TYPE_BIT_HE | MT6639_PHY_TYPE_BIT_EHT);
    assert(((wm_be >> 8u) & 0xFFu) == 0x0Fu); /* AX_6G(0x1) | BE_24G(0x2) | BE_5G(0x4) | BE_6G(0x8) */

    /* 3. End-to-end Wi-Fi 7 (802.11be 160 MHz 2x2, 2882.4 Mbps) + WPA3-SAE H2E + Anti-Clogging + PMF/IGTK */
    uint8_t *arena = (uint8_t *)calloc(1u, MT6639_DMA_ARENA_BYTES);
    assert(arena != NULL);
    MockHw m;
    memset(&m, 0, sizeof(m));
    m.arena = arena;
    Mt6639Ops ops = { &m, mock_rd32, mock_wr32, mock_delay, mock_flush, NULL, 0u, NULL, NULL, NULL };
    Mt6639State hw;
    memset(&hw, 0, sizeof(hw));
    assert(mt6639_wfdma_init_rings(&ops, arena, MT6639_DMA_PCI_BASE, &hw) == MT6639_OK);
    m.rings_ready = true;
    m.tx15_cmds = 0u;
    const uint8_t mac[6] = { 0x02u, 0x66u, 0x39u, 0x81u, 0x54u, 0x01u };
    const uint8_t ap_bssid[6] = { 0x88u, 0x9Eu, 0x96u, 0x37u, 0x31u, 0xB7u };
    Mt6639StaState sta;
    assert(mt6639_sta_activate(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, mac) == MT6639_OK);

    /* Realistic ZTE_2F31B7_5G Wi-Fi 7 Beacon: ch44 160MHz + WPA2/WPA3 transition + RSNX H2E + EHT Cap + EHT Op + WMM */
    uint8_t bcn[640];
    memset(bcn, 0, sizeof(bcn));
    uint32_t fpos = MT6639_RXD_SIZE;
    mt6639_put_le16(bcn + fpos, 0x0080u);
    memset(bcn + fpos + 4u, 0xFF, 6u);
    memcpy(bcn + fpos + 10u, ap_bssid, 6u);
    memcpy(bcn + fpos + 16u, ap_bssid, 6u);
    mt6639_put_le16(bcn + fpos + 32u, 100u);
    mt6639_put_le16(bcn + fpos + 34u, 0x0411u); /* ESS | Privacy | ShortSlot */
    fpos += 36u;
    const char *ssid = "ZTE_2F31B7_5G";
    const char *pass = "loeng20020209@";
    bcn[fpos++] = 0u; bcn[fpos++] = 13u; memcpy(bcn + fpos, ssid, 13u); fpos += 13u;
    /* TIM IE (EID 5, len 4: DTIM Count=0, DTIM Period=2, BitmapCtrl=0, PVB=0) */
    bcn[fpos++] = 5u; bcn[fpos++] = 4u; bcn[fpos++] = 0u; bcn[fpos++] = 2u; bcn[fpos++] = 0u; bcn[fpos++] = 0u;
    /* RSN IE: WPA2-PSK + WPA3-SAE transition, MFPC=1 */
    static const uint8_t kRsnTrans[] = {
        48u, 24u, 0x01u, 0x00u,
        0x00u, 0x0Fu, 0xACu, 0x04u,
        0x01u, 0x00u, 0x00u, 0x0Fu, 0xACu, 0x04u,
        0x02u, 0x00u, 0x00u, 0x0Fu, 0xACu, 0x02u, 0x00u, 0x0Fu, 0xACu, 0x08u,
        0x80u, 0x00u /* MFPC=1 */
    };
    memcpy(bcn + fpos, kRsnTrans, sizeof(kRsnTrans)); fpos += (uint32_t)sizeof(kRsnTrans);
    /* RSNX IE (Tag 244, H2E=0x20) */
    bcn[fpos++] = 244u; bcn[fpos++] = 1u; bcn[fpos++] = 0x20u;
    /* HT Cap + HT Op (ch44, HT40+) */
    bcn[fpos++] = 45u; bcn[fpos++] = 26u; bcn[fpos] = 0xEFu; bcn[fpos + 1u] = 0x09u; bcn[fpos + 2u] = 0x1Bu; bcn[fpos + 3u] = 0xFFu; bcn[fpos + 4u] = 0xFFu; fpos += 26u;
    bcn[fpos++] = 61u; bcn[fpos++] = 22u; bcn[fpos] = 44u; bcn[fpos + 1u] = 5u; fpos += 22u;
    /* VHT Cap (160M) + VHT Op (c0=42, c1=50) */
    bcn[fpos++] = 191u; bcn[fpos++] = 12u; mt6639_put_le32(bcn + fpos, 0x038001F5u); mt6639_put_le16(bcn + fpos + 4u, 0xFFAAu); mt6639_put_le16(bcn + fpos + 8u, 0xFFAAu); fpos += 12u;
    bcn[fpos++] = 192u; bcn[fpos++] = 5u; bcn[fpos] = 1u; bcn[fpos + 1u] = 42u; bcn[fpos + 2u] = 50u; fpos += 5u;
    /* HE Cap (26B: 160M 2x2) */
    bcn[fpos++] = 255u; bcn[fpos++] = 26u; bcn[fpos++] = 35u;
    bcn[fpos + 0u] = 0x09u; bcn[fpos + 6u] = 0x0Cu; bcn[fpos + 7u] = 0x60u;
    mt6639_put_le16(bcn + fpos + 17u, 0xFFAAu); mt6639_put_le16(bcn + fpos + 19u, 0xFFAAu);
    mt6639_put_le16(bcn + fpos + 21u, 0xFFAAu); mt6639_put_le16(bcn + fpos + 23u, 0xFFAAu);
    fpos += 25u;
    /* EHT Cap (Tag 255, ExtID 108, 18B: 160M 2x2 MCS 0..13) */
    bcn[fpos++] = 255u; bcn[fpos++] = 18u; bcn[fpos++] = 108u;
    bcn[fpos + 0u] = 0x02u; bcn[fpos + 1u] = 0x00u;
    mt6639_put_le32(bcn + fpos + 2u, 0x0000000Cu);
    mt6639_put_le32(bcn + fpos + 6u, 0x00000608u);
    bcn[fpos + 10u] = 0x00u;
    bcn[fpos + 11u] = 0x44u; bcn[fpos + 12u] = 0x44u; bcn[fpos + 13u] = 0x44u; /* 4x4 AP -> clamped to 2x2! */
    bcn[fpos + 14u] = 0x44u; bcn[fpos + 15u] = 0x44u; bcn[fpos + 16u] = 0x44u;
    fpos += 17u;
    /* EHT Op (Tag 255, ExtID 106, 9B: OP_INFO_PRESENT=1, ctrl=3(160M), ccfs0=42, ccfs1=50) */
    bcn[fpos++] = 255u; bcn[fpos++] = 9u; bcn[fpos++] = 106u;
    bcn[fpos++] = 0x01u; bcn[fpos++] = 0x11u; bcn[fpos++] = 0x00u; bcn[fpos++] = 0x00u; bcn[fpos++] = 0x00u;
    bcn[fpos++] = 0x03u; bcn[fpos++] = 42u; bcn[fpos++] = 50u;
    /* WMM Parameter IE (24B) with custom AC0..3 values */
    static const uint8_t kWmmParam[26] = {
        221u, 24u, 0x00u, 0x50u, 0xF2u, 0x02u, 0x01u, 0x01u, 0x80u, 0x00u,
        0x03u, 0xA4u, 0x00u, 0x00u, /* BE: aci=0, aifsn=3, ecw=4/10, txop=0 */
        0x27u, 0xA4u, 0x00u, 0x00u, /* BK: aci=1, aifsn=7, ecw=4/10, txop=0 */
        0x42u, 0x43u, 0x5Eu, 0x00u, /* VI: aci=2, aifsn=2, ecw=3/4,  txop=94 */
        0x62u, 0x32u, 0x2Fu, 0x00u  /* VO: aci=3, aifsn=2, ecw=2/3,  txop=47 */
    };
    memcpy(bcn + fpos, kWmmParam, sizeof(kWmmParam)); fpos += (uint32_t)sizeof(kWmmParam);
    mt6639_put_le32(bcn + 0u, (fpos & 0xFFFFu) | (MT6639_RX_PKT_TYPE_NORMAL_RX << 27u));
    mt6639_put_le32(bcn + 12u, (44u << 8u));
    assert(mt6639_sta_ingest_rx_frame(&sta, bcn, fpos, 100ULL));
    assert(sta.bss_count == 1u && sta.bss[0].has_eht && sta.bss[0].dtim_period == 2u &&
           (sta.bss[0].sec_flags & MT6639_SEC_RSNX_H2E) != 0u);

    MockCbState cbs = {0};
    Mt6639StaCallbacks cb = { &cbs, mock_on_eth_rx, mock_on_conn_done, mock_on_link_lost, NULL };
    uint8_t scratch[4096], pkt[512];
    assert(mt6639_sta_connect(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                              (const uint8_t *)ssid, 13u, NULL, pass, 14u, 200ULL) == MT6639_JOIN_OK);
    assert(sta.conn_use_sae && sta.conn_sae_h2e && sta.conn_use_pmf && sta.conn_has_eht);
    assert(sta.conn_join_channel.width == 1u && sta.conn_join_channel.center1 == 42u);

    /* Grant primary 80 MHz channel (width=1, sco=1, center1=42) */
    uint8_t grant[68] = {0};
    mt6639_put_le32(grant, (uint32_t)sizeof(grant) | (0x3800u << 16u));
    mt6639_put_le16(grant + 32u, (uint16_t)(sizeof(grant) - 32u));
    mt6639_put_le16(grant + 34u, 0x3800u);
    grant[36] = 0x27u; grant[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    mt6639_put_le16(grant + 50u, 20u);
    grant[53] = sta.conn_cnm_token;
    grant[55] = 44u; grant[56] = 1u; grant[57] = MT6639_BAND_5G;
    grant[58] = 1u; grant[59] = 42u; grant[60] = 0u; grant[62] = 1u;
    mt6639_put_le32(grant + 64u, 3500u);
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS, hw.rx6_next, grant, sizeof(grant));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, scratch, sizeof(scratch), 16u, 201ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_SAE_COMMIT);
    assert(m.last_auth_frame_len == 128u);
    assert(mt6639_le16(m.last_auth_frame + 24u) == 3u && mt6639_le16(m.last_auth_frame + 26u) == 1u &&
           mt6639_le16(m.last_auth_frame + 28u) == 126u && mt6639_le16(m.last_auth_frame + 30u) == 19u);

    /* Simulate Anti-Clogging Token (status=76, H2E container IE 255/93) -> STA resends Commit with container IE */
    uint8_t act_f[40] = {0};
    mt6639_put_le16(act_f, 0x00B0u);
    memcpy(act_f + 4u, mac, 6u); memcpy(act_f + 10u, ap_bssid, 6u); memcpy(act_f + 16u, ap_bssid, 6u);
    mt6639_put_le16(act_f + 24u, 3u); mt6639_put_le16(act_f + 26u, 1u); mt6639_put_le16(act_f + 28u, 76u);
    mt6639_put_le16(act_f + 30u, 19u);
    act_f[32] = 255u; act_f[33] = 5u; act_f[34] = 93u; act_f[35] = 0xDEu; act_f[36] = 0xADu; act_f[37] = 0xBEu; act_f[38] = 0xEFu;
    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 0u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, act_f, 39u));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, scratch, sizeof(scratch), 16u, 205ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_SAE_COMMIT && m.last_auth_frame_len == 128u + 7u);
    assert(m.last_auth_frame[128] == 255u && m.last_auth_frame[130] == 93u && m.last_auth_frame[131] == 0xDEu);

    /* Mock AP computes real SAE H2E Commit & Confirm */
    Mt6639SaeCtx ap_sae;
    uint8_t ap_seed[32];
    memset(ap_seed, 0x7Au, sizeof(ap_seed));
    assert(mt6639_sae_prepare_commit(&ap_sae, true, (const uint8_t *)ssid, 13u, pass, 14u, ap_bssid, mac, ap_seed));
    assert(mt6639_sae_process_peer_commit(&ap_sae, m.last_auth_frame + 32u, m.last_auth_frame + 64u));

    uint8_t ap_commit[128];
    assert(mt6639_build_80211_sae_commit(ap_commit, sizeof(ap_commit), mac, ap_bssid, 1u, true,
                                         ap_sae.own_scalar_be, ap_sae.own_element_be, NULL, 0u, false) == 128u);
    memcpy(ap_commit + 16u, ap_bssid, 6u);
    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 1u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, ap_commit, 128u));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, scratch, sizeof(scratch), 16u, 210ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_SAE_CONFIRM);
    assert(m.last_auth_frame_len == 64u && mt6639_le16(m.last_auth_frame + 26u) == 2u);
    assert(mt6639_sae_verify_peer_confirm(&ap_sae, mt6639_le16(m.last_auth_frame + 30u), m.last_auth_frame + 32u));

    uint8_t ap_conf_mac[32], ap_conf[64];
    mt6639_sae_compute_confirm(&ap_sae, 1u, false, ap_conf_mac);
    assert(mt6639_build_80211_sae_confirm(ap_conf, sizeof(ap_conf), mac, ap_bssid, 2u, 1u, ap_conf_mac) == 64u);
    memcpy(ap_conf + 16u, ap_bssid, 6u);
    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 2u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, ap_conf, 64u));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, scratch, sizeof(scratch), 16u, 215ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_ASSOC_SENT);

    /* Verify AssocReq carries WPA3 RSN IE (AKM 8, MFPR|MFPC), RSNX IE (H2E), VHT80, HE80 (22B),
     * and EHT Cap 80M (15B), in strict IEEE 802.11-2020 ascending Element ID order! */
    bool seen_rsn3 = false, seen_rsnx = false, seen_vht80 = false, seen_he80 = false, seen_eht80 = false;
    uint8_t prev_id = 0u;
    for (uint32_t o = 28u; o + 2u <= m.last_assoc_req_len;) {
        uint8_t id = m.last_assoc_req[o], el = m.last_assoc_req[o + 1u];
        const uint8_t *v = m.last_assoc_req + o + 2u;
        assert(id >= prev_id);
        prev_id = id;
        if (id == 48u && el == 26u && v[17] == 0x08u && v[18] == 0xC0u && v[25] == 0x06u) seen_rsn3 = true;
        if (id == 244u && el == 1u && v[0] == 0x20u) seen_rsnx = true;
        if (id == 191u && el == 12u && ((mt6639_le32(v) >> 2u) & 3u) == 0u) seen_vht80 = true;
        if (id == 255u && el == 22u && v[0] == 35u && (v[7] & 0x0Cu) == 0x04u && mt6639_le16(v + 18u) == 0xFFFAu) seen_he80 = true;
        if (id == 255u && el == 15u && v[0] == 108u && v[12] == 0x22u && v[14] == 0x22u) seen_eht80 = true;
        o += 2u + el;
    }
    assert(seen_rsn3 && seen_rsnx && seen_vht80 && seen_he80 && seen_eht80);
    /* Pre-Assoc join_rlm MUST cap 160 MHz to primary 80 MHz (BW_80=2, s1=42) to avoid MCU ROM assert */
    assert(m.join_rlm[4u + 5u] == 42u && m.join_rlm[4u + 7u] == 2u);
    /* Verify 2.4 GHz 20 MHz-only EHT AssocReq emits 4-byte EHT-MCS Map (16B EHT Cap IE per 802.11be §9.4.2.313.4) */
    {
        uint8_t a2g[512];
        uint8_t rsn3[48];
        uint8_t rsn3_len = mt6639_build_wpa3_sae_rsn_ie(rsn3, MT6639_CIPHER_CCMP, true);
        uint32_t a2g_len = mt6639_build_80211_assoc_req_v7(
            a2g, sizeof(a2g), ap_bssid, mac, 7u, (const uint8_t *)"ZTE_2F31B7", 10u,
            MT6639_BAND_2G4, true, true, false, true, true, false, false, false, true, rsn3, rsn3_len);
        bool seen_eht20 = false, seen_rsnx_2g = false;
        for (uint32_t o = 28u; o + 2u <= a2g_len;) {
            uint8_t id = a2g[o], el = a2g[o + 1u];
            const uint8_t *v = a2g + o + 2u;
            if (id == 244u && el == 1u && v[0] == 0x20u) seen_rsnx_2g = true;
            if (id == 255u && el == 16u && v[0] == 108u &&
                v[12] == 0x22u && v[13] == 0x22u && v[14] == 0x22u && v[15] == 0x22u) {
                seen_eht20 = true;
            }
            o += 2u + el;
        }
        assert(seen_eht20 && seen_rsnx_2g);
    }

    /* Send AssocResp with HT + VHT160 + HE160 + EHT160 + EHT_OP */
    uint8_t ar[320] = {0};
    mt6639_put_le16(ar, 0x0010u);
    memcpy(ar + 4u, mac, 6u); memcpy(ar + 10u, ap_bssid, 6u); memcpy(ar + 16u, ap_bssid, 6u);
    mt6639_put_le16(ar + 26u, 0u); mt6639_put_le16(ar + 28u, 0xC017u); /* AID 23 */
    uint32_t ao = 30u;
    ar[ao++] = 45u; ar[ao++] = 26u; ar[ao] = 0xEFu; ar[ao + 1u] = 0x09u; ar[ao + 2u] = 0x1Bu; ar[ao + 3u] = 0xFFu; ar[ao + 4u] = 0xFFu; ao += 26u;
    ar[ao++] = 191u; ar[ao++] = 12u; mt6639_put_le32(ar + ao, 0x038001F5u); mt6639_put_le16(ar + ao + 4u, 0xFFAAu); mt6639_put_le16(ar + ao + 8u, 0xFFAAu); ao += 12u;
    ar[ao++] = 255u; ar[ao++] = 26u; ar[ao++] = 35u;
    ar[ao + 0u] = 0x09u; ar[ao + 6u] = 0x0Cu; ar[ao + 7u] = 0x60u;
    mt6639_put_le16(ar + ao + 17u, 0xFFAAu); mt6639_put_le16(ar + ao + 19u, 0xFFAAu);
    mt6639_put_le16(ar + ao + 21u, 0xFFAAu); mt6639_put_le16(ar + ao + 23u, 0xFFAAu);
    ao += 25u;
    ar[ao++] = 255u; ar[ao++] = 18u; ar[ao++] = 108u;
    ar[ao + 0u] = 0x02u; mt6639_put_le32(ar + ao + 2u, 0x0000000Cu); mt6639_put_le32(ar + ao + 6u, 0x00000608u);
    ar[ao + 11u] = 0x44u; ar[ao + 12u] = 0x44u; ar[ao + 13u] = 0x44u;
    ar[ao + 14u] = 0x44u; ar[ao + 15u] = 0x44u; ar[ao + 16u] = 0x44u;
    ao += 17u;
    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 3u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, ar, ao));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, scratch, sizeof(scratch), 16u, 220ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_EAPOL_M1 && sta.conn_cnm_active && !sta.conn_pm_enabled);
    assert(sta.conn_phy_mode == 0x200u); /* Wi-Fi 7 (802.11be)! */
    assert(sta.conn_bw_mhz == 80u && sta.conn_nss == 2u && sta.conn_tx_rate_100kbps == 14412u);

    uint16_t tlen = 0u;
    const uint8_t *b_basic = find_tlv(m.last_bssinfo_connect, m.last_bssinfo_connect_len, 4u, MT6639_UNI_BSSINFO_TAG_BASIC, &tlen);
    assert(b_basic && b_basic[24] == 2u && mt6639_le16(b_basic + 28u) == MT6639_NONHT_PHY_OFDM && b_basic[30] == 0x0Fu);
    const uint8_t *b_rlm = find_tlv(m.last_bssinfo_connect, m.last_bssinfo_connect_len, 4u, MT6639_UNI_BSSINFO_TAG_RLM, &tlen);
    assert(b_rlm && b_rlm[5] == 42u && b_rlm[7] == 2u && b_rlm[8] == 2u && b_rlm[9] == 2u); /* BW_80 2x2 */
    const uint8_t *b_sec = find_tlv(m.last_bssinfo_connect, m.last_bssinfo_connect_len, 4u, MT6639_UNI_BSSINFO_TAG_SEC, &tlen);
    assert(b_sec && b_sec[4] == MT6639_AUTH_MODE_WPA3_SAE);
    const uint8_t *b_eht = find_tlv(m.last_bssinfo_connect, m.last_bssinfo_connect_len, 4u, MT6639_UNI_BSSINFO_TAG_EHT, &tlen);
    /* Beacon advertised 160 MHz EHT Op (ctrl=3, ccfs0=42, ccfs1=50) -> clamped to granted 80 MHz (ctrl=2, ccfs0=42, ccfs1=0) */
    assert(b_eht && tlen == 16u && b_eht[4] == 1u && b_eht[6] == 2u && b_eht[7] == 42u && b_eht[8] == 0u);
    /* V68d: On WPA3-SAE, CNM join privilege stays held through 4-Way EAPOL; PM_ENABLE + POWER_SAVE + CH_ABORT run after ADD_KEY_DONE */
    assert(sta.conn_cnm_active && !sta.conn_pm_enabled);
    assert(m.bssinfo_pm_enable_cnt == 0u && m.last_bssinfo_ps_len == 0u && m.cnm_aborts == 0u);
    assert(m.last_edca_set_len == 52u && m.last_edca_set[4u + 10u] == 3u && m.last_edca_set[4u + 24u + 10u] == 2u);

    const uint8_t *s_eht = find_tlv(m.last_starec_update, m.last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_EHT_BASIC, &tlen);
    assert(s_eht && tlen == 40u && s_eht[4] == 0xFFu && s_eht[28] == 0x22u && s_eht[31] == 0u);
    const uint8_t *s_he = find_tlv(m.last_starec_update, m.last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_HE_BASIC, &tlen);
    assert(s_he && mt6639_le16(s_he + 22u) == 0xFFFAu && mt6639_le16(s_he + 24u) == 0xFFFFu);
    /* V68b: non-RRO safe BA_OFFLOAD 64-MPDU window (avoids 256-BA deadlock on ZTE Wi-Fi 7 APs without RRO 3.1) */
    const uint8_t *s_ba = find_tlv(m.last_starec_update, m.last_starec_update_len, 8u, MT6639_UNI_STAREC_TAG_BA_OFFLOAD, &tlen);
    assert(s_ba && tlen == 16u && s_ba[4] == 1u && s_ba[5] == 1u &&
           mt6639_le16(s_ba + 12u) == 64u && mt6639_le16(s_ba + 14u) == 64u);

    /* WPA3-SAE 4-Way Handshake (DescVer=0, KDF-SHA256-384, AES-128-CMAC, GTK + IGTK KDE) */
    uint8_t anonce[32], m1_eth[14u + 99u];
    for (uint32_t i = 0u; i < 32u; ++i) anonce[i] = (uint8_t)(0xB0u + i);
    memset(m1_eth, 0, sizeof(m1_eth));
    memcpy(m1_eth, mac, 6u); memcpy(m1_eth + 6u, ap_bssid, 6u); m1_eth[12] = 0x88u; m1_eth[13] = 0x8Eu;
    uint8_t *m1 = m1_eth + 14u;
    m1[0] = 2u; m1[1] = 3u; mt6639_put_be16(m1 + 2u, 95u); m1[4] = 2u;
    mt6639_put_be16(m1 + 5u, MT6639_KEY_INFO_VER_AKM_DEFINED | MT6639_KEY_INFO_PAIRWISE | MT6639_KEY_INFO_ACK);
    mt6639_put_be16(m1 + 7u, 16u); m1[16] = 1u; memcpy(m1 + 17u, anonce, 32u);
    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 4u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), true, m1_eth, sizeof(m1_eth)));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, scratch, sizeof(scratch), 16u, 225ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_EAPOL_M3);

    /* Verify M2 uses DescVer=0 + AES-CMAC and carries RSN IE (28B) + RSNX IE (3B) = 31B! */
    assert(m.last_tx0_frame_len == 14u + 99u + 31u);
    uint8_t ap_ptk[48];
    mt6639_derive_ptk_sha256_384(ap_sae.pmk, ap_bssid, mac, anonce, m.last_tx0_frame + 14u + 17u, ap_ptk);
    assert(mt6639_eapol_verify_mic_ex(ap_ptk, m.last_tx0_frame + 14u, m.last_tx0_frame_len - 14u, true));

    /* Build WPA3 M3 with wrapped GTK (24B) + IGTK (30B) + 2B pad = 56B -> 64B wrapped */
    uint8_t plain_kdes[56];
    memset(plain_kdes, 0, sizeof(plain_kdes));
    plain_kdes[0] = 0xDDu; plain_kdes[1] = 22u; plain_kdes[2] = 0x00u; plain_kdes[3] = 0x0Fu; plain_kdes[4] = 0xACu; plain_kdes[5] = 0x01u;
    plain_kdes[6] = 0x02u; plain_kdes[7] = 0x00u;
    for (uint32_t i = 0u; i < 16u; ++i) plain_kdes[8u + i] = (uint8_t)(0x40u + i);
    plain_kdes[24] = 0xDDu; plain_kdes[25] = 28u; plain_kdes[26] = 0x00u; plain_kdes[27] = 0x0Fu; plain_kdes[28] = 0xACu; plain_kdes[29] = 0x09u;
    plain_kdes[30] = 0x04u; plain_kdes[31] = 0x00u; /* IGTK KeyID = 4 */
    plain_kdes[32] = 1u; plain_kdes[33] = 2u; plain_kdes[34] = 3u; plain_kdes[35] = 4u; plain_kdes[36] = 5u; plain_kdes[37] = 6u;
    for (uint32_t i = 0u; i < 16u; ++i) plain_kdes[38u + i] = (uint8_t)(0xC0u + i);
    plain_kdes[54] = 0xDDu; plain_kdes[55] = 0x00u;

    uint8_t m3_eth[14u + 99u + 64u];
    memset(m3_eth, 0, sizeof(m3_eth));
    memcpy(m3_eth, mac, 6u); memcpy(m3_eth + 6u, ap_bssid, 6u); m3_eth[12] = 0x88u; m3_eth[13] = 0x8Eu;
    uint8_t *m3 = m3_eth + 14u;
    m3[0] = 2u; m3[1] = 3u; mt6639_put_be16(m3 + 2u, 95u + 64u); m3[4] = 2u;
    mt6639_put_be16(m3 + 5u, MT6639_KEY_INFO_VER_AKM_DEFINED | MT6639_KEY_INFO_PAIRWISE |
                             MT6639_KEY_INFO_INSTALL | MT6639_KEY_INFO_ACK | MT6639_KEY_INFO_MIC |
                             MT6639_KEY_INFO_SECURE | MT6639_KEY_INFO_ENC_DATA);
    mt6639_put_be16(m3 + 7u, 16u); m3[16] = 2u; memcpy(m3 + 17u, anonce, 32u);
    mt6639_put_be16(m3 + 97u, 64u);
    test_aes_key_wrap(ap_ptk + 16u, plain_kdes, 7u, m3 + 99u);
    uint8_t m3_mic[16];
    mt6639_aes128_cmac(ap_ptk, m3, 99u + 64u, m3_mic);
    memcpy(m3 + 81u, m3_mic, 16u);

    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 5u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), true, m3_eth, sizeof(m3_eth)));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, scratch, sizeof(scratch), 16u, 230ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_UP);
    assert(sta.conn_ptk_installed && sta.conn_gtk_installed && sta.conn_igtk_installed);
    assert(sta.conn_pm_enabled && !sta.conn_cnm_active);
    assert(m.bssinfo_pm_enable_cnt == 1u &&
           m.last_bssinfo_pm_enable_opt == (MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY));
    assert(m.last_bssinfo_pm_enable[0] == 0u &&
           mt6639_le16(m.last_bssinfo_pm_enable + 4u) == MT6639_UNI_BSSINFO_TAG_PM_ENABLE &&
           mt6639_le16(m.last_bssinfo_pm_enable + 6u) == 12u &&
           mt6639_le16(m.last_bssinfo_pm_enable + 8u) == 100u &&
           m.last_bssinfo_pm_enable[10] == 2u &&
           m.last_bssinfo_pm_enable[11] == 0u && m.last_bssinfo_pm_enable[12] == 0u);
    assert(m.last_bssinfo_ps_len == 12u && m.last_bssinfo_ps[8] == 0u);
    assert(m.cnm_aborts == 1u && m.last_cnm_abort_band == MT6639_DBDC_BAND_AUTO);
    assert(m.pm_enable_tx_order < m.ps_tx_order && m.ps_tx_order < m.cnm_abort_tx_order);
    assert(m.installed_ptk_pmf == 1u);
    assert(memcmp(m.installed_ptk, ap_ptk + 32u, 16u) == 0);
    assert(m.installed_gtk_id == 2u && m.installed_gtk[0] == 0x40u);
    assert(m.installed_igtk_alg == MT6639_CIPHER_BIP_CMAC_128 && m.installed_igtk_id == 4u &&
           m.installed_igtk[0] == 0xC0u && m.installed_igtk_ipn[0] == 1u && m.installed_igtk_ipn[5] == 6u);

    /* 4. Transition-mode fallback: AP rejects SAE Commit -> STA falls back cleanly to WPA2-PSK Open Auth */
    mt6639_sta_disconnect(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta);
    assert(!sta.conn_pm_enabled && m.bssinfo_pm_disable_cnt == 1u &&
           m.last_bssinfo_pm_disable_opt == (MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY));
    assert(mt6639_sta_connect(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                              (const uint8_t *)ssid, 13u, NULL, pass, 14u, 300ULL) == MT6639_JOIN_OK);
    grant[53] = sta.conn_cnm_token;
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS, hw.rx6_next, grant, sizeof(grant));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, scratch, sizeof(scratch), 16u, 301ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_SAE_COMMIT);
    uint8_t rej_f[32] = {0};
    mt6639_put_le16(rej_f, 0x00B0u);
    memcpy(rej_f + 4u, mac, 6u); memcpy(rej_f + 10u, ap_bssid, 6u); memcpy(rej_f + 16u, ap_bssid, 6u);
    mt6639_put_le16(rej_f + 24u, 3u); mt6639_put_le16(rej_f + 26u, 1u); mt6639_put_le16(rej_f + 28u, 1u); /* Reject */
    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 6u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, rej_f, 30u));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, scratch, sizeof(scratch), 16u, 305ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_AUTH_SENT && !sta.conn_use_sae && sta.conn_is_wpa2);
    assert(m.last_auth_frame_len == 30u && mt6639_le16(m.last_auth_frame + 24u) == 0u);

    /* 5. V67d BSS cache pressure test: flooding 160 weak (-92 dBm) campus APs must NEVER evict
     * a strong (-18 dBm) nearby router or an active SCAN_TGT target SSID! */
    mt6639_sta_disconnect(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta);
    sta.bss_count = 0u;
    memset(sta.bss, 0, sizeof(sta.bss));
    mt6639_sta_upsert_bss(&sta, ap_bssid, (const uint8_t *)ssid, 13u, MT6639_BAND_5G, 44u, -18,
                          MT6639_SEC_WPA3 | MT6639_SEC_RSNX_H2E, MT6639_CIPHER_CCMP,
                          true, true, true, true, true, 0x0411u, 100u, NULL, 0u, 1000ULL, false);
    const uint8_t weak_tgt_bssid[6] = { 0x02u, 0x77u, 0x88u, 0x99u, 0xAAu, 0x01u };
    sta.conn_state = MT6639_CONN_SCANNING_TARGET;
    memcpy(sta.conn_target_ssid, "TargetWeakAP", 12u);
    sta.conn_target_ssid_len = 12u;
    mt6639_sta_upsert_bss(&sta, weak_tgt_bssid, (const uint8_t *)"TargetWeakAP", 12u, MT6639_BAND_5G, 149u, -88,
                          0u, MT6639_CIPHER_CCMP, true, true, true, false, true, 0x0401u, 100u, NULL, 0u, 1001ULL, false);
    for (uint32_t k = 0u; k < 160u; ++k) {
        uint8_t fb[6] = { 0x02u, 0x0Du, 0x9Eu, 0x87u, (uint8_t)(k >> 8u), (uint8_t)(k & 0xFFu) };
        int8_t rssi = (int8_t)(-75 - (int)(k % 20u));
        mt6639_sta_upsert_bss(&sta, fb, (const uint8_t *)"gpnu.edu.cn", 11u, MT6639_BAND_5G, 157u, rssi,
                              0u, MT6639_CIPHER_CCMP, true, true, true, false, true, 0x0401u, 100u, NULL, 0u, 1010ULL + k, false);
    }
    assert(sta.bss_count == MT6639_STA_MAX_BSS);
    assert(mt6639_sta_find_bss(&sta, (const uint8_t *)ssid, 13u, NULL, false) != NULL);
    assert(mt6639_sta_find_bss(&sta, (const uint8_t *)"TargetWeakAP", 12u, NULL, false) != NULL);

    free(arena);
}

int main(void)
{
    test_join_channel_geometry();
    test_v66_phy_txd_wifi56();
    test_v67_wifi7_160m_sae_pmf_stability();
    uint8_t *arena = (uint8_t *)calloc(1u, MT6639_DMA_ARENA_BYTES);
    assert(arena != NULL);

    MockHw m;
    memset(&m, 0, sizeof(m));
    m.arena = arena;

    Mt6639Ops ops = { &m, mock_rd32, mock_wr32, mock_delay, mock_flush, NULL, 0u, NULL, NULL, NULL };
    Mt6639State hw;
    memset(&hw, 0, sizeof(hw));
    hw.cap_6g_support = 1u; /* v31 O81A advertises the feature but has no 6 GHz RF path. */
    assert(!mt6639_has_6g_rf_path(&hw));
    Mt6639State with_path = {0};
    with_path.cap_6g_path = 1u;
    assert(!mt6639_has_6g_rf_path(&with_path));
    with_path.cap_6g_support = 1u;
    assert(mt6639_has_6g_rf_path(&with_path));
    assert(mt6639_wfdma_init_rings(&ops, arena, MT6639_DMA_PCI_BASE, &hw) == MT6639_OK);
    m.rings_ready = true;
    m.tx15_cmds = 0u;

    /* 1. Activate STA with the domain published before NVRAM and after P2P Device setup. */
    const uint8_t mac[6] = { 0x02u, 0x66u, 0x39u, 0x81u, 0x54u, 0x01u };
    Mt6639StaState sta;
    assert(mt6639_sta_activate(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, mac) == MT6639_OK);
    assert(hw.dmashdl_done);
    assert(m.dmashdl_pkt_max == 0x00180001u);
    assert(m.dmashdl_refill == 0xFFF00000u);
    assert(m.dmashdl_grp0 == 0x05E00010u);
    assert(m.dmashdl_grp15 == 0x00300000u);
    assert(m.dmashdl_opt == 0x7005800Fu); /* PCIe ack_cnt_th = 5 */
    assert(m.wsys_cmds == 1u && m.wsys_cmd_order == 1u);
    assert(m.domain_cmds == 2u && m.first_domain_cmd_order == 2u);
    assert(m.first_nvram_cmd_order == 3u);
    assert(m.nvram_cmds == 23u && hw.nvram_frags_sent == 23u && sta.nvram_frags_sent == 23u);
    assert(m.nvram_frag0_len == 1556u);
    assert(memcmp(m.nvram_frag0 + 48u + 8u + 4u, mac, 6u) == 0);
    assert(m.nvram_frag0[48u + 8u + 10u] == 'U' && m.nvram_frag0[48u + 8u + 11u] == 'S');
    /* Static DBDC (MBMC) enabled immediately after NVRAM and before P2P Device init */
    assert(m.mbmc_cmds == 1u && m.mbmc_cmd_order == 26u);
    assert(m.last_mbmc_len == 60u);
    assert(m.last_mbmc_cmd[43] == (MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY));
    assert(mt6639_le16(m.last_mbmc_cmd + 52u) == 0u && mt6639_le16(m.last_mbmc_cmd + 54u) == 8u);
    assert(m.last_mbmc_cmd[56] == 1u && m.last_mbmc_cmd[57] == 0u && m.last_mbmc_cmd[58] == 0u);
    assert(sta.mbmc_enabled && sta.rx6_mbmc_evts == 1u && sta.mbmc_switch_ok == 1u &&
           sta.mbmc_bss_bitmap == 0x01u && sta.mbmc_band_bitmap == 0x0003u);
    assert(m.tx15_cmds == 32u); /* WSYS, two DOMAIN, 23 NVRAM, MBMC, four P2P Device, RX_FILTER. */
    assert(m.domain_cmd_order == 31u);
    assert(m.p2p_ops_cnt == 4u);
    assert(m.p2p_ops_log[0] == 0x0101u && m.p2p_ops_log[1] == 0x0201u);
    assert(m.p2p_ops_log[2] == 0x0200u && m.p2p_ops_log[3] == 0x0100u);
    assert(!sta.bss_active && m.bss_ops_cnt == 0u);
    /* Without a 6 GHz RF path, SET_DOMAIN_INFO sends US 2.4G(13)+5G(9)+6G(0) = 240B. */
    assert(m.last_domain_len == 240u);
    assert(mt6639_le32(m.last_domain_cmd + 48u) == ((uint32_t)'U' | ((uint32_t)'S' << 8u)));
    assert(mt6639_le16(m.last_domain_cmd + 56u) == MT6639_UNI_DOMAIN_TAG_ACTCHNL);
    assert(mt6639_le16(m.last_domain_cmd + 58u) == 184u);
    assert(m.last_domain_cmd[60] == 13u && m.last_domain_cmd[61] == 9u && m.last_domain_cmd[62] == 0u);
    assert(mt6639_le16(m.last_domain_cmd + 64u) == 1u && mt6639_le32(m.last_domain_cmd + 68u) == 0u);
    assert(mt6639_le16(m.last_domain_cmd + 64u + 13u * 8u) == 36u);
    assert(mt6639_le16(m.last_domain_cmd + 64u + 21u * 8u) == 165u);
    /* Verify 6 GHz-capable hardware produces 712B SET_DOMAIN_INFO with 59x 6G channels */
    uint8_t dom6[768];
    uint32_t dom6_len = mt6639_build_uni_set_domain_info(dom6, sizeof(dom6), 1u, true);
    assert(dom6_len == 712u && dom6[60] == 13u && dom6[61] == 9u && dom6[62] == 59u);
    assert(mt6639_le16(dom6 + 64u + 22u * 8u) == 1u && mt6639_le16(dom6 + 64u + 80u * 8u) == 233u);
    assert(mt6639_le16(m.last_tx15_pkt + 34u) == 8u);
    assert(m.last_tx15_pkt[48] == 0xfeu && mt6639_le16(m.last_tx15_pkt + 52u) == 2u);
    assert(mt6639_le32(m.last_tx15_pkt + 56u) == 0x0du);
    assert(sta.activated && sta.radio_on);
    assert(hw.stage == 14u);

    /* 2. Verify 5 GHz auto-append + 6 GHz gating on allow_6g */
    uint8_t tmp[640];
    static const uint32_t k2GOnly[11] = {
        2412, 2417, 2422, 2427, 2432, 2437, 2442, 2447, 2452, 2457, 2462
    };
    uint32_t slen_2g_aug = mt6639_build_uni_scan_req(tmp, sizeof(tmp), 1u, 1u, 0u, NULL, 0u, k2GOnly, 11u, false);
    /* 48B uni + 4B hdr + 20B REQ + 8B CHAN_HDR + ALIGN4((11+9)*2 = 40) = 120B */
    assert(slen_2g_aug == 120u);
    assert(tmp[48u + 4u + 20u + 5u] == 20u); /* 11 2.4G + 9 5G channels! */
    assert(tmp[48u + 4u + 20u + 8u + 11u * 2u + 0u] == MT6639_BAND_5G);
    assert(tmp[48u + 4u + 20u + 8u + 11u * 2u + 1u] == 36u);
    uint32_t slen_6g_on = mt6639_build_uni_scan_req(tmp, sizeof(tmp), 1u, 1u, 0u, NULL, 0u, NULL, 0u, true);
    assert(slen_6g_on == 156u && tmp[48u + 4u + 20u + 5u] == 37u);

    /* Start default full scan without a 6 GHz RF path:
     * activates DEVINFO(1)->BSSINFO(1) then sends 22ch SCAN_REQ (48+4+20+8+44 = 124B) */
    assert(mt6639_sta_start_scan(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, NULL, 0u, NULL, 0u, 1000ULL) == MT6639_OK);
    assert(sta.scanning && sta.scans_started == 1u && sta.bss_active);
    assert(m.bss_ops_cnt == 2u && m.bss_ops_log[0] == 0x0101u && m.bss_ops_log[1] == 0x0201u);
    /* Verify Android-exact BSSINFO_BASIC: DISCONNECTED=1, WMM=3, BcIdx=1, BcnInt=0, MldLink=0, OwnMldId=32 */
    assert(m.last_bssinfo_activate_len == 56u);
    assert(m.last_bssinfo_activate[4u + 12u] == MT6639_MEDIA_STATE_DISCONNECTED);
    assert(m.last_bssinfo_activate[4u + 13u] == MT6639_DEFAULT_HW_WMM_INDEX);
    assert(mt6639_le16(m.last_bssinfo_activate + 4u + 20u) == MT6639_STA_BMC_WLAN_IDX);
    assert(mt6639_le16(m.last_bssinfo_activate + 4u + 22u) == 0u);
    assert(m.last_bssinfo_activate[4u + 24u] == 0u && m.last_bssinfo_activate[4u + 25u] == 0u);
    assert(m.last_bssinfo_activate[4u + 31u] == 0u);
    assert(m.last_bssinfo_activate[4u + 32u + 5u] == MT6639_MAT_OWN_MLD_ID_BASE);
    assert(m.last_tx15_len == 124u);

    /* 3. Inject RX4 / RX5 / RX6 Beacons & ProbeResp + SCAN_DONE */
    uint8_t pkt[2048];
    const uint8_t bssid1[6] = { 0xAA, 0xBB, 0xCC, 0x11, 0x22, 0x33 };
    const uint8_t bssid2[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x60 };
    const uint8_t bssid3[6] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x01 };
    const uint8_t bssid4[6] = { 0x66, 0x39, 0x11, 0x22, 0x33, 0x44 };

    uint32_t l0 = build_mock_rxd_beacon(pkt, sizeof(pkt), 8u, MT6639_RXD_GROUP3_VALID, 0u, 6u, 120u,
                                        bssid1, "HomeWiFi_2G", 6u, true, false, false, 0u);
    inject_rx_desc(arena, MT6639_OFF_RX4_RING, MT6639_OFF_RX4_BUFS, 0u, pkt, l0);

    uint32_t l1 = build_mock_rxd_beacon(pkt, sizeof(pkt), 5u, 0x1Fu, 1u, 149u, 90u,
                                        bssid2, "Office_5G_WiFi7", 149u, true, true, false, 450u);
    const uint32_t probe_frame_offset = MT6639_RXD_SIZE + 4u * 16u + 96u + 2u;
    memcpy(pkt + probe_frame_offset + 4u, sta.mac, 6u);
    inject_rx_desc(arena, MT6639_OFF_RX4_RING, MT6639_OFF_RX4_BUFS, 1u, pkt, l1);

    uint32_t l2 = build_mock_rxd_beacon(pkt, sizeof(pkt), 8u, MT6639_RXD_GROUP2_VALID | MT6639_RXD_GROUP3_VALID,
                                        0u, 36u, 140u, bssid3, "RevealedOpen5G", 36u, false, false, false, 0u);
    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 0u, pkt, l2);

    uint32_t l_rx6 = build_mock_rxd_beacon(pkt, sizeof(pkt), 8u,
                                           MT6639_RXD_GROUP2_VALID | MT6639_RXD_GROUP3_VALID,
                                           0u, 11u, 130u, bssid4, "RealAir_RX6_SWFrame", 11u, true, false, false, 0u);
    mt6639_put_le32(pkt + 0u, (l_rx6 & 0xFFFFu) | ((uint32_t)MT6639_RX_SW_PKT_TYPE_FRAME << 16u));
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS, hw.rx6_next, pkt, l_rx6);

    uint8_t evt[64];
    memset(evt, 0, sizeof(evt));
    uint16_t evt_len = 28u;
    mt6639_put_le32(evt + 0u, (32u + evt_len) | ((uint32_t)MT6639_RX_SW_PKT_TYPE_EVENT << 16u));
    mt6639_put_le16(evt + 32u, evt_len);
    mt6639_put_le16(evt + 34u, 0x3800u);
    evt[36u] = MT6639_UNI_EVENT_ID_SCAN_DONE;
    evt[38u] = MT6639_UNI_EVT_OPT_UNI_EVT;
    evt[44u] = sta.scan_seq;
    mt6639_put_le16(evt + 48u, MT6639_UNI_EVT_SCAN_DONE_TAG_BASIC);
    mt6639_put_le16(evt + 50u, 12u);
    evt[52u] = 22u;
    mt6639_put_le32(evt + 56u, 37u);
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS,
                   (hw.rx6_next + 1u) % MT6639_RX6_DESC_COUNT, evt, 32u + evt_len);

    uint8_t scratch[4096];
    MockCbState cbs;
    memset(&cbs, 0, sizeof(cbs));
    Mt6639StaCallbacks cb = { &cbs, mock_on_eth_rx, mock_on_conn_done, mock_on_link_lost, NULL };

    bool done = mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                         scratch, sizeof(scratch), 16u, 2500ULL, &cb);
    assert(done && sta.bss_count == 4u);
    /* Idle ScanDone must deactivate BSSINFO(0) -> DEVINFO(0) in reverse order */
    assert(!sta.bss_active && m.bss_ops_cnt == 4u && m.bss_ops_log[2] == 0x0200u && m.bss_ops_log[3] == 0x0100u);
    assert((sta.bss[0].sec_flags & MT6639_SEC_WPA2_PSK) != 0u);
    assert((sta.bss[1].sec_flags & MT6639_SEC_WPA3) != 0u && (sta.bss[1].sec_flags & MT6639_SEC_WPA2_PSK) == 0u);
    assert(sta.bss[0].last_direct_probe_scan == 0u);
    assert(sta.bss[1].last_direct_probe_scan == sta.last_scan_done_seq);
    assert(sta.bss[1].ie_len > 384u);
    struct sheng_wifi_scan_result scan_record = {0};
    sheng_wifi_scan_result_stamp(&scan_record, sta.bss[1].ie, sta.bss[1].ie_len,
                                0u, 1u, SHENG_WIFI_SCAN_RESULT_BYTES);
    assert(scan_record.elements_length == sta.bss[1].ie_len);
    sheng_wifi_scan_result_stamp(&scan_record, sta.bss[1].ie, sta.bss[1].ie_len,
                                0u, 1u, SHENG_WIFI_SCAN_ELEMENTS + 3u);
    assert(scan_record.elements_length == 0u); /* No partial SSID IE */

    /* 4. Open 5 GHz Network Join ("RevealedOpen5G", ch 36) + Auth/Assoc + TX0/RX4 Ethernet round-trip */
    assert(mt6639_sta_start_scan(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                 NULL, 0u, NULL, 0u, 2800ULL) == MT6639_OK);
    int jrc = mt6639_sta_connect(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                 (const uint8_t *)"RevealedOpen5G", 14u, NULL, NULL, 0u, 3000ULL);
    assert(jrc == MT6639_JOIN_OK);
    assert(sta.conn_state == MT6639_CONN_WAIT_CH_GRANT && !sta.tx_mgmt_sent);
    assert(m.last_tx15_len == 76u && mt6639_le32(m.last_tx15_pkt + 68u) == 4000u);
    assert(!sta.scanning && !sta.scan_in_flight && sta.scans_cancelled == 1u);
    const uint8_t cancel[12] = {sta.scan_seq, 0u, 0u, 0u, 2u, 0u, 8u, 0u};
    assert(memcmp(m.scan_cancel, cancel, sizeof(cancel)) == 0);
    assert(m.scan_cancel_tx_order > 0u && m.scan_cancel_tx_order < m.join_channel_tx_order);
    const uint32_t scans_done_before_cancel = sta.scans_done;
    /* Completion from a previous scan and late completion of the cancelled scan are ignored. */
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS, hw.rx6_next, evt, 32u + evt_len);
    assert(!mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                    scratch, sizeof(scratch), 16u, 3001ULL, &cb));
    evt[44u] = sta.scan_seq;
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS, hw.rx6_next, evt, 32u + evt_len);
    assert(!mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                    scratch, sizeof(scratch), 16u, 3002ULL, &cb));
    assert(sta.scans_done == scans_done_before_cancel);
    assert(sta.conn_state == MT6639_CONN_WAIT_CH_GRANT && !sta.tx_mgmt_sent);
    assert(m.last_tx15_len == 76u && mt6639_le16(m.last_tx15_pkt + 34u) == 0x27u);
    assert(m.last_tx15_pkt[59] == 0u && m.last_tx15_pkt[61] == 0u && m.last_tx15_pkt[62] == 36u);
    assert(mt6639_le16(m.last_tx15_pkt + 54u) == 24u && m.last_tx15_pkt[72] == 0xffu);
    inject_cnm_grant(arena, &hw, &sta, (uint8_t)(sta.conn_cnm_token + 1u), 0u);
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                  scratch, sizeof(scratch), 16u, 3003ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_WAIT_CH_GRANT && !sta.tx_mgmt_sent);
    assert(m.join_rlm_tx_order == 0u);
    const uint32_t tx_before_grant = m.tx15_cmds;
    inject_cnm_grant(arena, &hw, &sta, sta.conn_cnm_token, 1u);
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                  scratch, sizeof(scratch), 16u, 3004ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_AUTH_SENT);
    assert(sta.conn_hw_band == 1u && sta.conn_channel == 36u);
    assert(m.join_rlm_tx_order == tx_before_grant + 1u && m.tx15_cmds == tx_before_grant + 3u);
    const uint8_t join_rlm[] = {
        0, 0, 0, 0,
        2, 0, 16, 0, 36, 36, 0, 0, 1, 1, 0, 0, MT6639_BAND_5G, 0, 0, 0,
        3, 0, 8, 0, 0, 0, 0, 0,
        0x17, 0, 20, 0, 1, 0, 0, 0, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    };
    assert(sizeof(join_rlm) == sizeof(m.join_rlm));
    assert(memcmp(m.join_rlm, join_rlm, sizeof(join_rlm)) == 0);
    assert(m.last_bssinfo_connect_len == 0u); /* Full BSSINFO waits for AssocResp. */
    assert_starec_update(&m, bssid3, 0u, 0u, 0x03u, MT6639_BAND_5G);
    /* Last TX15 packet must be 32B TXD + 30B 802.11 Auth Req */
    assert(m.last_tx15_len == 62u);
    assert((mt6639_le32(m.last_tx15_pkt) & 0xFFFFu) == 62u);
    assert((mt6639_le32(m.last_tx15_pkt) >> 25u) == MT6639_TXD_Q_MCU_CMD_ALTX);
    assert((mt6639_le32(m.last_tx15_pkt + 4u) & 0xfe003fffu) == (0x80001000u | MT6639_STA_AP_WLAN_IDX)); /* FIXED_RATE=1, hw=1, widx=2 */
    assert((mt6639_le32(m.last_tx15_pkt + 8u) & (1u << 9u)) == 0u);          /* Auth leaves RTS to LMAC. */
    assert(mt6639_le32(m.last_tx15_pkt + 12u) == ((1u << 31u) | (1u << 16u) | (15u << 11u)));
    assert(mt6639_le32(m.last_tx15_pkt + 20u) == 0x220u);
    assert(mt6639_le32(m.last_tx15_pkt + 24u) == ((1u << 2u) | (1u << 3u) | (1u << 4u) | (MT6639_TXD_FIXED_RATE_OFDM_6M_SPE << 16u) | (0x8u << 22u)));
    assert(mt6639_le16(m.last_tx15_pkt + 32u) == 0x00B0u);
    assert(mt6639_le16(m.last_tx15_pkt + 32u + 22u) == 0x0010u);

    /* An IE claiming ch 36 cannot turn a ch 40 RXD into proof of channel residency. */
    uint32_t auth_bcn = build_mock_rxd_beacon(pkt, sizeof(pkt), 8u, 0u, 0u, 40u, 140u,
                                              bssid3, "RevealedOpen5G", 36u, false, false, false, 0u);
    (void)mt6639_sta_ingest_rx_frame_cb(&sta, pkt, auth_bcn, 3005ULL, &cb);
    assert(sta.auth_channel_beacons == 0u && sta.auth_target_beacons == 0u);
    const uint8_t other_bssid[6] = { 0x02, 0x36, 0xAB, 0xCD, 0xEF, 0x01 };
    auth_bcn = build_mock_rxd_beacon(pkt, sizeof(pkt), 8u, 0u, 0u, 36u, 140u,
                                     other_bssid, "OtherAP", 36u, false, false, false, 0u);
    (void)mt6639_sta_ingest_rx_frame_cb(&sta, pkt, auth_bcn, 3006ULL, &cb);
    assert(sta.auth_channel_beacons == 1u && sta.auth_target_beacons == 0u);
    auth_bcn = build_mock_rxd_beacon(pkt, sizeof(pkt), 8u, 0u, 0u, 36u, 140u,
                                     bssid3, "RevealedOpen5G", 36u, false, false, false, 0u);
    (void)mt6639_sta_ingest_rx_frame_cb(&sta, pkt, auth_bcn, 3007ULL, &cb);
    (void)mt6639_sta_ingest_rx_frame_cb(&sta, pkt, auth_bcn, 3017ULL, &cb);
    assert(sta.auth_channel_beacons == 3u && sta.auth_target_beacons == 2u);
    assert(sta.auth_first_target_beacon_ms == 3007ULL && sta.auth_last_target_beacon_ms == 3017ULL);

    const uint8_t cnm_query_seq = 0x70u;
    const uint8_t cnm_query_body[] = {0, 0, 0, 0, 2, 0, 4, 0};
    assert(mt6639_build_uni_cnm_get_info(tmp, sizeof(tmp), cnm_query_seq) == 56u);
    assert(mt6639_le16(tmp + 34u) == 0x27u && tmp[39] == cnm_query_seq && tmp[43] == MT6639_UNI_CMD_OPT_UNI_CMD);
    assert(memcmp(tmp + 48u, cnm_query_body, sizeof(cnm_query_body)) == 0);
    assert(mt6639_build_uni_cnm_ch_abort(tmp, sizeof(tmp), 0x72u, 0u, 3u, MT6639_DBDC_BAND_AUTO) == 64u);
    assert(mt6639_le16(tmp + 34u) == 0x27u && tmp[43] == (MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY));

    const uint8_t cnm_info_tags[] = {
        1, 0, 24, 0, 1, 1, 2, 1,
        44, 1, 1, 42, 0, 1, 2, 0, /* first channel belongs to BSS 1 */
        36, 1, 3, 42, 0, 1, 1, 0, /* BSS 0 channel */
        2, 0, 20, 0, 1, 0, 0, 0,
        0, 1, 1, 1, 36, 1, 0, 1, 1, 1, 0, 0
    };
    uint8_t cnm_info[48u + sizeof(cnm_info_tags)] = {0};
    mt6639_put_le32(cnm_info, sizeof(cnm_info) | ((uint32_t)MT6639_RX_SW_PKT_TYPE_EVENT << 16u));
    mt6639_put_le16(cnm_info + 32u, (uint16_t)(sizeof(cnm_info) - 32u));
    mt6639_put_le16(cnm_info + 34u, 0x3800u);
    cnm_info[36] = MT6639_UNI_EVENT_ID_CNM;
    cnm_info[37] = cnm_query_seq;
    cnm_info[38] = MT6639_UNI_EVT_OPT_UNI_EVT | MT6639_UNI_EVT_OPT_UNSOLICITED;
    memcpy(cnm_info + 48u, cnm_info_tags, sizeof(cnm_info_tags));
    Mt6639StaState cnm_sta = {0};
    cnm_sta.conn_state = MT6639_CONN_AUTH_SENT;
    cnm_sta.auth_cnm.seq = cnm_query_seq;
    (void)mt6639_sta_ingest_rx6_pkt(&cnm_sta, cnm_info, sizeof(cnm_info), 3018ULL);
    assert(!cnm_sta.auth_cnm.received);
    cnm_info[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    (void)mt6639_sta_ingest_rx6_pkt(&cnm_sta, cnm_info, sizeof(cnm_info), 3019ULL);
    assert(cnm_sta.auth_cnm.received && cnm_sta.auth_cnm.station_reported);
    assert(cnm_sta.auth_cnm.station[4] == 36u && cnm_sta.auth_cnm.station[7] == 1u);
    assert(cnm_sta.auth_cnm.bands[1].reported && cnm_sta.auth_cnm.bands[1].first_channel == 44u);
    assert(cnm_sta.auth_cnm.bands[1].station_channel == 36u);

    const uint8_t power_seq = 0x71u;
    const uint8_t power_query_body[] = {0, 0, 0, 0, 7, 0, 8, 0, 7, 5, 1, 0};
    assert(mt6639_build_uni_tx_power_query(tmp, sizeof(tmp), power_seq, 1u) == 60u);
    assert(mt6639_le16(tmp + 34u) == 0x2bu && tmp[39] == power_seq && tmp[43] == MT6639_UNI_CMD_OPT_UNI_CMD);
    assert(memcmp(tmp + 48u, power_query_body, sizeof(power_query_body)) == 0);

    uint8_t power_event[48u + 28u] = {0};
    mt6639_put_le32(power_event, sizeof(power_event) | ((uint32_t)MT6639_RX_SW_PKT_TYPE_EVENT << 16u));
    mt6639_put_le16(power_event + 32u, (uint16_t)(sizeof(power_event) - 32u));
    mt6639_put_le16(power_event + 34u, 0x3800u);
    power_event[36] = 0x2au;
    power_event[37] = power_seq;
    power_event[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    uint8_t *power_tag = power_event + 48u;
    mt6639_put_le16(power_tag, 5u);
    mt6639_put_le16(power_tag + 2u, 28u);
    power_tag[4] = 5u;
    power_tag[5] = 0u; /* Reply from the wrong hardware band. */
    power_tag[6] = 1u;
    power_tag[9] = (uint8_t)-12;
    power_tag[25] = 36u;
    cnm_sta.conn_hw_band = 1u;
    cnm_sta.auth_tx_power.seq = power_seq;
    (void)mt6639_sta_ingest_rx6_pkt(&cnm_sta, power_event, sizeof(power_event), 3020ULL);
    assert(!cnm_sta.auth_tx_power.received);
    power_tag[5] = 1u;
    (void)mt6639_sta_ingest_rx6_pkt(&cnm_sta, power_event, sizeof(power_event), 3021ULL);
    assert(cnm_sta.auth_tx_power.received && cnm_sta.auth_tx_power.channel_band == 1u);
    assert(cnm_sta.auth_tx_power.cck_1m == -12 && cnm_sta.auth_tx_power.ofdm_6m == 36);

    /* Inject RX6 FW_LOG (0x04), MBMC (0x28), SLEEP_NOTIFY (0x0B), and STATUS_TO_HOST (0x2D) TX_DONE */
    uint8_t fwlog[52] = {0};
    mt6639_put_le32(fwlog, (uint32_t)sizeof(fwlog) | (0x3800u << 16u));
    mt6639_put_le16(fwlog + 32u, (uint16_t)(sizeof(fwlog) - 32u));
    mt6639_put_le16(fwlog + 34u, 0x3800u);
    fwlog[36] = MT6639_UNI_EVENT_ID_FW_LOG_2_HOST;
    fwlog[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS, hw.rx6_next, fwlog, sizeof(fwlog));
    uint8_t mbmc_evt[56] = {0};
    mt6639_put_le32(mbmc_evt, (uint32_t)sizeof(mbmc_evt) | (0x3800u << 16u));
    mt6639_put_le16(mbmc_evt + 32u, (uint16_t)(sizeof(mbmc_evt) - 32u));
    mt6639_put_le16(mbmc_evt + 34u, 0x3800u);
    mbmc_evt[36] = MT6639_UNI_EVENT_ID_MBMC;
    mbmc_evt[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    mt6639_put_le16(mbmc_evt + 48u, MT6639_UNI_EVT_MBMC_TAG_SWITCH_DONE);
    mt6639_put_le16(mbmc_evt + 50u, 8u);
    mbmc_evt[52] = 1u;    /* ucMBMCCmdSuccess */
    mbmc_evt[53] = 0x01u; /* ucBssIndexValidBitmap */
    mt6639_put_le16(mbmc_evt + 54u, 0x0001u); /* u2UsedBssBandIndexBitmap */
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS,
                   (hw.rx6_next + 1u) % MT6639_RX6_DESC_COUNT, mbmc_evt, sizeof(mbmc_evt));
    uint8_t slp[56] = {0};
    mt6639_put_le32(slp, (uint32_t)sizeof(slp) | (0x3800u << 16u));
    mt6639_put_le16(slp + 32u, (uint16_t)(sizeof(slp) - 32u));
    mt6639_put_le16(slp + 34u, 0x3800u);
    slp[36] = MT6639_UNI_EVENT_ID_SLEEP_NOTIFY;
    slp[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS,
                   (hw.rx6_next + 2u) % MT6639_RX6_DESC_COUNT, slp, sizeof(slp));
    uint8_t txdone[80] = {0};
    mt6639_put_le32(txdone, (uint32_t)sizeof(txdone) | (0x3800u << 16u));
    mt6639_put_le16(txdone + 32u, (uint16_t)(sizeof(txdone) - 32u));
    mt6639_put_le16(txdone + 34u, 0x3800u);
    txdone[36] = MT6639_UNI_EVENT_ID_STATUS_TO_HOST;
    txdone[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    mt6639_put_le16(txdone + 48u, MT6639_UNI_EVT_STATUS_TAG_TX_DONE);
    mt6639_put_le16(txdone + 50u, 32u);
    txdone[52] = 0x20u; /* pid=32 */
    txdone[53] = 0u;    /* status=SUCCESS */
    mt6639_put_le16(txdone + 54u, 7u); /* sn=7 */
    txdone[56] = 1u;    /* widx=1 */
    txdone[57] = 2u;    /* cnt=2 */
    mt6639_put_le16(txdone + 58u, 0x004Bu); /* OFDM 6M */
    txdone[66] = 0u;    /* flush=0 */
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS,
                   (hw.rx6_next + 3u) % MT6639_RX6_DESC_COUNT, txdone, sizeof(txdone));
    uint32_t unhandled_before = sta.rx6_unhandled_evts;
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 3020ULL, &cb);
    assert(sta.rx6_fw_log_evts == 1u && sta.rx6_mbmc_evts == 2u && sta.mbmc_enabled);
    assert(sta.mbmc_switch_ok == 1u && sta.mbmc_bss_bitmap == 0x01u && sta.mbmc_band_bitmap == 0x0001u);
    assert(sta.rx6_sleep_notify_evts == 1u);
    assert(sta.rx6_unhandled_evts == unhandled_before);
    assert(sta.rx6_tx_done_evts == 1u && sta.last_tx_done_pid == 32u && sta.last_tx_done_status == 0u);
    assert(sta.last_tx_done_sn == 7u && sta.last_tx_done_widx == 1u && sta.last_tx_done_cnt == 2u);
    assert(sta.last_tx_done_rate == 0x004Bu && sta.last_tx_done_flush == 0u);

    /* Inject 802.11 Auth Resp (seq=2, status=0) on RX5 slot 1 */
    uint8_t auth_resp[30];
    memset(auth_resp, 0, sizeof(auth_resp));
    mt6639_put_le16(auth_resp + 0u, 0x00B0u);
    memcpy(auth_resp + 4u,  mac,    6u);
    memcpy(auth_resp + 10u, bssid3, 6u);
    memcpy(auth_resp + 16u, bssid3, 6u);
    mt6639_put_le16(auth_resp + 26u, 2u); /* seq=2 */
    mt6639_put_le16(auth_resp + 28u, 0u); /* status=0 */
    uint32_t ar_len = build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, auth_resp, sizeof(auth_resp));
    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 1u, pkt, ar_len);
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 3050ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_ASSOC_SENT);
    assert_starec_update(&m, bssid3, 1u, 0u, 0x01u, MT6639_BAND_5G);
    assert(mt6639_le16(m.last_tx15_pkt + 32u) == 0x0000u); /* Assoc Req */
    assert((mt6639_le32(m.last_tx15_pkt + 8u) & (1u << 9u)) == 0u);
    assert(mt6639_le32(m.last_tx15_pkt + 12u) == ((1u << 31u) | (2u << 16u) | (15u << 11u)));
    assert(mt6639_le16(m.last_tx15_pkt + 32u + 22u) == 0x0020u);

    /* Inject 802.11 Assoc Resp (status=0, AID=0xC007 -> 7) on RX5 slot 2 */
    uint8_t assoc_resp[30];
    memset(assoc_resp, 0, sizeof(assoc_resp));
    mt6639_put_le16(assoc_resp + 0u, 0x0010u); /* Subtype=1 AssocResp */
    memcpy(assoc_resp + 4u,  mac,    6u);
    memcpy(assoc_resp + 10u, bssid3, 6u);
    memcpy(assoc_resp + 16u, bssid3, 6u);
    mt6639_put_le16(assoc_resp + 26u, 0u);
    mt6639_put_le16(assoc_resp + 28u, 0xC007u);
    uint32_t asr_len = build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, assoc_resp, sizeof(assoc_resp));
    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 2u, pkt, asr_len);
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 3100ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_UP);
    assert(sta.conn_aid == 7u);
    assert(sta.conn_pm_enabled && !sta.conn_cnm_active);
    assert(m.bssinfo_pm_enable_cnt == 1u && m.last_bssinfo_pm_enable[10] == 1u);
    assert(m.pm_enable_tx_order < m.ps_tx_order && m.ps_tx_order < m.cnm_abort_tx_order);
    /* Post-AssocResp BSSINFO_BASIC MUST be MEDIA_STATE_CONNECTED (0) */
    assert(m.last_bssinfo_connect_len == 132u);
    assert(m.last_bssinfo_connect[4u + 12u] == MT6639_MEDIA_STATE_CONNECTED);
    assert(mt6639_le16(m.last_bssinfo_connect + 4u + 32u + 16u) == MT6639_UNI_BSSINFO_TAG_PROTECT);
    assert(mt6639_le16(m.last_bssinfo_connect + 4u + 32u + 16u + 8u) == MT6639_UNI_BSSINFO_TAG_IFS_TIME);
    assert(mt6639_le16(m.last_bssinfo_connect + 4u + 32u + 16u + 8u + 20u) == MT6639_UNI_BSSINFO_TAG_RATE);
    assert(mt6639_le16(m.last_bssinfo_connect + 4u + 32u + 16u + 8u + 20u + 4u) == MT6639_RATE_SET_OP_5G);
    assert(mt6639_le16(m.last_bssinfo_connect + 4u + 32u + 16u + 8u + 20u + 6u) == MT6639_RATE_SET_BASIC_5G);
    assert_starec_update(&m, bssid3, 2u, 7u, 0x01u, MT6639_BAND_5G);
    assert(cbs.conn_done_count == 1u && cbs.last_conn_res == MT6639_JOIN_OK);

    /* TX0 Ethernet frame (unencrypted Open) */
    uint8_t arp[60];
    memset(arp, 0x42, sizeof(arp));
    memset(arp, 0xFF, 6u);
    memcpy(arp + 6u, mac, 6u);
    arp[12] = 0x08u; arp[13] = 0x06u;
    assert(mt6639_sta_tx_eth(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, arp, sizeof(arp)) == MT6639_OK);
    assert(m.tx0_pkts == 1u && m.last_tx0_frame_len == sizeof(arp));
    assert((mt6639_le32(m.last_tx0_txd + 0u) & 0xFFFFu) == 32u + sizeof(arp));
    assert(((mt6639_le32(m.last_tx0_txd + 0u) >> 16u) & 0x7Fu) == 14u); /* ET_OFF = (12+16)>>1 = 14 */
    assert((mt6639_le32(m.last_tx0_txd + 12u) & (1u << 1u)) == 0u);     /* PROTECTED = 0 */

    /* RX HDR_TRAN=1 Ethernet frame delivery */
    uint32_t rx_eth_len = build_mock_rxd_raw_frame(pkt, sizeof(pkt), true, arp, sizeof(arp));
    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 3u, pkt, rx_eth_len);
    /* RX HDR_TRAN=0 802.11 FromDS + LLC/SNAP frame delivery */
    uint8_t dot11_data[24u + 8u + 46u];
    memset(dot11_data, 0, sizeof(dot11_data));
    mt6639_put_le16(dot11_data + 0u, 0x0208u); /* Type=Data(2), FromDS=1 */
    memcpy(dot11_data + 4u,  mac,    6u);      /* DA */
    memcpy(dot11_data + 10u, bssid3, 6u);      /* BSSID */
    memcpy(dot11_data + 16u, bssid3, 6u);      /* SA */
    dot11_data[24] = 0xAAu; dot11_data[25] = 0xAAu; dot11_data[26] = 0x03u;
    dot11_data[30] = 0x08u; dot11_data[31] = 0x00u; /* IPv4 */
    memset(dot11_data + 32u, 0x99, 46u);
    uint32_t rx_11_len = build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, dot11_data, sizeof(dot11_data));
    inject_rx_desc(arena, MT6639_OFF_RX5_RING, MT6639_OFF_RX5_BUFS, 4u, pkt, rx_11_len);
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 3150ULL, &cb);
    assert(cbs.eth_rx_count == 2u);
    assert(cbs.last_eth_rx_len == 60u && cbs.last_eth_rx[12] == 0x08u && cbs.last_eth_rx[13] == 0x00u);

    mt6639_sta_disconnect(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta);
    assert(sta.conn_state == MT6639_CONN_IDLE && !sta.conn_pm_enabled && m.bssinfo_pm_disable_cnt == 1u);

    /* 5. Full WPA2-PSK Join + 4-Way Handshake + PTK/GTK Install + Encrypted TX + Deauth */
    const char *pass = "MySecretWifiPass";
    jrc = mt6639_sta_connect(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                             (const uint8_t *)"HomeWiFi_2G", 11u, NULL, pass, (uint8_t)strlen(pass), 4000ULL);
    assert(jrc == MT6639_JOIN_OK && sta.conn_state == MT6639_CONN_WAIT_CH_GRANT && sta.conn_is_wpa2);
    inject_cnm_grant(arena, &hw, &sta, sta.conn_cnm_token, 0u);
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                  scratch, sizeof(scratch), 16u, 4001ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_AUTH_SENT && sta.conn_hw_band == 0u);
    /* Verify 2.4 GHz Auth uses CCK_1M_SPE (7), FR_BW=0x8, VTA=0, Q_IDX=16, and 2.4G STAREC rate sets */
    assert((mt6639_le32(m.last_tx15_pkt) >> 25u) == MT6639_TXD_Q_MCU_CMD_ALTX);
    assert(mt6639_le32(m.last_tx15_pkt + 24u) == ((1u << 2u) | (1u << 3u) | (1u << 4u) | (MT6639_TXD_FIXED_RATE_CCK_1M_SPE << 16u) | (0x8u << 22u)));
    assert_starec_update(&m, bssid1, 0u, 0u, 0x03u, MT6639_BAND_2G4);

    /* Auth Resp + Assoc Resp on RX4 */
    memcpy(auth_resp + 10u, bssid1, 6u); memcpy(auth_resp + 16u, bssid1, 6u);
    inject_rx_desc(arena, MT6639_OFF_RX4_RING, MT6639_OFF_RX4_BUFS, 2u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, auth_resp, sizeof(auth_resp)));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 4050ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_ASSOC_SENT);

    memcpy(assoc_resp + 10u, bssid1, 6u); memcpy(assoc_resp + 16u, bssid1, 6u);
    inject_rx_desc(arena, MT6639_OFF_RX4_RING, MT6639_OFF_RX4_BUFS, 3u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, assoc_resp, sizeof(assoc_resp)));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 4100ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_EAPOL_M1 && sta.conn_cnm_active && !sta.conn_pm_enabled);

    /* Mock AP sends EAPOL M1 (wrapped in HDR_TRAN=1 Ethernet 0x888E) */
    uint8_t anonce[32];
    for (uint32_t i = 0u; i < 32u; ++i) anonce[i] = (uint8_t)(0xA0u + i);
    uint8_t m1_eth[14u + 99u];
    memset(m1_eth, 0, sizeof(m1_eth));
    memcpy(m1_eth + 0u, mac, 6u);
    memcpy(m1_eth + 6u, bssid1, 6u);
    m1_eth[12] = 0x88u; m1_eth[13] = 0x8Eu;
    uint8_t *m1 = m1_eth + 14u;
    m1[0] = 2u; m1[1] = 3u; m1[2] = 0u; m1[3] = 95u;
    m1[4] = 2u; /* RSN */
    m1[5] = 0x00u; m1[6] = 0x8Au; /* Pairwise | Ack | DescVer=2 */
    m1[7] = 0u; m1[8] = 16u;
    m1[16] = 1u; /* replay = 1 */
    memcpy(m1 + 17u, anonce, 32u);
    inject_rx_desc(arena, MT6639_OFF_RX4_RING, MT6639_OFF_RX4_BUFS, 4u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), true, m1_eth, sizeof(m1_eth)));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 4150ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_EAPOL_M3);
    assert(sta.tx_eapol_sent == 1u);
    assert(m.last_tx0_frame[12] == 0x88u && m.last_tx0_frame[13] == 0x8Eu);
    assert((mt6639_le32(m.last_tx0_txd + 12u) & (1u << 1u)) == 0u);  /* M2 MUST be unencrypted! */
    assert((mt6639_le32(m.last_tx0_txd + 12u) & (1u << 28u)) != 0u); /* EAPOL MUST set BA_DISABLE (DW3 BIT28) */

    /* Save SNonce from M2 #1, then inject retransmitted M1 #2 with same ANonce + replay=2:
     * IEEE 802.11i requires preserving SNonce & PTK so an in-flight M3 computed from M2 #1 still verifies! */
    uint8_t sta_snonce_first[32];
    memcpy(sta_snonce_first, m.last_tx0_frame + 14u + 17u, 32u);
    m1[16] = 2u; /* replay = 2, same ANonce */
    inject_rx_desc(arena, MT6639_OFF_RX4_RING, MT6639_OFF_RX4_BUFS, 5u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), true, m1_eth, sizeof(m1_eth)));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 4170ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_EAPOL_M3);
    assert(sta.tx_eapol_sent == 2u);
    assert(memcmp(m.last_tx0_frame + 14u + 17u, sta_snonce_first, 32u) == 0);
    assert(m.last_tx0_frame[14u + 16u] == 2u);

    /* Mock AP verifies STA's M2 MIC independently (using SNonce from M2 #1!), wraps GTK, and sends EAPOL M3 */
    uint8_t ap_pmk[32], ap_ptk[48];
    assert(mt6639_derive_wpa2_pmk((const uint8_t *)"HomeWiFi_2G", 11u, pass, strlen(pass), ap_pmk));
    mt6639_derive_ptk_384(ap_pmk, bssid1, mac, anonce, sta_snonce_first, ap_ptk);
    assert(mt6639_eapol_verify_mic(ap_ptk, m.last_tx0_frame + 14u, m.last_tx0_frame_len - 14u));

    uint8_t gtk[16];
    for (uint32_t i = 0u; i < 16u; ++i) gtk[i] = (uint8_t)(0x55u + i);
    uint8_t kde_plain[24];
    memset(kde_plain, 0xDD, sizeof(kde_plain)); /* 1-byte pad at end if needed; 24B = 3*8B exact */
    kde_plain[0] = 0xDDu; kde_plain[1] = 22u;
    kde_plain[2] = 0x00u; kde_plain[3] = 0x0Fu; kde_plain[4] = 0xACu; kde_plain[5] = 0x01u;
    kde_plain[6] = 0x01u; kde_plain[7] = 0x00u; /* GTK KeyID = 1 */
    memcpy(kde_plain + 8u, gtk, 16u);
    uint8_t wrapped_kde[32];
    test_aes_key_wrap(ap_ptk + 16u, kde_plain, 3u, wrapped_kde);

    uint8_t m3_eth[14u + 99u + 32u];
    memset(m3_eth, 0, sizeof(m3_eth));
    memcpy(m3_eth + 0u, mac, 6u);
    memcpy(m3_eth + 6u, bssid1, 6u);
    m3_eth[12] = 0x88u; m3_eth[13] = 0x8Eu;
    uint8_t *m3 = m3_eth + 14u;
    m3[0] = 2u; m3[1] = 3u; m3[2] = 0u; m3[3] = (uint8_t)(95u + 32u);
    m3[4] = 2u;
    m3[5] = 0x13u; m3[6] = 0xCAu; /* Enc | Secure | MIC | Ack | Install | Pairwise | Ver=2 */
    m3[7] = 0u; m3[8] = 16u;
    m3[16] = 3u; /* replay = 3 */
    memcpy(m3 + 17u, anonce, 32u);
    m3[97] = 0u; m3[98] = 32u;
    memcpy(m3 + 99u, wrapped_kde, 32u);
    uint8_t m3_mic[20];
    mt6639_hmac_sha1(ap_ptk, 16u, m3, 99u + 32u, m3_mic);
    memcpy(m3 + 81u, m3_mic, 16u);

    uint32_t unhand_before_m3 = sta.rx6_unhandled_evts;
    assert(sta.rx6_add_key_done_evts == 0u);

    inject_rx_desc(arena, MT6639_OFF_RX4_RING, MT6639_OFF_RX4_BUFS, 6u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), true, m3_eth, sizeof(m3_eth)));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 4200ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_UP);
    assert(sta.conn_ptk_installed && sta.conn_gtk_installed && sta.conn_gtk_id == 1u);
    assert(sta.conn_pm_enabled && !sta.conn_cnm_active);
    assert(m.bssinfo_pm_enable_cnt == 2u && m.pm_enable_tx_order < m.ps_tx_order && m.ps_tx_order < m.cnm_abort_tx_order);
    assert(sta.rx6_add_key_done_evts == 1u);
    assert(sta.rx6_unhandled_evts == unhand_before_m3);
    assert(cbs.conn_done_count == 2u && cbs.last_conn_res == MT6639_JOIN_OK);
    assert(m.tx15_key_installs == 2u);
    assert(memcmp(m.installed_ptk, ap_ptk + 32u, 16u) == 0);
    assert(memcmp(m.installed_gtk, gtk, 16u) == 0);
    assert(m.installed_gtk_id == 1u);

    /* TX0 Ethernet ARP after PTK installed MUST set DW3.PROTECTED_FRAME = 1 and BA_DISABLE = 1 */
    assert(mt6639_sta_tx_eth(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, arp, sizeof(arp)) == MT6639_OK);
    assert((mt6639_le32(m.last_tx0_txd + 12u) & (1u << 1u)) != 0u);
    assert((mt6639_le32(m.last_tx0_txd + 12u) & (1u << 28u)) != 0u);
    /* Normal IPv4 TCP data frame MUST keep BA_DISABLE = 0 (allow A-MPDU aggregation) */
    uint8_t tcp_pkt[64];
    memset(tcp_pkt, 0, sizeof(tcp_pkt));
    memcpy(tcp_pkt + 0u, bssid1, 6u);
    memcpy(tcp_pkt + 6u, mac, 6u);
    tcp_pkt[12] = 0x08u; tcp_pkt[13] = 0x00u; /* IPv4 */
    tcp_pkt[14] = 0x45u; tcp_pkt[23] = 6u;    /* TCP */
    assert(mt6639_sta_tx_eth(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta, tcp_pkt, sizeof(tcp_pkt)) == MT6639_OK);
    assert((mt6639_le32(m.last_tx0_txd + 12u) & (1u << 1u)) != 0u);
    assert((mt6639_le32(m.last_tx0_txd + 12u) & (1u << 28u)) == 0u);

    /* RX6 hardware reports (MSDU_REPORT pkt_type=6) and STATISTICS(0x23) / BA_OFFLOAD(0x2C) must not spam unhandled */
    uint32_t unhand_before_hw = sta.rx6_unhandled_evts;
    uint8_t msdu_rpt[64] = {0};
    mt6639_put_le32(msdu_rpt, (uint32_t)sizeof(msdu_rpt) | (6u << 27u)); /* RX_PKT_TYPE_MSDU_REPORT = 6 */
    msdu_rpt[36] = 0x03u; /* bogus byte that previously logged eid=0x03! */
    (void)mt6639_sta_ingest_rx6_pkt(&sta, msdu_rpt, sizeof(msdu_rpt), 4210ULL);
    uint8_t ba_evt[52] = {0};
    mt6639_put_le32(ba_evt, (uint32_t)sizeof(ba_evt) | (0x3800u << 16u));
    mt6639_put_le16(ba_evt + 32u, (uint16_t)(sizeof(ba_evt) - 32u));
    mt6639_put_le16(ba_evt + 34u, 0x3800u);
    ba_evt[36] = 0x2Cu; /* UNI_EVENT_ID_BA_OFFLOAD */
    ba_evt[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    (void)mt6639_sta_ingest_rx6_pkt(&sta, ba_evt, sizeof(ba_evt), 4211ULL);
    uint8_t stats_evt[52] = {0};
    mt6639_put_le32(stats_evt, (uint32_t)sizeof(stats_evt) | (0x3800u << 16u));
    mt6639_put_le16(stats_evt + 32u, (uint16_t)(sizeof(stats_evt) - 32u));
    mt6639_put_le16(stats_evt + 34u, 0x3800u);
    stats_evt[36] = 0x23u; /* UNI_EVENT_ID_STATISTICS */
    stats_evt[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    (void)mt6639_sta_ingest_rx6_pkt(&sta, stats_evt, sizeof(stats_evt), 4212ULL);
    assert(sta.rx6_hw_report_evts == 1u);
    assert(sta.rx6_ba_offload_evts == 1u);
    assert(sta.rx6_stats_evts == 1u);
    assert(sta.rx6_unhandled_evts == unhand_before_hw);

    /* Inject Deauth (reason=7) -> clean link_lost(7) */
    uint8_t deauth[26];
    memset(deauth, 0, sizeof(deauth));
    mt6639_put_le16(deauth + 0u, 0x00C0u);
    memcpy(deauth + 4u,  mac,    6u);
    memcpy(deauth + 10u, bssid1, 6u);
    memcpy(deauth + 16u, bssid1, 6u);
    mt6639_put_le16(deauth + 24u, 7u);
    inject_rx_desc(arena, MT6639_OFF_RX4_RING, MT6639_OFF_RX4_BUFS, 7u, pkt,
                   build_mock_rxd_raw_frame(pkt, sizeof(pkt), false, deauth, sizeof(deauth)));
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 4250ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_IDLE && !sta.conn_pm_enabled && m.bssinfo_pm_disable_cnt == 2u);
    assert(cbs.link_lost_count == 1u && cbs.last_link_reason == 7);

    /* 6. Verify 6 GHz RXD channel decoding + 6 GHz CH_GRANT (hw_band=2) + BEACON_TIMEOUT + CNM OPMODE_CHANGE */
    const uint8_t bssid6g[6] = { 0x6E, 0x66, 0x39, 0x06, 0x00, 0x05 };
    uint32_t l6g = build_mock_rxd_beacon(pkt, sizeof(pkt), 8u, MT6639_RXD_GROUP3_VALID, 0u, 182u, 150u,
                                         bssid6g, "Lab_6GHz_WiFi7", 0u, true, false, false, 0u);
    assert(mt6639_sta_ingest_rx_frame(&sta, pkt, l6g, 4300ULL));
    const Mt6639BssEntry *e6g = mt6639_sta_find_bss(&sta, (const uint8_t *)"Lab_6GHz_WiFi7", 14u, NULL, false);
    assert(e6g != NULL && e6g->band == MT6639_BAND_6G && e6g->channel == 5u && e6g->freq_mhz == 5975u);

    jrc = mt6639_sta_connect(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                             (const uint8_t *)"Lab_6GHz_WiFi7", 14u, NULL, pass, (uint8_t)strlen(pass), 5000ULL);
    assert(jrc == MT6639_JOIN_OK && sta.conn_state == MT6639_CONN_WAIT_CH_GRANT);
    /* Inject non-grant CNM OPMODE_CHANGE (tag=3) + BEACON_TIMEOUT (0x0C) + 6 GHz CH_GRANT (hw_band=2) */
    uint8_t cnm_op[56] = {0};
    mt6639_put_le32(cnm_op, (uint32_t)sizeof(cnm_op) | (0x3800u << 16u));
    mt6639_put_le16(cnm_op + 32u, (uint16_t)(sizeof(cnm_op) - 32u));
    mt6639_put_le16(cnm_op + 34u, 0x3800u);
    cnm_op[36] = MT6639_UNI_EVENT_ID_CNM;
    cnm_op[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    mt6639_put_le16(cnm_op + 48u, 3u); /* UNI_EVENT_CNM_TAG_OPMODE_CHANGE */
    mt6639_put_le16(cnm_op + 50u, 8u);
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS, hw.rx6_next, cnm_op, sizeof(cnm_op));
    uint8_t bcn_to[56] = {0};
    mt6639_put_le32(bcn_to, (uint32_t)sizeof(bcn_to) | (0x3800u << 16u));
    mt6639_put_le16(bcn_to + 32u, (uint16_t)(sizeof(bcn_to) - 32u));
    mt6639_put_le16(bcn_to + 34u, 0x3800u);
    bcn_to[36] = MT6639_UNI_EVENT_ID_BEACON_TIMEOUT;
    bcn_to[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    bcn_to[44] = 0u; /* bss=0 */
    mt6639_put_le16(bcn_to + 48u, 0u);
    mt6639_put_le16(bcn_to + 50u, 8u);
    bcn_to[52] = 5u; /* reason=5 */
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS,
                   (hw.rx6_next + 1u) % MT6639_RX6_DESC_COUNT, bcn_to, sizeof(bcn_to));
    uint32_t unhand2 = sta.rx6_unhandled_evts;
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 5005ULL, &cb);
    assert(sta.rx6_cnm_other_evts == 1u && sta.last_cnm_other_tag == 3u);
    assert(sta.rx6_bcn_timeout_evts == 1u && sta.last_bcn_timeout_bss == 0u && sta.last_bcn_timeout_reason == 5u);
    assert(sta.rx6_unhandled_evts == unhand2);
    /* Verify NO destructive 2000ms CH_ABORT/explicit-band retry + BSS_IS_ABSENCE (0x29) + CMD_RESULT (0x01) */
    uint8_t abs_evt[56] = {0};
    mt6639_put_le32(abs_evt, (uint32_t)sizeof(abs_evt) | (0x3800u << 16u));
    mt6639_put_le16(abs_evt + 32u, (uint16_t)(sizeof(abs_evt) - 32u));
    mt6639_put_le16(abs_evt + 34u, 0x3800u);
    abs_evt[36] = MT6639_UNI_EVENT_ID_BSS_IS_ABSENCE;
    abs_evt[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    mt6639_put_le16(abs_evt + 48u, 0u);
    mt6639_put_le16(abs_evt + 50u, 8u);
    abs_evt[52] = 0u;
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS, hw.rx6_next, abs_evt, sizeof(abs_evt));
    uint8_t cmd_res[52] = {0};
    mt6639_put_le32(cmd_res, (uint32_t)sizeof(cmd_res) | (0x3800u << 16u));
    mt6639_put_le16(cmd_res + 32u, (uint16_t)(sizeof(cmd_res) - 32u));
    mt6639_put_le16(cmd_res + 34u, 0x3800u);
    cmd_res[36] = MT6639_UNI_EVENT_ID_CMD_RESULT;
    cmd_res[38] = MT6639_UNI_EVT_OPT_UNI_EVT;
    mt6639_put_le16(cmd_res + 44u, 0x0027u);
    mt6639_put_le32(cmd_res + 48u, 0u);
    inject_rx_desc(arena, MT6639_OFF_RX6_RING, MT6639_OFF_RX6_BUFS,
                   (hw.rx6_next + 1u) % MT6639_RX6_DESC_COUNT, cmd_res, sizeof(cmd_res));
    const uint8_t tok_before = sta.conn_cnm_token;
    const uint32_t aborts_before = m.cnm_aborts;
    const uint32_t reqs_before = m.cnm_ch_reqs;
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 7005ULL, &cb);
    assert(sta.rx6_bss_absence_evts == 1u && sta.rx6_cmd_result_evts == 1u && sta.rx6_cmd_result_errs == 0u);
    cmd_res[37] = 0x31u;
    mt6639_put_le16(cmd_res + 44u, MT6639_UNI_CMD_ID_NVRAM_SETTINGS);
    mt6639_put_le32(cmd_res + 48u, 0x12345678u);
    (void)mt6639_sta_ingest_rx6_pkt(&sta, cmd_res, sizeof(cmd_res), 7005ULL);
    cmd_res[37] = 0x32u;
    mt6639_put_le32(cmd_res + 48u, 0u);
    (void)mt6639_sta_ingest_rx6_pkt(&sta, cmd_res, sizeof(cmd_res), 7005ULL);
    assert(sta.nvram_results == 2u && sta.nvram_result_errors == 1u);
    assert(sta.rx6_cmd_result_evts == 3u && sta.rx6_cmd_result_errs == 1u);
    assert(sta.first_cmd_errors[0].cid == MT6639_UNI_CMD_ID_NVRAM_SETTINGS);
    assert(sta.first_cmd_errors[0].seq == 0x31u && sta.first_cmd_errors[0].status == 0x12345678u);
    assert(sta.last_cmd_res_status == 0u);
    assert(sta.rx6_unhandled_evts == unhand2);
    assert(!sta.conn_cnm_retried && sta.conn_hw_band == MT6639_DBDC_BAND_AUTO && sta.conn_cnm_token == tok_before);
    assert(m.cnm_aborts == aborts_before && m.cnm_ch_reqs == reqs_before);
    assert(m.last_cnm_ch_req_hw_band == MT6639_DBDC_BAND_AUTO);
    inject_cnm_grant(arena, &hw, &sta, sta.conn_cnm_token, 2u); /* Band 2 = 6 GHz! */
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 7010ULL, &cb);
    assert(sta.conn_state == MT6639_CONN_AUTH_SENT && sta.conn_hw_band == 2u);
    assert((mt6639_le32(m.last_tx15_pkt + 4u) & 0xfe003fffu) == (0x80002000u | MT6639_STA_AP_WLAN_IDX)); /* FIXED_RATE=1, hw=2, widx=2 */
    mt6639_sta_disconnect(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta);
    assert(!sta.bss_active);
    assert(m.cnm_aborts == aborts_before + 1u);
    assert(m.last_cnm_abort_opt == (MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY));

    /* 7. Verify clean WAIT_CH_GRANT timeout without emitting explicit-band CH_REQ */
    jrc = mt6639_sta_connect(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                             (const uint8_t *)"RevealedOpen5G", 14u, NULL, NULL, 0u, 8000ULL);
    assert(jrc == MT6639_JOIN_OK && sta.conn_state == MT6639_CONN_WAIT_CH_GRANT);
    const uint32_t reqs_to = m.cnm_ch_reqs;
    const uint32_t conn_done_before = cbs.conn_done_count;
    (void)mt6639_sta_poll_rings_cb(&ops, arena, MT6639_DMA_PCI_BASE, &hw, &sta,
                                   scratch, sizeof(scratch), 16u, 8000ULL + MT6639_JOIN_GRANT_WAIT_MS, &cb);
    assert(sta.conn_state == MT6639_CONN_IDLE && sta.conn_last_result == MT6639_JOIN_TIMEOUT);
    assert(cbs.conn_done_count == conn_done_before + 1u && cbs.last_conn_res == MT6639_JOIN_TIMEOUT);
    assert(m.cnm_ch_reqs == reqs_to && m.last_cnm_ch_req_hw_band == MT6639_DBDC_BAND_AUTO);
    assert(m.last_cnm_abort_opt == (MT6639_UNI_CMD_OPT_UNI_CMD | MT6639_UNI_CMD_OPT_SET_QUERY));

    /* 8. V68 fast-path Ethernet RX filter + direct TXD composer + HT/VHT BA=64 vs HE/EHT BA=256 */
    {
        Mt6639StaState fsta;
        memset(&fsta, 0, sizeof(fsta));
        fsta.conn_state = MT6639_CONN_UP;
        fsta.conn_hw_band = 1u;
        fsta.conn_band = MT6639_BAND_5G;
        fsta.conn_is_qos = true;
        fsta.conn_ptk_installed = true;
        fsta.conn_has_ht = true;
        fsta.conn_has_vht = true;

        /* HT/VHT (non-HE) STAREC MUST use 64-MPDU BA window */
        uint8_t sbuf[384];
        uint32_t slen = mt6639_build_uni_starec_update_sta(sbuf, sizeof(sbuf), 1u, 0u, MT6639_STA_AP_WLAN_IDX, 2u, false, &fsta);
        uint16_t btl = 0u;
        const uint8_t *ba64 = find_tlv(sbuf + 48u, slen - 48u, 8u, MT6639_UNI_STAREC_TAG_BA_OFFLOAD, &btl);
        assert(ba64 && btl == 16u && ba64[4] == 1u && ba64[5] == 1u &&
               mt6639_le16(ba64 + 12u) == 64u && mt6639_le16(ba64 + 14u) == 64u);

        /* Fast-path RX accepts header-translated IPv4/TCP Ethernet-II frame with zero copy */
        uint8_t tcp_eth[64];
        memset(tcp_eth, 0, sizeof(tcp_eth));
        tcp_eth[12] = 0x08u; tcp_eth[13] = 0x00u; tcp_eth[14] = 0x45u; tcp_eth[23] = 6u;
        uint8_t raw[256];
        uint32_t rlen = build_mock_rxd_raw_frame(raw, sizeof(raw), true, tcp_eth, sizeof(tcp_eth));
        const uint8_t *eth_out = NULL;
        uint32_t eth_out_len = 0u;
        assert(mt6639_sta_try_fast_eth_rx(&fsta, raw, rlen, &eth_out, &eth_out_len));
        assert(eth_out == raw + MT6639_RXD_SIZE && eth_out_len == sizeof(tcp_eth));
        assert(fsta.rx_frames_eth_delivered == 1u);

        /* Fast-path RX MUST reject EAPOL (0x888E), raw 802.11 (HDR_TRAN=0), FCS error, and non-UP state */
        uint8_t eapol_eth[32];
        memset(eapol_eth, 0, sizeof(eapol_eth));
        eapol_eth[12] = 0x88u; eapol_eth[13] = 0x8Eu;
        uint32_t elen = build_mock_rxd_raw_frame(raw, sizeof(raw), true, eapol_eth, sizeof(eapol_eth));
        assert(!mt6639_sta_try_fast_eth_rx(&fsta, raw, elen, &eth_out, &eth_out_len));
        rlen = build_mock_rxd_raw_frame(raw, sizeof(raw), false, tcp_eth, sizeof(tcp_eth));
        assert(!mt6639_sta_try_fast_eth_rx(&fsta, raw, rlen, &eth_out, &eth_out_len));
        rlen = build_mock_rxd_raw_frame(raw, sizeof(raw), true, tcp_eth, sizeof(tcp_eth));
        mt6639_put_le32(raw + 12u, mt6639_le32(raw + 12u) | (1u << 24u)); /* FCS_ERROR */
        assert(!mt6639_sta_try_fast_eth_rx(&fsta, raw, rlen, &eth_out, &eth_out_len));
        mt6639_put_le32(raw + 12u, 0u);
        fsta.conn_state = MT6639_CONN_IDLE;
        assert(!mt6639_sta_try_fast_eth_rx(&fsta, raw, rlen, &eth_out, &eth_out_len));
        assert(fsta.rx_frames_eth_delivered == 1u);

        /* Direct TXD composer: TCP keeps BA enabled, ARP disables BA */
        uint8_t txd_tcp[32], txd_arp[32], arp_eth[42];
        memset(arp_eth, 0, sizeof(arp_eth));
        arp_eth[12] = 0x08u; arp_eth[13] = 0x06u;
        mt6639_sta_compose_eth_txd(&fsta, tcp_eth, sizeof(tcp_eth), txd_tcp);
        mt6639_sta_compose_eth_txd(&fsta, arp_eth, sizeof(arp_eth), txd_arp);
        assert((mt6639_le32(txd_tcp + 12u) & (1u << 1u)) != 0u && (mt6639_le32(txd_tcp + 12u) & (1u << 28u)) == 0u);
        assert((mt6639_le32(txd_arp + 12u) & (1u << 1u)) != 0u && (mt6639_le32(txd_arp + 12u) & (1u << 28u)) != 0u);
    }

    free(arena);
    printf("PASS: test_xring_mt6639_sta (MBMC DBDC, P2P Device, CH_ABORT opt=0x06, query opt=0x02, no 2s CH_REQ fallback, Open/WPA2-PSK, V68 fast-path/BA256, TX0/RX4/RX5/RX6/RX7)\n");
    return 0;
}
