/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringFfaCore.h — Pure C11 ARM FF-A v1.0 direct-request client for XRING O1
 * secure partition xsp1 (part_id = 0x8001) and EL3 SPI9 pinctrl SMC.
 *
 * Register ABI verified against live vendor_boot_a modules:
 *   - xrsp_driver.ko (xrsp_ffa_direct_message / xrsp_ffa_probe)
 *   - xr_ffa-module.ko (ffa_sync_send_receive -> 64-bit 0xC400006F)
 *   - xr_ip_reset.ko (scr_control_deassert -> [x3]=fid/ret, [x4..x7]=data0..3)
 */
#ifndef XRING_FFA_CORE_H
#define XRING_FFA_CORE_H

#include <stdint.h>
#include <string.h>

/* ARM FF-A v1.0 SMC function IDs */
#define XRING_FFA_ERROR_32         0x84000060ULL
#define XRING_FFA_SUCCESS_32       0x84000061ULL
#define XRING_FFA_INTERRUPT_32     0x84000062ULL
#define XRING_FFA_VERSION_32       0x84000063ULL
#define XRING_FFA_ID_GET_32        0x84000069ULL
#define XRING_FFA_RUN_32           0x8400006DULL
#define XRING_FFA_DIRECT_REQ_64    0xC400006FULL
#define XRING_FFA_DIRECT_RESP_64   0xC4000070ULL

#define XRING_FFA_VERSION_1_0      0x00010000ULL
#define XRING_FFA_XSP1_PART_ID     0x8001u

/* XRING O1 xsp1 FF-A FIDs (bl31_smc_id.h / clk_resource.h) */
#define XRING_FFA_FID_RESET_SET    0xC3001400ULL
#define XRING_FFA_FID_RESET_GET    0xC3001401ULL
#define XRING_FFA_FID_IOC_CFG_GET  0xC3001D00ULL
#define XRING_FFA_FID_IOC_CFG_SET  0xC3001D01ULL
#define XRING_FFA_FID_IOC_FUNC_GET 0xC3001D02ULL
#define XRING_FFA_FID_IOC_FUNC_SET 0xC3001D03ULL
#define XRING_FFA_FID_CLK_SECDIV   0xC3002803ULL
#define XRING_FFA_FID_CLK_SECGATE  0xC3002804ULL

/* Direct EL3 SMC FID (spi-xr-mmio.c:510) */
#define XRING_SMC_FID_SPI_PINCTRL  0xC3002C00ULL
#define XRING_SPI_PINCTRL_DEFAULT  0ULL
#define XRING_SPI_PINCTRL_SLEEP    1ULL

/* SPI9 (SPI_DMA) clock & reset constants (clk_resource.h / xr_o1_reset.c / lpis_crg.h) */
#define XRING_FFA_CLK_OPS_READ     0ULL
#define XRING_FFA_CLK_OPS_WRITE    1ULL
#define XRING_SAFE_PCLK_SPI_DMA_GT 6ULL
#define XRING_SAFE_CLK_SPI_DMA_GT  8ULL
#define XRING_SAFE_DIV_CLK_SPI_DMA 0ULL

#define XRING_RST_OP_ASSERT        0ULL
#define XRING_RST_OP_DEASSERT      1ULL
#define XRING_RST_METHOD_SCR       0ULL
#define XRING_RST_ID_LPIS          1u
#define XRING_LPIS_CRG_RST0_W1S    0x0820u
#define XRING_SPI9_PRST_SHIFT      8u
#define XRING_SPI9_RST_SHIFT       19u

static inline uint32_t xring_rst_pack(uint8_t id, uint16_t offset, uint8_t shift)
{
    return (((uint32_t)id & 0xFFu) << 24) |
           (((uint32_t)offset & 0xFFFFu) << 8) |
           ((uint32_t)shift & 0xFFu);
}

struct XringFfaMsg {
    union {
        uint64_t fid;
        uint64_t ret;
    };
    uint64_t data0;
    uint64_t data1;
    uint64_t data2;
    uint64_t data3;
};

typedef void (*xring_smc_call_fn)(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                  uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                                  uint64_t out[8], void *ctx);

struct XringFfaClient {
    xring_smc_call_fn smc;
    void *ctx;
    uint32_t version;
    uint16_t sender_id;
    uint16_t dest_id;
    int initialized;
    uint32_t last_step;
    uint64_t last_out0;
    uint64_t last_msg_ret;
};

