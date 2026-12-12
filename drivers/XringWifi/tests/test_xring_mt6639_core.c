/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host unit tests for XringMt6639Core.h (Phase 2A + Phase 2B-1):
 *   1. L0/L1/L2 register address translation + CB_INFRA remap-first hardware ordering
 *   2. HW bring-up (Driver Own, ConnInfra E2, ROM 0x1D1E, L2 TOP_HCR=0x03010001)
 *   3. WFDMA0 TX15/RX6 ROM INIT_CMD_ID_ACCESS_REG round-trip (exact live 32B RXD + 0x0007 format)
 *   4. Full Patch V2 + Connac RAM firmware download against REAL extracted x12_dx3 firmware binaries
 *      (verifies exact section counts, byte totals, TX16 scatter streaming, WIFI_START entry 0x0091c000)
 *   5. MCU Ready bit (CONN_ON_MISC 0x3) + CMD_ID_GET_NIC_CAPABILITY_V2 (0x8A -> 0xEC) TLV parsing
 *   6. Negative bounds / malformed binary / timeout handling
 */
#include "XringMt6639Core.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct MockMt6639 {
    uint32_t cb_remap_wf;
    uint32_t cb_remap_bt;
    uint32_t lpctl;
    uint32_t wakepu;
    uint32_t conninfra_ver;
    uint32_t conn_on_misc;
    uint32_t romcode_idx;
    uint32_t crypto_own;
    uint32_t pcie2ap_0;
    uint32_t pcie2ap_1;
    uint32_t ap2wf_1;
    uint32_t conn_on_emi_addr;
    uint32_t emi_size_cr;
    uint32_t dbg_out_sel;
    uint32_t dbg_pc_sel;
    uint32_t dbg_gpr_sel;
    uint32_t dbg_pc_val;
    uint32_t dbg_lp_val;
    uint32_t pause_rx_q_th[6];
    uint32_t glo_cfg;
    uint32_t tx15_base, tx15_cnt, tx15_cidx, tx15_didx;
    uint32_t tx16_base, tx16_cnt, tx16_cidx, tx16_didx;
    uint32_t rx6_base,  rx6_cnt,  rx6_cidx,  rx6_didx;
    uint32_t tx16_chunks_seen;
    uint32_t tx16_bytes_seen;
    uint32_t patch_start_seen;
    uint32_t dl_cfg_seen;
    uint32_t wifi_start_addr;
    uint32_t wifi_start_override;
    uint32_t ready_delay_polls;
    bool     fw_started;
    uint8_t *arena;
    uint32_t pci_base;
} MockMt6639;

static void mock_push_rx6(MockMt6639 *m, const uint8_t *pkt, uint32_t len)
{
    uint32_t slot = m->rx6_didx;
    Mt6639WfdmaDesc *rx6 = (Mt6639WfdmaDesc *)(m->arena + (m->rx6_base - m->pci_base));
    assert((rx6[slot].ctrl & (1u << 31u)) == 0u);
    uint32_t buf_off = rx6[slot].sdp0 - m->pci_base;
    memcpy(m->arena + buf_off, pkt, len);
    rx6[slot].ctrl = (1u << 31u) | (1u << 30u) | ((len & 0x3FFFu) << 16u);
    m->rx6_didx = (slot + 1u) % m->rx6_cnt;
}

static void mock_push_init_evt(MockMt6639 *m, uint8_t eid, uint8_t seq, const void *payload, uint32_t plen)
{
    uint8_t pkt[256];
    memset(pkt, 0, sizeof(pkt));
    uint32_t total = MT6639_RXD_SIZE + 8u + plen;
    uint32_t rxd0 = (7u << 27u) | total; /* Matches real MT6639 E2 silicon 0x38000030 */
    memcpy(pkt + 0u, &rxd0, 4u);
    uint16_t rx_bc = (uint16_t)(8u + plen);
    uint16_t ptype = MT6639_INIT_EVT_PKT_TYPE_RXEVT; /* 0x0007 */
    memcpy(pkt + 32u, &rx_bc, 2u);
    memcpy(pkt + 34u, &ptype, 2u);
    pkt[36u] = eid;
    pkt[37u] = seq;
    pkt[38u] = 0xD9u;
    pkt[39u] = 0xACu;
    if (payload && plen > 0u) memcpy(pkt + 40u, payload, plen);
    mock_push_rx6(m, pkt, total);
}

