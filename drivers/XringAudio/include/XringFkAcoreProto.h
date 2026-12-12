/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringFkAcoreProto.h — Pure C11 Freestanding XRING O1 fk-acore ADSP IPC Protocol
 *                       Pack/Unpack, TDM7/TDM9 Backend Parameter Builders, Response
 *                       Token Matcher, and 32-bit Bank-0 CMA DMA Address Fence.
 *
 * Verified verbatim against:
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/01-audio-audit.md (§2.3, §2.4, §2.5, §4.4, §5.2)
 *   - references/violin-v-oss/xring-modules/drivers/audio/acore/fk-acore-define.h (STARTUP_INFO_VER_02)
 *   - references/violin-v-oss/xring-modules/drivers/audio/acore/fk-acore-api.{h,c}
 *   - references/violin-v-oss/xring-modules/drivers/audio/acore/{fk-acore.h,fk-acore.c,fk-acore-state.c}
 *   - references/violin-v-oss/xring-modules/drivers/audio/common/fk-audio-ipc.h
 *   - references/violin-v-oss/xring-modules/drivers/audio/asoc/fk-dai-be.h
 */
#ifndef XRING_FK_ACORE_PROTO_H
#define XRING_FK_ACORE_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Shared Memory & CMA Bounds (fk-acore-api.c:46-78, asic/memory_layout.h) ---- */
#define XRING_FK_CMA_BASE                0x5F800000ULL
#define XRING_FK_CMA_SIZE                0x06C00000ULL
#define XRING_FK_CMA_END                 (XRING_FK_CMA_BASE + XRING_FK_CMA_SIZE) /* 0x66400000 */
#define XRING_FK_DMA_32BIT_LIMIT         0x100000000ULL
#define XRING_FK_SMEM_HEAD_SIZE          32u
#define XRING_FK_SMEM_MIN_SIZE           4096u
#define XRING_FK_MBX_BLK_SIZE            256u
#define XRING_FK_RSP_MSG_OK              0u

/* ---- Exact Enums from fk-acore-define.h / fk-audio-ipc.h / fk-dai-be.h ---- */
typedef enum {
    XRING_FK_CMD_SCENE_STARTUP   = 0x00u,
    XRING_FK_CMD_SCENE_SHUTDOWN  = 0x01u,
    XRING_FK_CMD_SCENE_TRIGGER   = 0x02u,
    XRING_FK_CMD_AUD_CTRL        = 0x03u,
    XRING_FK_CMD_VOICE_CTRL      = 0x04u,
    XRING_FK_CMD_PARAM_CTRL      = 0x05u,
    XRING_FK_CMD_HW_MODULE_CTRL  = 0x06u,
    XRING_FK_CMD_DEBUG_CTRL      = 0x07u,
    XRING_FK_CMD_SYS_CTRL        = 0x08u,
    XRING_FK_CMD_GET_VALUE       = 0x09u,
    XRING_FK_CMD_GET_RTC_TIME    = 0x0Au,
    XRING_FK_CMD_SEND_RTC_TIME   = 0x0Bu,
    XRING_FK_CMD_KWS_CTRL        = 0x0Cu,
    XRING_FK_CMD_MAX             = 0x0Du
} xring_fk_cmd_id_t;

typedef enum {
    XRING_FK_SCENE_NONE             = 0x00u,
    XRING_FK_SCENE_NORMAL_RECORD    = 0x01u,
    XRING_FK_SCENE_OFFLOAD_RECORD   = 0x02u,
    XRING_FK_SCENE_FAST_RECORD      = 0x03u,
    XRING_FK_SCENE_ULTRA_FAST_REC   = 0x04u,
    XRING_FK_SCENE_KWS_RECORD       = 0x05u,
    XRING_FK_SCENE_KMUSIC_RECORD    = 0x06u,
    XRING_FK_SCENE_ULTRA_FAST_PLAY  = 0x07u,
    XRING_FK_SCENE_FAST_PLAY        = 0x08u,
    XRING_FK_SCENE_NORMAL_PLAY      = 0x09u,
    XRING_FK_SCENE_OFFLOAD_PLAY     = 0x0Au,
    XRING_FK_SCENE_MUSIC_INCALL     = 0x0Bu,
    XRING_FK_SCENE_VOICE_CALL_DL    = 0x0Cu,
    XRING_FK_SCENE_VOICE_CALL_UL    = 0x0Du,
    XRING_FK_SCENE_VOIP_DL          = 0x0Eu,
    XRING_FK_SCENE_VOIP_UL          = 0x0Fu,
    XRING_FK_SCENE_HFP              = 0x10u,
    XRING_FK_SCENE_LOOPBACK         = 0x11u,
    XRING_FK_SCENE_HAPTIC           = 0x12u,
    XRING_FK_SCENE_SPATIAL_PLAY     = 0x13u,
    XRING_FK_SCENE_MMAP_PLAY        = 0x14u,
    XRING_FK_SCENE_MMAP_RECORD      = 0x15u,
    XRING_FK_SCENE_KARAOKE_DL       = 0x16u,
    XRING_FK_SCENE_KARAOKE_UL       = 0x17u,
    XRING_FK_SCENE_VOICE_CALL_REC   = 0x18u,
    XRING_FK_SCENE_DIRECT_PLAY      = 0x19u,
    XRING_FK_SCENE_HF_DL            = 0x1Au,
    XRING_FK_SCENE_HF_UL            = 0x1Bu,
    XRING_FK_SCENE_MAX              = 0x1Cu
} xring_fk_scene_id_t;