static inline int xring_ffa_init(struct XringFfaClient *cli, xring_smc_call_fn smc, void *ctx)
{
    if (!cli || !smc) {
        return -1;
    }
    memset(cli, 0, sizeof(*cli));
    cli->smc = smc;
    cli->ctx = ctx;
    cli->dest_id = XRING_FFA_XSP1_PART_ID;

    uint64_t out[8] = {0};
    smc(XRING_FFA_VERSION_32, XRING_FFA_VERSION_1_0, 0, 0, 0, 0, 0, 0, out, ctx);
    uint32_t ver = (uint32_t)out[0];
    if (ver == 0xFFFFFFFFu || ver < (uint32_t)XRING_FFA_VERSION_1_0) {
        return -2;
    }
    cli->version = ver;

    memset(out, 0, sizeof(out));
    smc(XRING_FFA_ID_GET_32, 0, 0, 0, 0, 0, 0, 0, out, ctx);
    if ((uint32_t)out[0] != (uint32_t)XRING_FFA_SUCCESS_32) {
        return -3;
    }
    cli->sender_id = (uint16_t)(out[2] & 0xFFFFu);
    cli->initialized = 1;
    return 0;
}

static inline int xring_ffa_direct_req(struct XringFfaClient *cli, struct XringFfaMsg *msg)
{
    if (!cli || !cli->initialized || !cli->smc || !msg) {
        return -1;
    }
    uint64_t endpoints = ((uint64_t)cli->sender_id << 16) | (uint64_t)cli->dest_id;
    uint64_t out[8] = {0};

    cli->smc(XRING_FFA_DIRECT_REQ_64, endpoints, 0,
             msg->fid, msg->data0, msg->data1, msg->data2, msg->data3,
             out, cli->ctx);

    for (unsigned retries = 0u; retries < 64u && (uint32_t)out[0] == (uint32_t)XRING_FFA_INTERRUPT_32; ++retries) {
        uint64_t run_target = out[1];
        memset(out, 0, sizeof(out));
        cli->smc(XRING_FFA_RUN_32, run_target, 0, 0, 0, 0, 0, 0, out, cli->ctx);
    }

    if (out[0] != XRING_FFA_DIRECT_RESP_64) {
        cli->last_out0 = out[0];
        return -2;
    }
    cli->last_out0 = out[0];
    cli->last_msg_ret = out[3];
    msg->ret   = out[3];
    msg->data0 = out[4];
    msg->data1 = out[5];
    msg->data2 = out[6];
    msg->data3 = out[7];
    return 0;
}

static inline int xring_ffa_ioc_func_get(struct XringFfaClient *cli, uint32_t group, uint32_t *val_out)
{
    struct XringFfaMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.fid = XRING_FFA_FID_IOC_FUNC_GET;
    msg.data0 = group;
    int rc = xring_ffa_direct_req(cli, &msg);
    if (rc != 0) return rc;
    if (msg.ret != 0ULL) return -13;
    if (val_out) *val_out = (uint32_t)msg.data1;
    return 0;
}

static inline int xring_ffa_ioc_func_set(struct XringFfaClient *cli, uint32_t group, uint32_t val)
{
    struct XringFfaMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.fid = XRING_FFA_FID_IOC_FUNC_SET;
    msg.data0 = group;
    msg.data1 = val;
    int rc = xring_ffa_direct_req(cli, &msg);
    if (rc != 0) return rc;
    return (msg.ret == 0ULL) ? 0 : -14;
}

static inline int xring_ffa_ioc_cfg_get(struct XringFfaClient *cli, uint32_t group, uint32_t *val_out)
{
    struct XringFfaMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.fid = XRING_FFA_FID_IOC_CFG_GET;
    msg.data0 = group;
    int rc = xring_ffa_direct_req(cli, &msg);
    if (rc != 0) return rc;
    if (msg.ret != 0ULL) return -15;
    if (val_out) *val_out = (uint32_t)msg.data1;
    return 0;
}

static inline int xring_ffa_ioc_cfg_set(struct XringFfaClient *cli, uint32_t group, uint32_t val)
{
    struct XringFfaMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.fid = XRING_FFA_FID_IOC_CFG_SET;
    msg.data0 = group;
    msg.data1 = val;
    int rc = xring_ffa_direct_req(cli, &msg);
    if (rc != 0) return rc;
    return (msg.ret == 0ULL) ? 0 : -16;
}