static void mock_push_cap_v2_evt(MockMt6639 *m, uint8_t seq)
{
    uint8_t pkt[512];
    memset(pkt, 0, sizeof(pkt));
    uint32_t pos = MT6639_RXD_SIZE + 12u;
    /* UNI_EVENT_CHIP_CAPABILITY: 5 tags with 4B TAG_HDR { u2Tag, u2Length (inclusive) } */
    uint16_t nelem = 5u;
    memcpy(pkt + pos, &nelem, 2u);
    pos += 4u;

    /* Tag 1: HW_VERSION (0x5), 4 + 20 = 24B */
    uint16_t tag = MT6639_TAG_CAP_HW_VERSION, tlen = 24u;
    memcpy(pkt + pos, &tag, 2u); memcpy(pkt + pos + 2u, &tlen, 2u); pos += 4u;
    uint16_t pid = 0x6639u; memcpy(pkt + pos, &pid, 2u);
    pkt[pos + 2u] = 2u; /* E2 */
    uint32_t topid = 0x03010001u; memcpy(pkt + pos + 12u, &topid, 4u);
    pos += (uint32_t)(tlen - 4u);

    /* Tag 2: SW_VERSION (0x6), 4 + 24 = 28B */
    tag = MT6639_TAG_CAP_SW_VERSION; tlen = 28u;
    memcpy(pkt + pos, &tag, 2u); memcpy(pkt + pos + 2u, &tlen, 2u); pos += 4u;
    uint16_t swv = 0x0201u, bnum = 0x0042u;
    memcpy(pkt + pos, &swv, 2u); memcpy(pkt + pos + 2u, &bnum, 2u);
    memcpy(pkt + pos + 4u, "tnep", 4u);
    memcpy(pkt + pos + 8u, "20251112104241\0\0", 16u);
    pos += (uint32_t)(tlen - 4u);

    /* Tag 3: MAC_ADDR (0x7), 4 + 8 = 12B */
    tag = MT6639_TAG_CAP_MAC_ADDR; tlen = 12u;
    memcpy(pkt + pos, &tag, 2u); memcpy(pkt + pos + 2u, &tlen, 2u); pos += 4u;
    static const uint8_t kMac[6] = { 0xA4u, 0x50u, 0x46u, 0x66u, 0x39u, 0x01u };
    memcpy(pkt + pos, kMac, 6u);
    pos += (uint32_t)(tlen - 4u);

    /* Tag 4: PHY_CAP (0x8), 4 + 4 = 8B */
    tag = MT6639_TAG_CAP_PHY_CAP; tlen = 8u;
    memcpy(pkt + pos, &tag, 2u); memcpy(pkt + pos + 2u, &tlen, 2u); pos += 4u;
    pkt[pos + 0u] = 1u; pkt[pos + 1u] = 1u; pkt[pos + 2u] = 1u;
    pos += (uint32_t)(tlen - 4u);

    /* Tag 5: 6G_CAP (0x18), 4 + 4 = 8B (matches live O81A: fgIsHwSupport6G=0, path=0, aa=1, minFreq=10) */
    tag = MT6639_TAG_CAP_6G_CAP; tlen = 8u;
    memcpy(pkt + pos, &tag, 2u); memcpy(pkt + pos + 2u, &tlen, 2u); pos += 4u;
    pkt[pos + 0u] = 0u; pkt[pos + 1u] = 0u; pkt[pos + 2u] = 1u; pkt[pos + 3u] = 10u;
    pos += (uint32_t)(tlen - 4u);

    uint32_t rxd0 = (7u << 27u) | pos;
    memcpy(pkt + 0u, &rxd0, 4u);
    uint16_t plen = (uint16_t)(pos - MT6639_RXD_SIZE);
    uint16_t ptype = MT6639_INIT_EVT_PKT_TYPE_E000;
    memcpy(pkt + 32u, &plen, 2u);
    memcpy(pkt + 34u, &ptype, 2u);
    pkt[36u] = MT6639_UNI_EVENT_ID_CHIP_CAPABILITY;
    pkt[37u] = seq;
    pkt[38u] = MT6639_UNI_EVT_OPT_UNI_EVT;
    mock_push_rx6(m, pkt, pos);
}