typedef enum {
    XRING_FK_CTRL_VOL               = 0x00u,
    XRING_FK_CTRL_MIXER             = 0x01u,
    XRING_FK_CTRL_EFFECT            = 0x02u,
    XRING_FK_CTRL_START             = 0x03u,
    XRING_FK_CTRL_WRITE             = 0x04u,
    XRING_FK_CTRL_READ              = 0x05u,
    XRING_FK_CTRL_PAUSE             = 0x06u,
    XRING_FK_CTRL_FLUSH             = 0x07u,
    XRING_FK_CTRL_RESUME            = 0x08u,
    XRING_FK_CTRL_STOP              = 0x09u,
    XRING_FK_CTRL_GET_TIMESTAMP     = 0x0Au,
    XRING_FK_CTRL_LAST_FRAME        = 0x0Bu,
    XRING_FK_CTRL_SET_GAPLESS       = 0x0Cu,
    XRING_FK_CTRL_SET_FRAME_PER_BLK = 0x0Du,
    XRING_FK_CTRL_SET_NEXT_TRACK    = 0x0Eu,
    XRING_FK_CTRL_SEND_TIMESTAMP    = 0x0Fu,
    XRING_FK_HW_SET_AUDIOIF_MODULE  = 0x80u,
    XRING_FK_HW_GET_AUDIOIF_MODULE  = 0x81u,
    XRING_FK_HW_SET_DEV_PATH        = 0x82u,
    XRING_FK_HW_SET_DEV_PATH_DONE   = 0x83u
} xring_fk_func_id_t;

typedef enum {
    XRING_FK_SRC_AP_AUDIO_MSG = 0u,
    XRING_FK_SRC_AP_USB_MSG   = 1u,
    XRING_FK_SRC_AP_AUDIO_TOOL = 2u,
    XRING_FK_SRC_MAX          = 3u
} xring_fk_msg_source_t;

typedef enum {
    XRING_FK_PORT_ID_AUDIFIIS0 = 0u,
    XRING_FK_PORT_ID_AUDIFIIS1 = 1u,
    XRING_FK_PORT_ID_AUDIFIIS2 = 2u,
    XRING_FK_PORT_ID_AUDIFIIS3 = 3u,
    XRING_FK_PORT_ID_AUDIFIIS4 = 4u,
    XRING_FK_PORT_ID_IIS5      = 5u,
    XRING_FK_PORT_ID_IIS6      = 6u,
    XRING_FK_PORT_ID_IIS7      = 7u,  /* XR_TDM7_RX: 6x CS35L43 speakers */
    XRING_FK_PORT_ID_IIS8      = 8u,
    XRING_FK_PORT_ID_IIS9      = 9u,  /* XR_TDM9_TX/RX: CS47L92 mic/headset */
    XRING_FK_PORT_ID_MIIS0     = 10u,
    XRING_FK_PORT_ID_USB       = 11u,
    XRING_FK_PORT_ID_VAD       = 12u,
    XRING_FK_PORT_ID_MAX       = 13u
} xring_fk_port_bit_t;

/* Backend DAI port IDs from fk-dai-be.h */
#define XRING_FK_DAI_TDM7_RX             0x2Eu
#define XRING_FK_DAI_TDM7_TX             0x2Fu
#define XRING_FK_DAI_TDM9_RX             0x32u
#define XRING_FK_DAI_TDM9_TX             0x33u

/* port_dai_codec_type from fk-acore-define.h:227-234 */
#define XRING_FK_DAI_CODEC_NORMAL        0x00u
#define XRING_FK_DAI_CODEC_DUALADC       0x01u
#define XRING_FK_DAI_CODEC_OZO           0x02u
#define XRING_FK_DAI_CODEC_HEADSET       0x03u
#define XRING_FK_DAI_CODEC_VA            0x04u

/* ---- Exact Wire Structs (fk-acore-define.h, STARTUP_INFO_VER_02) ---- */
typedef struct __attribute__((packed)) {
    uint8_t  scene_id;
    uint8_t  ins_id;
    uint8_t  cmd_id;
    uint8_t  func_id;
    uint16_t len;
    uint8_t  result;
    uint8_t  msg_source;
} xring_fk_msg_header_t;

typedef struct __attribute__((packed)) {
    uint8_t  codec_type;
    uint32_t sample_rate;
    uint8_t  channels;
    uint8_t  bit_width;
} xring_fk_stream_info_t;