static inline int xring_ffa_spi9_configure_pins(struct XringFfaClient *cli)
{
    /*
     * o81a SPI9 secure IOC groups (pinctrl-o1.c lines 2079-2083, reg 2148..2164 >= 0x800):
     *   - PAD_GPIO_076 (IRQ):  func=0 (GPIO), bias-disable, ds=1
     *   - PAD_GPIO_077 (CLK):  func=4 (SPI9), bias-disable, ds=4
     *   - PAD_GPIO_078 (MOSI): func=4 (SPI9), bias-disable, ds=4
     *   - PAD_GPIO_079 (MISO): func=4 (SPI9), bias-disable, ds=4
     *   - PAD_GPIO_080 (CS):   func=0 (GPIO), bias-disable, ds=4
     */
    static const struct { uint32_t grp; uint32_t func; uint32_t ds; } kPins[5] = {
        {76u, 0u, 1u},
        {77u, 4u, 4u},
        {78u, 4u, 4u},
        {79u, 4u, 4u},
        {80u, 0u, 4u},
    };
    for (unsigned i = 0u; i < 5u; ++i) {
        uint32_t v = 0u;
        int rc = xring_ffa_ioc_func_get(cli, kPins[i].grp, &v);
        if (rc != 0) return rc;
        v = (v & ~0x7u) | (kPins[i].func & 0x7u);
        rc = xring_ffa_ioc_func_set(cli, kPins[i].grp, v);
        if (rc != 0) return rc;

        v = 0u;
        rc = xring_ffa_ioc_cfg_get(cli, kPins[i].grp, &v);
        if (rc != 0) return rc;
        v = (v & ~0xFCu) | ((kPins[i].ds & 0xFu) << 4); /* bias-disable (bits 3:2=0), ds (bits 7:4) */
        rc = xring_ffa_ioc_cfg_set(cli, kPins[i].grp, v);
        if (rc != 0) return rc;
    }
    return 0;
}

static inline int xring_ffa_clk_secgate(struct XringFfaClient *cli, uint64_t safe_id, uint64_t enable)
{
    struct XringFfaMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.fid = XRING_FFA_FID_CLK_SECGATE;
    msg.data0 = safe_id;
    msg.data1 = XRING_FFA_CLK_OPS_WRITE;
    msg.data2 = enable ? 1ULL : 0ULL;
    int rc = xring_ffa_direct_req(cli, &msg);
    if (rc != 0) return rc;
    return (msg.ret == 0ULL) ? 0 : -10;
}

static inline int xring_ffa_clk_secdiv_read(struct XringFfaClient *cli, uint64_t safe_id, uint64_t *val_out)
{
    struct XringFfaMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.fid = XRING_FFA_FID_CLK_SECDIV;
    msg.data0 = safe_id;
    msg.data1 = XRING_FFA_CLK_OPS_READ;
    int rc = xring_ffa_direct_req(cli, &msg);
    if (rc != 0) return rc;
    if (val_out) *val_out = msg.ret;
    return 0;
}

static inline int xring_ffa_reset_deassert(struct XringFfaClient *cli, uint32_t packed_rst)
{
    struct XringFfaMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.fid = XRING_FFA_FID_RESET_SET;
    msg.data0 = XRING_RST_OP_DEASSERT;
    msg.data1 = XRING_RST_METHOD_SCR;
    msg.data2 = (uint64_t)packed_rst;
    int rc = xring_ffa_direct_req(cli, &msg);
    if (rc != 0) return rc;
    return (msg.ret == 0ULL) ? 0 : -11;
}

static inline int xring_smc_spi9_pinctrl(struct XringFfaClient *cli, uint64_t state)
{
    if (!cli || !cli->smc) return -1;
    uint64_t out[8] = {0};
    cli->smc(XRING_SMC_FID_SPI_PINCTRL, state, 0, 0, 0, 0, 0, 0, out, cli->ctx);
    cli->last_out0 = out[0];
    return (out[0] == 0ULL) ? 0 : -12;
}

static inline int xring_spi9_secure_power_up(struct XringFfaClient *cli, uint64_t *clk_div_out)
{
    int rc;
    cli->last_step = 1u;
    if ((rc = xring_ffa_spi9_configure_pins(cli)) != 0) {
        /* Non-fatal if BL31 restricts direct IOC set; proceed to FID_SPI_MISC_PINCTRL */
    }
    cli->last_step = 2u;
    if ((rc = xring_smc_spi9_pinctrl(cli, XRING_SPI_PINCTRL_DEFAULT)) != 0) return rc;
    cli->last_step = 3u;
    if ((rc = xring_ffa_clk_secgate(cli, XRING_SAFE_PCLK_SPI_DMA_GT, 1ULL)) != 0) return rc;
    cli->last_step = 4u;
    if ((rc = xring_ffa_clk_secgate(cli, XRING_SAFE_CLK_SPI_DMA_GT, 1ULL)) != 0) return rc;
    cli->last_step = 5u;
    if ((rc = xring_ffa_clk_secdiv_read(cli, XRING_SAFE_DIV_CLK_SPI_DMA, clk_div_out)) != 0) return rc;
    cli->last_step = 6u;
    if ((rc = xring_ffa_reset_deassert(cli, xring_rst_pack(XRING_RST_ID_LPIS, XRING_LPIS_CRG_RST0_W1S, XRING_SPI9_PRST_SHIFT))) != 0) return rc;
    cli->last_step = 7u;
    if ((rc = xring_ffa_reset_deassert(cli, xring_rst_pack(XRING_RST_ID_LPIS, XRING_LPIS_CRG_RST0_W1S, XRING_SPI9_RST_SHIFT))) != 0) return rc;
    cli->last_step = 0u;
    return 0;
}

#endif /* XRING_FFA_CORE_H */