static void mock_process_tx15(MockMt6639 *m)
{
    Mt6639WfdmaDesc *tx15 = (Mt6639WfdmaDesc *)(m->arena + (m->tx15_base - m->pci_base));
    while (m->tx15_didx != m->tx15_cidx) {
        uint32_t s = m->tx15_didx;
        uint32_t buf_off = tx15[s].sdp0 - m->pci_base;
        const uint8_t *cmd = m->arena + buf_off;
        uint8_t cid = cmd[36u];
        uint8_t seq = cmd[39u];
        tx15[s].ctrl |= (1u << 31u);
        m->tx15_didx = (s + 1u) % m->tx15_cnt;

        if (cid == MT6639_INIT_CMD_ID_ACCESS_REG) {
            uint8_t p[8];
            uint32_t addr = mt6639_le32(cmd + 68u);
            uint32_t val = (addr == MT6639_TOP_HVR) ? MT6639_WF_VERSION_ID : 0u;
            memcpy(p + 0u, &addr, 4u);
            memcpy(p + 4u, &val, 4u);
            mock_push_init_evt(m, MT6639_INIT_EVENT_ID_ACCESS_REG, seq, p, 8u);
        } else if (cid == MT6639_INIT_CMD_ID_PATCH_SEMA_CTRL) {
            uint8_t p[4] = { MT6639_PATCH_STATUS_GET_SEMA_NEED, 0u, 0u, 0u };
            mock_push_init_evt(m, MT6639_INIT_EVENT_ID_PATCH_SEMA_CTRL, seq, p, 4u);
        } else if (cid == MT6639_INIT_CMD_ID_PATCH_START) {
            m->patch_start_seen++;
            uint8_t p[4] = { 0u, 0u, 0u, 0u };
            mock_push_init_evt(m, MT6639_INIT_EVENT_ID_CMD_RESULT, seq, p, 4u);
        } else if (cid == MT6639_INIT_CMD_ID_PATCH_FINISH) {
            uint8_t p[4] = { 0u, 0u, 0u, 0u };
            mock_push_init_evt(m, MT6639_INIT_EVENT_ID_CMD_RESULT, seq, p, 4u);
        } else if (cid == 0x08u) {
            const uint8_t *phy = cmd + 64u;
            bool force = phy[4] == 4u;
            /* Exact Android wire lengths: COM_FEM = 560 B, CAL = 568 B */
            assert(((tx15[s].ctrl >> 16u) & 0x3fffu) == (force ? 568u : 560u));
            assert(mt6639_le32(phy) == 0x556789AAu && phy[5] == 1u);
            assert(phy[4] == (force ? 4u : 3u));
            assert(mt6639_le16(phy + 6u) == (force ? 496u : 488u));
            if (force) {
                const uint8_t cal[] = {1u, 0u, 4u, 0u, 1u, 0u, 0u, 0u};
                assert(memcmp(phy + 8u, cal, sizeof(cal)) == 0);
            }
            const uint8_t *tag = phy + (force ? 16u : 8u);
            assert(mt6639_le16(tag) == 0u && mt6639_le16(tag + 2u) == MT6639_O81A_EPAELNA_NVRAM_BYTES);
            assert(memcmp(tag + 4u, MT6639_O81A_EPAELNA_NVRAM, MT6639_O81A_EPAELNA_NVRAM_BYTES) == 0);
            tag += 4u + MT6639_O81A_EPAELNA_NVRAM_BYTES;
            assert(mt6639_le16(tag) == 2u && mt6639_le16(tag + 2u) == 116u);
            assert(mt6639_le32(tag + 4u) == 0x00330102u && mt6639_le32(tag + 8u) == 12u);
            const uint8_t pins[] = {
                0x00, 0x03, 0, 0x01, 0x02, 0, 0x02, 0x04, 0,
                0x04, 0x83, 0, 0x05, 0x82, 0, 0x06, 0x84, 0,
                0x12, 0x4a, 0, 0x0c, 0x4b, 0, 0x14, 0x4c, 0,
                0x0e, 0xca, 0, 0x0f, 0xcb, 0, 0x10, 0xcc, 0
            };
            assert(memcmp(tag + 12u, pins, sizeof(pins)) == 0);
            for (unsigned i = 12u + sizeof(pins); i < 108u; ++i) assert(tag[i] == 0u);
            const uint8_t flags[12] = {0, 0x81, 0x80, 0x80, 0x80};
            assert(memcmp(tag + 108u, flags, sizeof(flags)) == 0);
            tag += 120u;
            assert(mt6639_le16(tag) == 3u && mt6639_le16(tag + 2u) == 40u);
            assert(mt6639_le32(tag + 4u) == 0x6985u);
            for (unsigned i = 8u; i < 44u; ++i) assert(tag[i] == 0u);

            uint8_t reply[28] = {0xAA, 0x89, 0x67, 0x55, 1u, 1u, 20u, 0u,
                                 force ? 1u : 2u, 0u, 16u, 0u, force ? 0x81u : 0u};
            reply[13] = 1u;
            mock_push_init_evt(m, 0x05u, (uint8_t)(seq - 1u), reply, sizeof(reply));
            reply[13] = 0u;
            reply[20] = 0x40u;
            reply[24] = 27u;
            mock_push_init_evt(m, 0x05u, seq, reply, sizeof(reply));
        } else if (cid == MT6639_INIT_CMD_ID_DOWNLOAD_CONFIG) {
            m->dl_cfg_seen++;
            uint8_t p[4] = { 0u, 0u, 0u, 0u };
            mock_push_init_evt(m, MT6639_INIT_EVENT_ID_CMD_RESULT, seq, p, 4u);
        } else if (cid == MT6639_INIT_CMD_ID_WIFI_START) {
            m->wifi_start_override = mt6639_le32(cmd + 64u);
            m->wifi_start_addr = mt6639_le32(cmd + 68u);
            m->fw_started = true;
            m->ready_delay_polls = 3u;
            uint8_t p[4] = { 0u, 0u, 0u, 0u };
            mock_push_init_evt(m, MT6639_INIT_EVENT_ID_CMD_RESULT, seq, p, 4u);
        } else if (mt6639_le16(cmd + 34u) == MT6639_UNI_CMD_ID_CHIP_CONFIG &&
                   (cmd[43u] & MT6639_UNI_CMD_OPT_UNI_CMD) != 0u &&
                   mt6639_le16(cmd + 52u) == MT6639_UNI_CMD_CHIP_CFG_TAG_NIC_CAP) {
            /* Push one unsolicited event first to verify skipping works */
            uint8_t dummy[4] = { 0u, 0u, 0u, 0u };
            mock_push_init_evt(m, 0x99u, 0u, dummy, 4u);
            mock_push_cap_v2_evt(m, seq);
        }
    }
}

static void mock_process_tx16(MockMt6639 *m)
{
    Mt6639WfdmaDesc *tx16 = (Mt6639WfdmaDesc *)(m->arena + (m->tx16_base - m->pci_base));
    while (m->tx16_didx != m->tx16_cidx) {
        uint32_t s = m->tx16_didx;
        uint32_t len = (tx16[s].ctrl >> 16u) & 0x3FFFu;
        assert(len > 0u && len <= MT6639_FWDL_CHUNK_BYTES);
        m->tx16_chunks_seen++;
        m->tx16_bytes_seen += len;
        tx16[s].ctrl |= (1u << 31u);
        m->tx16_didx = (s + 1u) % m->tx16_cnt;
    }
}