typedef struct __attribute__((packed)) {
    uint8_t  codec_type;
    uint32_t sample_rate;
    uint8_t  channels;
    uint8_t  bit_width;
} xring_fk_port_dai_info_t;

typedef struct __attribute__((packed)) {
    uint32_t r_off;
    uint32_t w_off;
    uint8_t  flag;
    uint32_t len;
} xring_fk_pcm_smem_head_t;

typedef struct __attribute__((packed)) {
    uint32_t p_addr_head;
    uint32_t p_addr;
    uint32_t blk_buf_size;
    uint16_t blk_buf_num;
} xring_fk_share_mem_t;

typedef struct __attribute__((packed)) {
    uint8_t  l_i2s_idx;
    uint8_t  l_i2s_chn;
    uint8_t  r_i2s_idx;
    uint8_t  r_i2s_chn;
    uint8_t  i2s5_slot;
    uint8_t  i2s6_slot;
    uint16_t i2s7_slot;
    uint16_t i2s8_slot;
    uint8_t  i2s9_slot;
    uint8_t  i2s10_slot;
    uint32_t ch_map_info0;
    uint32_t ch_map_info1;
} xring_fk_peri_sel_ul_t;

typedef struct __attribute__((packed)) {
    uint8_t  i2s0_slot;
    uint8_t  i2s1_slot;
    uint8_t  i2s2_slot;
    uint8_t  i2s3_slot;
    uint8_t  i2s4_slot;
    uint8_t  i2s5_slot;
    uint8_t  i2s6_slot;
    uint16_t i2s7_slot;
    uint16_t i2s8_slot;
    uint8_t  i2s9_slot;
    uint8_t  mi2s0_slot;
    uint32_t ch_map_info0;
    uint32_t ch_map_info1;
} xring_fk_peri_sel_dl_t;

typedef struct __attribute__((packed)) {
    uint8_t  intf_num;
    uint8_t  alt_num;
    uint8_t  idle_intf_num;
    uint8_t  idle_alt_num;
    uint8_t  datainterval;
    uint32_t pipe;
    uint16_t clock_id;
    uint8_t  protocol;
    uint8_t  ctrl_intf;
    uint32_t sync_pipe;
    uint8_t  sync_interval;
    uint8_t  format;
    uint8_t  bits;
    uint8_t  attributes;
    uint8_t  dev_type;
} xring_fk_usb_info_t;

typedef struct __attribute__((packed)) {
    uint8_t  codec_type;
    uint8_t  channels;
    uint8_t  bit_width;
    uint32_t sample_rate;
    uint8_t  codec_data[18]; /* union bt_codec_info (sbc_enc_info / aac_enc_info = 18 B) */
} xring_fk_bt_codec_cfg_t;

typedef struct __attribute__((packed)) {
    uint32_t                 port_id;
    uint8_t                  enable_flag;
    xring_fk_port_dai_info_t dai_info;
    xring_fk_peri_sel_ul_t   ul_peri_sel;
    xring_fk_peri_sel_dl_t   dl_peri_sel;
    xring_fk_usb_info_t      usb_info;
    xring_fk_bt_codec_cfg_t  bt_config;
} xring_fk_dev_port_info_t;

typedef struct __attribute__((packed)) {
    xring_fk_stream_info_t   strm_info;
    xring_fk_share_mem_t     smem;
    xring_fk_dev_port_info_t port_info;
} xring_fk_startup_info_t;

typedef struct __attribute__((packed)) {
    uint32_t phy_addr;
    uint32_t len;
    uint32_t frame_no;
} xring_fk_data_buf_info_t;

typedef struct __attribute__((packed)) {
    uint32_t write_offset;
    uint32_t data_len;
} xring_fk_last_buf_info_t;

typedef struct __attribute__((packed)) {
    xring_fk_msg_header_t header;
    uint8_t               data[XRING_FK_MBX_BLK_SIZE];
} xring_fk_aud_msg_t;

#ifdef __cplusplus
#define XRING_FK_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#else
#define XRING_FK_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#endif