static uint32_t mock_rd32(void *ctx, uint32_t off)
{
    MockMt6639 *m = (MockMt6639 *)ctx;
    switch (off) {
    case 0x1D0000u: return ((m->cb_remap_wf >> 16u) == 0x7403u) ? 0x00511163u : 0x00000000u;
    case 0x1D001Cu: return ((m->cb_remap_wf >> 16u) == 0x7403u) ? 0x21081818u : 0x00000000u;
    case 0x1F6554u: return m->cb_remap_wf;
    case 0x1F6558u: return m->cb_remap_bt;
    case 0x1F5030u: return m->crypto_own;
    case 0x0E0010u: return m->lpctl;
    case 0x0E00F0u:
        if (m->fw_started) {
            if (m->ready_delay_polls > 0u) m->ready_delay_polls--;
            else m->conn_on_misc |= MT6639_WIFI_FUNC_READY_BITS;
        }
        return m->conn_on_misc;
    case 0x0E0A10u: return 0xFDF5F6FCu;
    case 0x0E0D0Cu: return m->conn_on_emi_addr;
    case 0x101000u: return m->wakepu ? m->conninfra_ver : 0u;
    case 0x0C1604u: return m->romcode_idx;
    case 0x0D100Cu: return m->pcie2ap_0;
    case 0x0D1034u: return m->pcie2ap_1;
    case 0x0D3604u: return m->dbg_out_sel;
    case 0x0D3608u: return ((m->dbg_gpr_sel & 0x3Fu) == 0x3Fu && (m->dbg_out_sel & 0x7u) == 0u) ? m->dbg_lp_val : 0u;
    case 0x0D360Cu: return m->dbg_pc_sel;
    case 0x0D3610u: return ((m->dbg_pc_sel & 0x3Fu) == 0x22u) ? m->dbg_pc_val : 0u;
    case 0x0D3614u: return m->dbg_gpr_sel;
    case 0x000120u: return m->ap2wf_1;
    case 0x06B2E0u:
        return ((m->pcie2ap_0 & 0xFFFFu) == 0x1805u) ? m->emi_size_cr : 0u;
    case 0x060000u:
        if ((m->pcie2ap_0 & 0xFFFFu) == 0x1850u) {
            if (m->ap2wf_1 == MT6639_TOP_HCR) return MT6639_WF_VERSION_ID;
            if (m->ap2wf_1 == MT6639_TOP_FVR) return 0x00008A00u;
        }
        return 0u;
    case 0x0D4200u: return 0x02004000u;
    case 0x0D4208u: return m->glo_cfg;
    case 0x0D4260u: case 0x0D4264u: case 0x0D4268u:
    case 0x0D426Cu: case 0x0D4270u: case 0x0D4274u:
        return m->pause_rx_q_th[(off - 0x0D4260u) / 4u];
    case 0x0D43FCu: return m->tx15_didx;
    case 0x0D440Cu: return m->tx16_didx;
    case 0x0D456Cu: return m->rx6_didx;
    default: return 0u;
    }
}

static void mock_wr32(void *ctx, uint32_t off, uint32_t val)
{
    MockMt6639 *m = (MockMt6639 *)ctx;
    switch (off) {
    case 0x1F6554u: m->cb_remap_wf = val; break;
    case 0x1F6558u: m->cb_remap_bt = val; break;
    case 0x1F5034u: if (val & 1u) { m->crypto_own = 7u; m->romcode_idx = MT6639_MCU_IDLE_ROMCODE; } break;
    case 0x0E0010u: if (val & MT6639_LPCR_HOST_CLR_OWN) m->lpctl = 0u; break;
    case 0x0E01A0u: m->wakepu = val; break;
    case 0x0E0D0Cu: m->conn_on_emi_addr = val; break;
    case 0x0D100Cu: m->pcie2ap_0 = val; break;
    case 0x0D1034u: m->pcie2ap_1 = val; break;
    case 0x0D3604u: m->dbg_out_sel = val; break;
    case 0x0D360Cu: m->dbg_pc_sel = val; break;
    case 0x0D3614u: m->dbg_gpr_sel = val; break;
    case 0x000120u: m->ap2wf_1 = val; break;
    case 0x06B2E0u:
        if ((m->pcie2ap_0 & 0xFFFFu) == 0x1805u) m->emi_size_cr = val;
        break;
    case 0x0D4208u: m->glo_cfg = val; break;
    case 0x0D4260u: case 0x0D4264u: case 0x0D4268u:
    case 0x0D426Cu: case 0x0D4270u: case 0x0D4274u:
        m->pause_rx_q_th[(off - 0x0D4260u) / 4u] = val;
        break;
    case 0x0D43F0u: m->tx15_base = val; break;
    case 0x0D43F4u: m->tx15_cnt  = val; break;
    case 0x0D43F8u: m->tx15_cidx = val; mock_process_tx15(m); break;
    case 0x0D4400u: m->tx16_base = val; break;
    case 0x0D4404u: m->tx16_cnt  = val; break;
    case 0x0D4408u: m->tx16_cidx = val; mock_process_tx16(m); break;
    case 0x0D4560u: m->rx6_base  = val; break;
    case 0x0D4564u: m->rx6_cnt   = val; break;
    case 0x0D4568u: m->rx6_cidx  = val; break;
    default: break;
    }
}

static void mock_delay(void *ctx, uint32_t us) { (void)ctx; (void)us; }
static void mock_flush(void *ctx, uint32_t off, uint32_t len)
{
    (void)ctx;
    assert(off <= MT6639_DMA_ARENA_BYTES && len <= MT6639_DMA_ARENA_BYTES - off);
}

static uint8_t *load_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    assert(sz > 0);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1u, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

typedef struct MockSplitV68 {
    uint8_t *ring_va;
    uint8_t *arena_va;
    uint32_t tx0_base, tx0_cnt, tx0_cidx, tx0_cidx_writes;
    uint32_t rx4_base, rx4_cnt, rx4_cidx, rx4_cidx_writes;
    uint32_t rx6_base, rx6_cnt;
    uint32_t pause_rx_q_th54;
    uint32_t clean_calls;
    uint32_t inval_calls;
    uint32_t barrier_calls;
    uint32_t flush_calls;
} MockSplitV68;

static uint32_t mock_v68_rd32(void *ctx, uint32_t off)
{
    MockSplitV68 *s = (MockSplitV68 *)ctx;
    if (off == 0x0D4208u) return 0u; /* WFDMA0 idle */
    if (off == 0x0D4268u) return s->pause_rx_q_th54;
    return 0u;
}

static void mock_v68_wr32(void *ctx, uint32_t off, uint32_t val)
{
    MockSplitV68 *s = (MockSplitV68 *)ctx;
    switch (off) {
    case 0x0D4268u: s->pause_rx_q_th54 = val; break;
    case 0x0D4300u: s->tx0_base = val; break;
    case 0x0D4304u: s->tx0_cnt  = val; break;
    case 0x0D4308u: s->tx0_cidx = val; s->tx0_cidx_writes++; break;
    case 0x0D4540u: s->rx4_base = val; break;
    case 0x0D4544u: s->rx4_cnt  = val; break;
    case 0x0D4548u: s->rx4_cidx = val; s->rx4_cidx_writes++; break;
    case 0x0D4560u: s->rx6_base = val; break;
    case 0x0D4564u: s->rx6_cnt  = val; break;
    default: break;
    }
}

static void mock_v68_flush(void *ctx, uint32_t off, uint32_t len)
{
    MockSplitV68 *s = (MockSplitV68 *)ctx;
    assert(off <= MT6639_DMA_ARENA_BYTES && len <= MT6639_DMA_ARENA_BYTES - off);
    s->flush_calls++;
}

static void mock_v68_clean(void *ctx, uint32_t off, uint32_t len)
{
    MockSplitV68 *s = (MockSplitV68 *)ctx;
    assert(off <= MT6639_DMA_ARENA_BYTES && len <= MT6639_DMA_ARENA_BYTES - off);
    s->clean_calls++;
}

static void mock_v68_inval(void *ctx, uint32_t off, uint32_t len)
{
    MockSplitV68 *s = (MockSplitV68 *)ctx;
    assert(off <= MT6639_DMA_ARENA_BYTES && len <= MT6639_DMA_ARENA_BYTES - off);
    s->inval_calls++;
}

static void mock_v68_barrier(void *ctx)
{
    MockSplitV68 *s = (MockSplitV68 *)ctx;
    s->barrier_calls++;
}