XRING_FK_STATIC_ASSERT(sizeof(xring_fk_msg_header_t)    == 8u,   "xring_aud_msg_header must be 8 B");
XRING_FK_STATIC_ASSERT(sizeof(xring_fk_stream_info_t)   == 7u,   "stream_info must be 7 B");
XRING_FK_STATIC_ASSERT(sizeof(xring_fk_port_dai_info_t) == 7u,   "port_dai_info must be 7 B");
XRING_FK_STATIC_ASSERT(sizeof(xring_fk_pcm_smem_head_t) == 13u,  "adsp_pcm_smem_head must be 13 B");
XRING_FK_STATIC_ASSERT(sizeof(xring_fk_share_mem_t)     == 14u,  "adsp_share_mem must be 14 B");
XRING_FK_STATIC_ASSERT(sizeof(xring_fk_peri_sel_ul_t)   == 20u,  "peri_sel_ul_path must be 20 B");
XRING_FK_STATIC_ASSERT(sizeof(xring_fk_peri_sel_dl_t)   == 21u,  "peri_sel_dl_path must be 21 B");
XRING_FK_STATIC_ASSERT(sizeof(xring_fk_usb_info_t)      == 22u,  "ap_dsp_usb_info must be 22 B");
XRING_FK_STATIC_ASSERT(sizeof(xring_fk_bt_codec_cfg_t)  == 25u,  "bt_codec_config must be 25 B");
XRING_FK_STATIC_ASSERT(sizeof(xring_fk_dev_port_info_t) == 100u, "adsp_dev_port_info must be 100 B");
XRING_FK_STATIC_ASSERT(sizeof(xring_fk_startup_info_t)  == 121u, "adsp_scene_startup_info must be 121 B");
XRING_FK_STATIC_ASSERT(sizeof(xring_fk_data_buf_info_t) == 12u,  "adsp_data_buf_info must be 12 B");
XRING_FK_STATIC_ASSERT(sizeof(xring_fk_aud_msg_t)       == 264u, "xring_aud_msg must be 264 B");
XRING_FK_STATIC_ASSERT(offsetof(xring_fk_dev_port_info_t, ul_peri_sel) == 12u, "ul_peri_sel offset must be 12");
XRING_FK_STATIC_ASSERT(offsetof(xring_fk_dev_port_info_t, dl_peri_sel) == 32u, "dl_peri_sel offset must be 32");
XRING_FK_STATIC_ASSERT(offsetof(xring_fk_startup_info_t, smem)         == 7u,  "smem offset must be 7");
XRING_FK_STATIC_ASSERT(offsetof(xring_fk_startup_info_t, port_info)    == 21u, "port_info offset must be 21");

typedef enum {
    XRING_FK_OK = 0,
    XRING_FK_ERR_ARG = -1,
    XRING_FK_ERR_DMA_ABOVE_4G = -2,
    XRING_FK_ERR_CMA_BOUNDS = -3,
    XRING_FK_ERR_OVERFLOW = -4,
    XRING_FK_ERR_LEN = -5,
    XRING_FK_ERR_TOKEN_MISMATCH = -6,
    XRING_FK_ERR_ADSP_FAIL = -7
} xring_fk_status_t;

typedef struct {
    uint8_t  scene_id;
    uint8_t  ins_id;
    uint8_t  msg_source;
    uint8_t  stream_codec_type;
    uint32_t sample_rate;
    uint8_t  channels;
    uint8_t  bit_width;
    uint64_t smem_paddr;      /* Data physical address (head sits at smem_paddr - 32) */
    uint32_t period_frames;   /* Frames per block */
    uint16_t period_count;    /* Number of blocks */
    uint32_t ch_map_info0;
    uint32_t ch_map_info1;
} xring_fk_startup_params_t;

/* ---- Unaligned-safe Little-Endian Serialization Helpers ---- */

static inline void xring_fk_zero(uint8_t *dst, size_t n)
{
    for (size_t i = 0u; i < n; ++i) {
        dst[i] = 0u;
    }
}

static inline void xring_fk_put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void xring_fk_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint16_t xring_fk_get_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t xring_fk_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

/* ---- 32-bit CMA Physical Address Hard Fence (fk-acore-api.c:46-78, RED-4) ---- */

static inline xring_fk_status_t xring_fk_validate_cma_range(uint64_t paddr,
                                                            uint64_t byte_len,
                                                            bool include_head_prefix,
                                                            uint32_t *out_pa32)
{
    if (byte_len == 0ULL) {
        return XRING_FK_ERR_ARG;
    }
    if (paddr > UINT64_MAX - byte_len) {
        return XRING_FK_ERR_OVERFLOW;
    }
    uint64_t start = paddr;
    if (include_head_prefix) {
        if (paddr < XRING_FK_SMEM_HEAD_SIZE) {
            return XRING_FK_ERR_CMA_BOUNDS;
        }
        start = paddr - XRING_FK_SMEM_HEAD_SIZE;
    }
    uint64_t end = paddr + byte_len;
    if (start >= XRING_FK_DMA_32BIT_LIMIT || end > XRING_FK_DMA_32BIT_LIMIT) {
        return XRING_FK_ERR_DMA_ABOVE_4G;
    }
    if (start < XRING_FK_CMA_BASE || end > XRING_FK_CMA_END) {
        return XRING_FK_ERR_CMA_BOUNDS;
    }
    if (out_pa32 != NULL) {
        *out_pa32 = (uint32_t)paddr;
    }
    return XRING_FK_OK;
}

/* ---- TDM Slot Mask & Channel Map Helpers (fk-acore-define.h:48, fk-acore.c:2456-2477) ---- */

static inline uint16_t xring_fk_channels_to_slot_mask(uint8_t channels)
{
    switch (channels) {
    case 1u:
    case 2u:
        return 0x0003u;
    case 3u:
    case 4u:
        return 0x000Fu;
    case 5u:
    case 6u:
        return 0x003Fu;
    case 7u:
    case 8u:
        return 0x00FFu;
    default:
        return 0x0000u;
    }
}

static inline uint32_t xring_fk_pack_ch_map8(const uint8_t slots[8], uint32_t count)
{
    uint32_t map = 0u;
    if (slots == NULL) {
        return 0u;
    }
    uint32_t n = (count > 8u) ? 8u : count;
    for (uint32_t i = 0u; i < n; ++i) {
        map |= ((uint32_t)(slots[i] & 0x0Fu)) << (4u * i);
    }
    return map;
}

/* ---- Header Pack / Unpack ---- */

static inline xring_fk_status_t xring_fk_pack_header(uint8_t *buf,
                                                     size_t buf_cap,
                                                     uint8_t scene_id,
                                                     uint8_t ins_id,
                                                     uint8_t cmd_id,
                                                     uint8_t func_id,
                                                     uint16_t total_len,
                                                     uint8_t result,
                                                     uint8_t msg_source)
{
    if (buf == NULL || buf_cap < sizeof(xring_fk_msg_header_t)) {
        return XRING_FK_ERR_ARG;
    }
    if (total_len < sizeof(xring_fk_msg_header_t) || total_len > XRING_FK_MBX_BLK_SIZE) {
        return XRING_FK_ERR_LEN;
    }
    if (scene_id >= XRING_FK_SCENE_MAX || cmd_id >= XRING_FK_CMD_MAX || msg_source >= XRING_FK_SRC_MAX) {
        return XRING_FK_ERR_ARG;
    }
    buf[0] = scene_id;
    buf[1] = ins_id;
    buf[2] = cmd_id;
    buf[3] = func_id;
    xring_fk_put_le16(buf + 4u, total_len);
    buf[6] = result;
    buf[7] = msg_source;
    return XRING_FK_OK;
}

static inline xring_fk_status_t xring_fk_unpack_header(const uint8_t *buf,
                                                       size_t buf_len,
                                                       xring_fk_msg_header_t *out_hdr)
{
    if (buf == NULL || out_hdr == NULL || buf_len < sizeof(xring_fk_msg_header_t)) {
        return XRING_FK_ERR_ARG;
    }
    uint16_t wire_len = xring_fk_get_le16(buf + 4u);
    if (wire_len < sizeof(xring_fk_msg_header_t) || wire_len > XRING_FK_MBX_BLK_SIZE || wire_len > buf_len) {
        return XRING_FK_ERR_LEN;
    }
    out_hdr->scene_id   = buf[0];
    out_hdr->ins_id     = buf[1];
    out_hdr->cmd_id     = buf[2];
    out_hdr->func_id    = buf[3];
    out_hdr->len        = wire_len;
    out_hdr->result     = buf[6];
    out_hdr->msg_source = buf[7];
    return XRING_FK_OK;
}

/* ---- Backend Port Parameter Builders: XR_TDM7_RX (Speaker) & XR_TDM9_TX (Mic) ---- */

static inline xring_fk_status_t xring_fk_fill_tdm7_rx_port(xring_fk_dev_port_info_t *port,
                                                           uint32_t sample_rate,
                                                           uint8_t channels,
                                                           uint8_t bit_width,
                                                           uint32_t ch_map0,
                                                           uint32_t ch_map1)
{
    if (port == NULL || sample_rate == 0u) {
        return XRING_FK_ERR_ARG;
    }
    if (bit_width != 16u && bit_width != 24u && bit_width != 32u) {
        return XRING_FK_ERR_ARG;
    }
    uint16_t slot_mask = xring_fk_channels_to_slot_mask(channels);
    if (slot_mask == 0u) {
        return XRING_FK_ERR_ARG;
    }
    xring_fk_zero((uint8_t *)port, sizeof(*port));
    uint8_t *p = (uint8_t *)port;
    /* port_id @ 0, enable_flag @ 4, dai_info @ 5..11 */
    xring_fk_put_le32(p + 0u, 1u << XRING_FK_PORT_ID_IIS7);
    p[4] = 1u;
    p[5] = XRING_FK_DAI_CODEC_NORMAL;
    xring_fk_put_le32(p + 6u, sample_rate);
    p[10] = channels;
    p[11] = bit_width;
    /* dl_peri_sel starts at offset 4+1+7+20 = 32; i2s7_slot is at dl+7 = 39 */
    xring_fk_put_le16(p + 39u, slot_mask);
    xring_fk_put_le32(p + 45u, ch_map0);
    xring_fk_put_le32(p + 49u, ch_map1);
    return XRING_FK_OK;
}