static void test_v68_split_dma_and_batching(void)
{
    uint8_t *ring_va  = (uint8_t *)calloc(1u, MT6639_RING_ARENA_BYTES);
    uint8_t *arena_va = (uint8_t *)calloc(1u, MT6639_DMA_ARENA_BYTES);
    assert(ring_va != NULL && arena_va != NULL);

    MockSplitV68 s;
    memset(&s, 0, sizeof(s));
    s.ring_va  = ring_va;
    s.arena_va = arena_va;

    Mt6639Ops ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx            = &s;
    ops.bar0_read32    = mock_v68_rd32;
    ops.bar0_write32   = mock_v68_wr32;
    ops.delay_us       = mock_delay;
    ops.dma_flush      = mock_v68_flush;
    ops.ring_va        = ring_va;
    ops.ring_pci_base  = MT6639_RING_PCI_BASE;
    ops.dma_clean      = mock_v68_clean;
    ops.dma_invalidate = mock_v68_inval;
    ops.ring_barrier   = mock_v68_barrier;

    Mt6639State st;
    memset(&st, 0, sizeof(st));
    assert(mt6639_wfdma_init_rings(&ops, arena_va, MT6639_DMA_PCI_BASE, &st) == MT6639_OK);
    assert(s.tx0_base == MT6639_RING_PCI_BASE + MT6639_OFF_TX0_RING && s.tx0_cnt == MT6639_TX0_DESC_COUNT);
    assert(s.rx4_base == MT6639_RING_PCI_BASE + MT6639_OFF_RX4_RING && s.rx4_cnt == MT6639_RX4_DESC_COUNT);
    assert(s.rx6_base == MT6639_RING_PCI_BASE + MT6639_OFF_RX6_RING && s.rx6_cnt == MT6639_RX6_DESC_COUNT);
    assert(s.pause_rx_q_th54 == MT6639_WFDMA0_PAUSE_RX_Q_TH_DEFAULT);

    /* Verify RX4 descriptors live in uncached ring_va while pointing to cacheable arena_va PCI addresses */
    Mt6639WfdmaDesc *rx4 = (Mt6639WfdmaDesc *)(ring_va + MT6639_OFF_RX4_RING);
    assert(rx4[0].sdp0 == MT6639_DMA_PCI_BASE + MT6639_OFF_RX4_BUFS);
    assert(rx4[1023].sdp0 == MT6639_DMA_PCI_BASE + MT6639_OFF_RX4_BUFS + 1023u * MT6639_RX_BUF_BYTES);

    /* DMASHDL upgrades PAUSE_RX_Q_TH54 to 0x00010001u (high-throughput RX4/RX5) */
    mt6639_dmashdl_init(&ops, &st);
    assert(s.pause_rx_q_th54 == MT6639_WFDMA0_PAUSE_RX_Q_TH_HIGH_TPUT);

    /* Batch TX0: enqueue 100 packets with 1 CIDX write, token_id == slot, directional dc cvac only */
    s.tx0_cidx_writes = 0u;
    s.clean_calls = 0u;
    s.flush_calls = 0u;
    s.barrier_calls = 0u;
    uint8_t txd[32];
    memset(txd, 0x5Au, sizeof(txd));
    for (uint32_t i = 0u; i < 100u; ++i) {
        uint32_t slot = 0u;
        uint8_t *dst = NULL;
        assert(mt6639_tx0_acquire_slot(arena_va, &st, &slot, &dst));
        assert(slot == i);
        memset(dst, (int)(i & 0xFFu), 1500u);
        mt6639_tx0_enqueue_prepared(&ops, arena_va, MT6639_DMA_PCI_BASE, &st, slot, txd, 1500u);
    }
    assert(s.tx0_cidx_writes == 0u);
    mt6639_tx0_commit_cidx(&ops, &st);
    assert(s.tx0_cidx_writes == 1u && s.tx0_cidx == 100u);
    assert(s.clean_calls == 100u && s.flush_calls == 0u && s.barrier_calls >= 1u);

    Mt6639WfdmaDesc *tx0 = (Mt6639WfdmaDesc *)(ring_va + MT6639_OFF_TX0_RING);
    for (uint32_t i = 0u; i < 100u; ++i) {
        uint32_t buf_off = MT6639_OFF_TX0_BUFS + i * MT6639_TX_DATA_BUF_BYTES;
        assert(tx0[i].sdp0 == MT6639_DMA_PCI_BASE + buf_off);
        assert(tx0[i].ctrl == ((1u << 30u) | (64u << 16u)));
        assert(mt6639_le16(arena_va + buf_off + 32u) == (uint16_t)(i | 0x8000u)); /* token_id == slot */
        tx0[i].ctrl |= (1u << 31u); /* Simulate HW DDONE */
    }
    assert(mt6639_tx0_reclaim(&ops, arena_va, &st) == 100u);
    assert(st.tx0_tail == 100u);

    /* Batch RX4: inject 100 frames, peek/rearm 100 with 1 CIDX write & 100 directional invalidates */
    s.rx4_cidx_writes = 0u;
    s.inval_calls = 0u;
    s.flush_calls = 0u;
    for (uint32_t i = 0u; i < 100u; ++i) {
        uint32_t buf_off = MT6639_OFF_RX4_BUFS + i * MT6639_RX_BUF_BYTES;
        arena_va[buf_off] = (uint8_t)(0xA0u + (i & 0x3Fu));
        rx4[i].ctrl = (1u << 31u) | (1u << 30u) | (1514u << 16u);
    }
    uint32_t popped = 0u;
    for (uint32_t i = 0u; i < 128u; ++i) {
        uint32_t slot = 0u, plen = 0u;
        const uint8_t *ptr = NULL;
        if (!mt6639_rx_data_peek(&ops, arena_va, &st, 4u, &slot, &ptr, &plen)) break;
        assert(slot == i && plen == 1514u && ptr[0] == (uint8_t)(0xA0u + (i & 0x3Fu)));
        mt6639_rx_data_rearm(&ops, arena_va, MT6639_DMA_PCI_BASE, &st, 4u, slot);
        popped++;
    }
    assert(popped == 100u && s.rx4_cidx_writes == 0u);
    mt6639_rx_data_commit_cidx(&ops, &st, 4u);
    assert(s.rx4_cidx_writes == 1u && s.rx4_cidx == 99u && st.rx4_next == 100u && st.rx4_pkts == 100u);
    assert(s.inval_calls == 100u && s.flush_calls == 0u);

    free(ring_va);
    free(arena_va);
}