static inline xring_fk_status_t xring_fk_fill_tdm9_tx_port(xring_fk_dev_port_info_t *port,
                                                           uint32_t sample_rate,
                                                           uint8_t channels,
                                                           uint8_t bit_width,
                                                           uint8_t dai_codec_type,
                                                           uint32_t ch_map0,
                                                           uint32_t ch_map1)
{
    if (port == NULL || sample_rate == 0u) {
        return XRING_FK_ERR_ARG;
    }
    if (bit_width != 16u && bit_width != 24u && bit_width != 32u) {
        return XRING_FK_ERR_ARG;
    }
    uint16_t slot_mask = xring_fk_channels_to_slot_mask(channels);
    if (slot_mask == 0u || slot_mask > 0xFFu) {
        return XRING_FK_ERR_ARG;
    }
    xring_fk_zero((uint8_t *)port, sizeof(*port));
    uint8_t *p = (uint8_t *)port;
    /* port_id @ 0, enable_flag @ 4, dai_info @ 5..11 */
    xring_fk_put_le32(p + 0u, 1u << XRING_FK_PORT_ID_IIS9);
    p[4] = 1u;
    p[5] = dai_codec_type;
    xring_fk_put_le32(p + 6u, sample_rate);
    p[10] = channels;
    p[11] = bit_width;
    /* ul_peri_sel starts at offset 4+1+7 = 12 (fk-acore.c:2586-2592) */
    p[12] = (uint8_t)XRING_FK_PORT_ID_IIS9; /* l_i2s_idx */
    p[13] = 0u;                             /* l_i2s_chn */
    p[14] = (uint8_t)XRING_FK_PORT_ID_IIS9; /* r_i2s_idx */
    p[15] = 1u;                             /* r_i2s_chn */
    p[22] = (uint8_t)slot_mask;             /* i2s9_slot @ ul+10 */
    xring_fk_put_le32(p + 24u, ch_map0);    /* ch_map_info0 @ ul+12 */
    xring_fk_put_le32(p + 28u, ch_map1);    /* ch_map_info1 @ ul+16 */
    return XRING_FK_OK;
}

/* ---- Scene Lifecycle Message Builders ---- */

static inline xring_fk_status_t xring_fk_build_scene_startup(uint8_t *out_wire,
                                                             size_t wire_cap,
                                                             const xring_fk_startup_params_t *prm,
                                                             const xring_fk_dev_port_info_t *port_info,
                                                             uint16_t *out_len)
{
    const uint16_t total_len = (uint16_t)(sizeof(xring_fk_msg_header_t) + sizeof(xring_fk_startup_info_t)); /* 129 B */
    if (out_wire == NULL || prm == NULL || port_info == NULL || wire_cap < total_len) {
        return XRING_FK_ERR_ARG;
    }
    if (prm->sample_rate == 0u || prm->channels == 0u || prm->period_frames == 0u || prm->period_count == 0u) {
        return XRING_FK_ERR_ARG;
    }
    if (prm->bit_width != 16u && prm->bit_width != 24u && prm->bit_width != 32u) {
        return XRING_FK_ERR_ARG;
    }

    uint64_t bytes_per_frame = (uint64_t)prm->channels * ((uint64_t)prm->bit_width / 8ULL);
    if (prm->period_frames > (UINT32_MAX / (uint32_t)bytes_per_frame)) {
        return XRING_FK_ERR_OVERFLOW;
    }
    uint64_t blk_buf_size = (uint64_t)prm->period_frames * bytes_per_frame;
    uint64_t total_pcm_bytes = blk_buf_size * (uint64_t)prm->period_count;

    uint32_t paddr32 = 0u;
    xring_fk_status_t cst = xring_fk_validate_cma_range(prm->smem_paddr, total_pcm_bytes, true, &paddr32);
    if (cst != XRING_FK_OK) {
        return cst;
    }

    xring_fk_zero(out_wire, total_len);
    xring_fk_status_t hst = xring_fk_pack_header(out_wire, wire_cap,
                                                 prm->scene_id, prm->ins_id,
                                                 XRING_FK_CMD_SCENE_STARTUP, 0u,
                                                 total_len, 0u, prm->msg_source);
    if (hst != XRING_FK_OK) {
        return hst;
    }

    /* Payload starts at byte 8: stream_info (7 B) + share_mem (14 B) + dev_port_info (103 B) */
    uint8_t *pay = out_wire + sizeof(xring_fk_msg_header_t);
    pay[0] = prm->stream_codec_type;
    xring_fk_put_le32(pay + 1u, prm->sample_rate);
    pay[5] = prm->channels;
    pay[6] = prm->bit_width;

    /* adsp_share_mem @ pay+7..20 */
    xring_fk_put_le32(pay + 7u,  paddr32 - XRING_FK_SMEM_HEAD_SIZE); /* p_addr_head */
    xring_fk_put_le32(pay + 11u, paddr32);                           /* p_addr */
    xring_fk_put_le32(pay + 15u, (uint32_t)blk_buf_size);
    xring_fk_put_le16(pay + 19u, prm->period_count);

    /* adsp_dev_port_info @ pay+21..123 */
    const uint8_t *pbytes = (const uint8_t *)port_info;
    for (size_t i = 0u; i < sizeof(xring_fk_dev_port_info_t); ++i) {
        pay[21u + i] = pbytes[i];
    }

    if (out_len != NULL) {
        *out_len = total_len;
    }
    return XRING_FK_OK;
}