int main(void)
{
    test_v68_split_dma_and_batching();

    uint8_t *arena = (uint8_t *)calloc(1u, MT6639_DMA_ARENA_BYTES);
    assert(arena != NULL);

    MockMt6639 m;
    memset(&m, 0, sizeof(m));
    m.lpctl = MT6639_LPCR_AP_HOST_OWNER_STATE_SYNC;
    m.conninfra_ver = MT6639_CONNINFRA_VER_E2;
    m.conn_on_misc = 0x00000001u;
    m.arena = arena;
    m.pci_base = MT6639_DMA_PCI_BASE;

    Mt6639Ops ops = { &m, mock_rd32, mock_wr32, mock_delay, mock_flush, NULL, 0u, NULL, NULL, NULL };
    Mt6639State st;

    /* 1. HW bring-up (must set_cbinfra_remap before reading 0x1D0000) */
    assert(mt6639_hw_bring_up(&ops, &st) == MT6639_OK);
    assert(st.cb_remap_after == 0x74037001u);
    assert(st.pcie_mac_ver == 0x00511163u);
    assert(st.conninfra_ver == MT6639_CONNINFRA_VER_E2);
    assert(st.romcode_idx == MT6639_MCU_IDLE_ROMCODE);
    assert(st.top_hcr_l2 == MT6639_WF_VERSION_ID);
    assert(m.pcie2ap_1 == 0x18051803u);

    /* 2. WFDMA0 ROM probe (32B RXD + 0x0007 pkt_type match) + RXQ pause threshold */
    assert(mt6639_wfdma_rom_probe(&ops, arena, MT6639_DMA_PCI_BASE, &st) == MT6639_OK);
    assert(st.tx_dma_done && st.rx_evt_done && st.rom_reg_matched);
    assert(st.rom_hvr_val == MT6639_WF_VERSION_ID);
    for (uint32_t i = 0u; i < 6u; ++i) {
        assert(m.pause_rx_q_th[i] == MT6639_WFDMA0_PAUSE_RX_Q_TH_DEFAULT);
    }

    /* 2b. MCU EMI base/size register programming before FWDL (mt6639SetupMcuEmiAddr) */
    m.pcie2ap_0 = 0x12345678u;
    assert(mt6639_setup_mcu_emi(&ops, 0u, MT6639_EMI_BYTES, &st) == MT6639_ERR_ARG);
    assert(mt6639_setup_mcu_emi(&ops, 0x81000010u, MT6639_EMI_BYTES, &st) == MT6639_ERR_ARG);
    assert(mt6639_setup_mcu_emi(&ops, MT6639_EMI_PCI_BASE, 0x100000u, &st) == MT6639_ERR_ARG);
    assert(mt6639_setup_mcu_emi(&ops, MT6639_EMI_PCI_BASE, MT6639_EMI_BYTES, &st) == MT6639_OK);
    assert(m.conn_on_emi_addr == (MT6639_EMI_PCI_BASE >> 16u));
    assert(m.emi_size_cr == MT6639_EMI_BYTES);
    assert(m.pcie2ap_0 == 0x12345678u); /* L1 remap register restored */
    assert(st.emi_pci_base == MT6639_EMI_PCI_BASE && st.emi_size == MT6639_EMI_BYTES);
    assert(st.emi_addr_reg == (MT6639_EMI_PCI_BASE >> 16u) && st.emi_size_reg == MT6639_EMI_BYTES);

    /* 2c. MCU PC/LP diagnostic sampler (CONN_DBG_CTL CURRENT_PC_IDX=0x22) */
    m.dbg_out_sel = 0xAABBCC05u;
    m.dbg_pc_sel = 0x11223300u;
    m.dbg_gpr_sel = 0x44556600u;
    m.dbg_pc_val = 0x0092A418u;
    m.dbg_lp_val = 0x0092A400u;
    Mt6639McuPcSample pcs;
    assert(mt6639_read_mcu_pc_sample(&ops, &pcs));
    assert(m.dbg_pc_sel == 0x11223322u);
    assert(m.dbg_gpr_sel == 0x4455663Fu);
    assert(m.dbg_out_sel == 0xAABBCC00u);
    assert(pcs.pc == 0x0092A418u && pcs.lp == 0x0092A400u);

    /* 2d. EMI FW log header parser + safe ring tail ASCII extractor */
    const uint32_t mock_emi_bytes = MT6639_EMI_FW_LOG_BASE + 0x30000u;
    uint8_t *mock_emi = (uint8_t *)calloc(1u, mock_emi_bytes);
    assert(mock_emi != NULL);
    Mt6639EmiFwLogInfo fwlog;
    assert(!mt6639_parse_emi_fw_log(mock_emi, mock_emi_bytes, &fwlog)); /* missing magic */
    uint8_t *hdr = mock_emi + MT6639_EMI_FW_LOG_BASE;
    uint32_t v;
    /* Real silicon layout: WF_WM starts at +0x40 (immediately after 64B header/key), WF_MCU at +0x18000 */
    v = 0x40u;     memcpy(hdr + 0u,  &v, 4u);
    v = 0x17FC0u;  memcpy(hdr + 4u,  &v, 4u);
    v = 0x18000u;  memcpy(hdr + 8u,  &v, 4u);
    v = 0x10000u;  memcpy(hdr + 12u, &v, 4u);
    memcpy(hdr + 56u, "EMIFWLOG", 8u);
    /* Populate WF_WM sub-header + sample log bytes */
    uint8_t *wm_sub = hdr + 0x40u;
    const char *sample = "CNM_GRANT ch=153 hw=1\n";
    v = 0u;                      memcpy(wm_sub + 0u, &v, 4u);
    v = (uint32_t)strlen(sample); memcpy(wm_sub + 4u, &v, 4u);
    v = (uint32_t)strlen(sample); memcpy(wm_sub + 8u, &v, 4u);
    memcpy(wm_sub + 32u, sample, strlen(sample));
    /* Populate WF_MCU sub-header with wrapped pointer */
    uint8_t *mcu_sub = hdr + 0x18000u;
    v = 0x10u; memcpy(mcu_sub + 0u, &v, 4u);
    v = 0x04u; memcpy(mcu_sub + 4u, &v, 4u);
    v = 0x04u; memcpy(mcu_sub + 8u, &v, 4u);
    memcpy(mcu_sub + 32u + 0x10000u - 4u, "WRAP", 4u);
    memcpy(mcu_sub + 32u, "_END", 4u);

    assert(mt6639_parse_emi_fw_log(mock_emi, mock_emi_bytes, &fwlog));
    assert(fwlog.magic_ok && fwlog.wifi.valid && fwlog.mcu.valid);
    assert(fwlog.wifi.hdr_off == MT6639_EMI_FW_LOG_BASE + 0x40u);
    assert(fwlog.wifi.buf_off == MT6639_EMI_FW_LOG_BASE + 0x60u);
    assert(fwlog.wifi.length == 0x17FC0u && fwlog.wifi.wp == strlen(sample));
    assert(fwlog.mcu.hdr_off == MT6639_EMI_FW_LOG_BASE + 0x18000u && fwlog.mcu.length == 0x10000u);
    char tail[64];
    uint32_t tlen = mt6639_extract_emi_fw_log_tail(mock_emi, mock_emi_bytes, &fwlog.wifi, tail, sizeof(tail));
    assert(tlen > 0u && strstr(tail, "CNM_GRANT ch=153 hw=1") != NULL);
    tlen = mt6639_extract_emi_fw_log_tail(mock_emi, mock_emi_bytes, &fwlog.mcu, tail, 9u);
    assert(tlen == 8u && strcmp(tail, "WRAP_END") == 0);
    /* OOB length must be rejected cleanly */
    v = 0x40000u; memcpy(hdr + 4u, &v, 4u);
    assert(mt6639_parse_emi_fw_log(mock_emi, mock_emi_bytes, &fwlog));
    assert(!fwlog.wifi.valid && fwlog.mcu.valid);
    free(mock_emi);

    /* 3. Optional OEM x12_dx3 Patch V2 + Connac RAM firmware download test (set VIOLIN_MT6639_FW_DIR) */
    const char *fw_dir = getenv("VIOLIN_MT6639_FW_DIR");
    if (fw_dir == NULL || fw_dir[0] == '\0') {
        printf("test_xring_mt6639_core: PASS (synthetic core + EMI log; set VIOLIN_MT6639_FW_DIR for OEM FW test)\n");
        free(arena);
        return 0;
    }
    char patch_path[512], ram_path[512];
    snprintf(patch_path, sizeof(patch_path), "%s/WIFI_MT6639_PATCH_MCU_x12_dx3_1_hdr.bin", fw_dir);
    snprintf(ram_path, sizeof(ram_path), "%s/WIFI_RAM_CODE_MT6639_x12_dx3_1.bin", fw_dir);
    size_t patch_len = 0u, ram_len = 0u;
    uint8_t *patch = load_file(patch_path, &patch_len);
    uint8_t *ram   = load_file(ram_path, &ram_len);
    assert(patch != NULL && patch_len == 379936u);
    assert(ram != NULL && ram_len == 1596880u);

    assert(mt6639_download_patch_v2(&ops, arena, MT6639_DMA_PCI_BASE, &st, patch, patch_len) == MT6639_OK);
    assert(st.patch_done);
    assert(st.patch_sections_dl == 2u);
    assert(st.patch_bytes_dl == 74560u + 305152u);
    assert(m.patch_start_seen == 2u);

    uint8_t short_phy[MT6639_PHY_CAL_PAYLOAD_BYTES - 1u];
    assert(mt6639_build_phy_action_connfem(short_phy, sizeof(short_phy), true) == 0u);
    assert(mt6639_phy_action_connfem(&ops, arena, MT6639_DMA_PCI_BASE, &st) == MT6639_OK);
    assert(st.phy_nvram_len == MT6639_O81A_EPAELNA_NVRAM_BYTES);
    assert(st.phy_fem_tag == 2u && st.phy_fem_status == 0u);
    assert(st.phy_cal_event == 0x81u && st.phy_cal_status == 0u &&
           st.phy_cal_emi_len == 0x40u && st.phy_cal_temperature == 27u);

    assert(mt6639_download_ram_connac(&ops, arena, MT6639_DMA_PCI_BASE, &st, ram, ram_len) == MT6639_OK);
    assert(st.ram_done);
    assert(st.ram_regions_dl == 6u);
    assert(st.ram_bytes_dl == 1596448u);
    assert(st.ram_entry_addr == 0x0091C000u);
    assert(m.dl_cfg_seen == 6u);
    assert(m.wifi_start_override == 1u && m.wifi_start_addr == 0x0091C000u);
    assert(m.tx16_bytes_seen == st.patch_bytes_dl + st.ram_bytes_dl);

    /* 4. Wait FW Ready + GET_NIC_CAPABILITY_V2 */
    assert(mt6639_wait_fw_ready_and_query_cap(&ops, arena, MT6639_DMA_PCI_BASE, &st) == MT6639_OK);
    assert(st.fw_ready && st.cap_v2_ok && st.stage == 13u);
    assert(st.fw_product_id == 0x6639u && st.fw_eco_ver == 2u);
    assert(st.fw_sw_ver == 0x0201u && st.fw_build_num == 0x0042u);
    assert(st.mac_valid);
    assert(st.mac_addr[0] == 0xA4u && st.mac_addr[5] == 0x01u);
    assert(st.phy_ht == 1u && st.phy_vht == 1u && st.phy_5g == 1u);
    assert(st.cap_6g_support == 0u && st.cap_6g_path == 0u && st.cap_dbdc_aa == 1u && st.cap_dbdc_aa_min_freq == 10u);
    assert(st.fw_unsolicited_evts == 3u); /* two stale PHY replies and one unrelated event */

    /* 5. Negative malformed firmware rejection */
    uint8_t bad[128];
    memset(bad, 0, sizeof(bad));
    assert(mt6639_download_patch_v2(&ops, arena, MT6639_DMA_PCI_BASE, &st, bad, sizeof(bad)) == MT6639_ERR_FW_PARSE);
    assert(mt6639_download_ram_connac(&ops, arena, MT6639_DMA_PCI_BASE, &st, bad, sizeof(bad)) == MT6639_ERR_FW_PARSE);

    free(patch);
    free(ram);
    free(arena);
    printf("PASS: test_xring_mt6639_core (Phase 2A + real x12_dx3 Patch/RAM FWDL %u+%u B + Ready + NIC_CAP_V2)\n",
           st.patch_bytes_dl, st.ram_bytes_dl);
    return 0;
}