/* Convenience builders for O81A default backends */
static inline xring_fk_status_t xring_fk_build_tdm7_speaker_startup(uint8_t *out_wire,
                                                                    size_t wire_cap,
                                                                    uint8_t ins_id,
                                                                    uint64_t smem_paddr,
                                                                    uint32_t period_frames,
                                                                    uint16_t period_count,
                                                                    uint16_t *out_len)
{
    static const uint8_t kChMap[8] = { 0u, 1u, 2u, 3u, 0u, 0u, 0u, 0u };
    uint32_t map0 = xring_fk_pack_ch_map8(kChMap, 4u);
    xring_fk_dev_port_info_t port;
    xring_fk_status_t st = xring_fk_fill_tdm7_rx_port(&port, 48000u, 4u, 24u, map0, 0u);
    if (st != XRING_FK_OK) {
        return st;
    }
    xring_fk_startup_params_t prm;
    prm.scene_id = XRING_FK_SCENE_FAST_PLAY;
    prm.ins_id = ins_id;
    prm.msg_source = XRING_FK_SRC_AP_AUDIO_MSG;
    prm.stream_codec_type = 0u;
    prm.sample_rate = 48000u;
    prm.channels = 4u;
    prm.bit_width = 24u;
    prm.smem_paddr = smem_paddr;
    prm.period_frames = period_frames;
    prm.period_count = period_count;
    prm.ch_map_info0 = map0;
    prm.ch_map_info1 = 0u;
    return xring_fk_build_scene_startup(out_wire, wire_cap, &prm, &port, out_len);
}

static inline xring_fk_status_t xring_fk_build_tdm9_mic_startup(uint8_t *out_wire,
                                                                size_t wire_cap,
                                                                uint8_t ins_id,
                                                                uint64_t smem_paddr,
                                                                uint32_t period_frames,
                                                                uint16_t period_count,
                                                                uint16_t *out_len)
{
    static const uint8_t kChMap[8] = { 0u, 1u, 2u, 3u, 0u, 0u, 0u, 0u };
    uint32_t map0 = xring_fk_pack_ch_map8(kChMap, 4u);
    xring_fk_dev_port_info_t port;
    xring_fk_status_t st = xring_fk_fill_tdm9_tx_port(&port, 48000u, 4u, 16u, XRING_FK_DAI_CODEC_OZO, map0, 0u);
    if (st != XRING_FK_OK) {
        return st;
    }
    xring_fk_startup_params_t prm;
    prm.scene_id = XRING_FK_SCENE_NORMAL_RECORD;
    prm.ins_id = ins_id;
    prm.msg_source = XRING_FK_SRC_AP_AUDIO_MSG;
    prm.stream_codec_type = 0u;
    prm.sample_rate = 48000u;
    prm.channels = 4u;
    prm.bit_width = 16u;
    prm.smem_paddr = smem_paddr;
    prm.period_frames = period_frames;
    prm.period_count = period_count;
    prm.ch_map_info0 = map0;
    prm.ch_map_info1 = 0u;
    return xring_fk_build_scene_startup(out_wire, wire_cap, &prm, &port, out_len);
}

/* Header-only scene commands: START / PAUSE / RESUME / FLUSH / STOP / SHUTDOWN (release). */
static inline xring_fk_status_t xring_fk_build_simple_ctrl(uint8_t *out_wire,
                                                           size_t wire_cap,
                                                           uint8_t scene_id,
                                                           uint8_t ins_id,
                                                           uint8_t cmd_id,
                                                           uint8_t func_id,
                                                           uint8_t msg_source,
                                                           uint16_t *out_len)
{
    const uint16_t total_len = (uint16_t)sizeof(xring_fk_msg_header_t);
    xring_fk_status_t st = xring_fk_pack_header(out_wire, wire_cap,
                                                scene_id, ins_id, cmd_id, func_id,
                                                total_len, 0u, msg_source);
    if (st == XRING_FK_OK && out_len != NULL) {
        *out_len = total_len;
    }
    return st;
}

static inline xring_fk_status_t xring_fk_build_start(uint8_t *out_wire, size_t cap, uint8_t scene, uint8_t ins, uint16_t *len)
{
    return xring_fk_build_simple_ctrl(out_wire, cap, scene, ins, XRING_FK_CMD_AUD_CTRL, XRING_FK_CTRL_START, XRING_FK_SRC_AP_AUDIO_MSG, len);
}

static inline xring_fk_status_t xring_fk_build_pause(uint8_t *out_wire, size_t cap, uint8_t scene, uint8_t ins, uint16_t *len)
{
    return xring_fk_build_simple_ctrl(out_wire, cap, scene, ins, XRING_FK_CMD_AUD_CTRL, XRING_FK_CTRL_PAUSE, XRING_FK_SRC_AP_AUDIO_MSG, len);
}

static inline xring_fk_status_t xring_fk_build_resume(uint8_t *out_wire, size_t cap, uint8_t scene, uint8_t ins, uint16_t *len)
{
    return xring_fk_build_simple_ctrl(out_wire, cap, scene, ins, XRING_FK_CMD_AUD_CTRL, XRING_FK_CTRL_RESUME, XRING_FK_SRC_AP_AUDIO_MSG, len);
}

static inline xring_fk_status_t xring_fk_build_stop(uint8_t *out_wire, size_t cap, uint8_t scene, uint8_t ins, uint16_t *len)
{
    return xring_fk_build_simple_ctrl(out_wire, cap, scene, ins, XRING_FK_CMD_AUD_CTRL, XRING_FK_CTRL_STOP, XRING_FK_SRC_AP_AUDIO_MSG, len);
}

static inline xring_fk_status_t xring_fk_build_release(uint8_t *out_wire, size_t cap, uint8_t scene, uint8_t ins, uint16_t *len)
{
    return xring_fk_build_simple_ctrl(out_wire, cap, scene, ins, XRING_FK_CMD_SCENE_SHUTDOWN, 0u, XRING_FK_SRC_AP_AUDIO_MSG, len);
}

/* Data transfer WRITE / READ message with 32-bit CMA fence check */
static inline xring_fk_status_t xring_fk_build_data_msg(uint8_t *out_wire,
                                                        size_t wire_cap,
                                                        uint8_t scene_id,
                                                        uint8_t ins_id,
                                                        bool is_write,
                                                        uint64_t buf_paddr,
                                                        uint32_t data_len,
                                                        uint32_t frame_no,
                                                        uint16_t *out_len)
{
    const uint16_t total_len = (uint16_t)(sizeof(xring_fk_msg_header_t) + sizeof(xring_fk_data_buf_info_t)); /* 20 B */
    if (out_wire == NULL || wire_cap < total_len) {
        return XRING_FK_ERR_ARG;
    }
    uint32_t pa32 = 0u;
    xring_fk_status_t cst = xring_fk_validate_cma_range(buf_paddr, data_len, false, &pa32);
    if (cst != XRING_FK_OK) {
        return cst;
    }
    uint8_t func_id = is_write ? (uint8_t)XRING_FK_CTRL_WRITE : (uint8_t)XRING_FK_CTRL_READ;
    xring_fk_status_t hst = xring_fk_pack_header(out_wire, wire_cap,
                                                 scene_id, ins_id,
                                                 XRING_FK_CMD_AUD_CTRL, func_id,
                                                 total_len, 0u, XRING_FK_SRC_AP_AUDIO_MSG);
    if (hst != XRING_FK_OK) {
        return hst;
    }
    uint8_t *pay = out_wire + sizeof(xring_fk_msg_header_t);
    xring_fk_put_le32(pay + 0u, pa32);
    xring_fk_put_le32(pay + 4u, data_len);
    xring_fk_put_le32(pay + 8u, frame_no);
    if (out_len != NULL) {
        *out_len = total_len;
    }
    return XRING_FK_OK;
}

static inline xring_fk_status_t xring_fk_unpack_data_msg(const uint8_t *wire,
                                                         size_t wire_len,
                                                         xring_fk_msg_header_t *out_hdr,
                                                         xring_fk_data_buf_info_t *out_buf)
{
    if (out_hdr == NULL || out_buf == NULL) {
        return XRING_FK_ERR_ARG;
    }
    xring_fk_status_t st = xring_fk_unpack_header(wire, wire_len, out_hdr);
    if (st != XRING_FK_OK) {
        return st;
    }
    if (out_hdr->len < sizeof(xring_fk_msg_header_t) + sizeof(xring_fk_data_buf_info_t)) {
        return XRING_FK_ERR_LEN;
    }
    const uint8_t *pay = wire + sizeof(xring_fk_msg_header_t);
    out_buf->phy_addr = xring_fk_get_le32(pay + 0u);
    out_buf->len      = xring_fk_get_le32(pay + 4u);
    out_buf->frame_no = xring_fk_get_le32(pay + 8u);
    return XRING_FK_OK;
}

/* Match incoming ADSP response header against pending request token (scene, ins, cmd, func, source) */
static inline xring_fk_status_t xring_fk_match_response(const xring_fk_msg_header_t *req_hdr,
                                                        const xring_fk_msg_header_t *rsp_hdr,
                                                        uint8_t *out_adsp_result)
{
    if (req_hdr == NULL || rsp_hdr == NULL) {
        return XRING_FK_ERR_ARG;
    }
    if (req_hdr->scene_id != rsp_hdr->scene_id ||
        req_hdr->ins_id != rsp_hdr->ins_id ||
        req_hdr->cmd_id != rsp_hdr->cmd_id ||
        req_hdr->func_id != rsp_hdr->func_id ||
        req_hdr->msg_source != rsp_hdr->msg_source) {
        return XRING_FK_ERR_TOKEN_MISMATCH;
    }
    if (out_adsp_result != NULL) {
        *out_adsp_result = rsp_hdr->result;
    }
    return (rsp_hdr->result == XRING_FK_RSP_MSG_OK) ? XRING_FK_OK : XRING_FK_ERR_ADSP_FAIL;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_FK_ACORE_PROTO_H */
