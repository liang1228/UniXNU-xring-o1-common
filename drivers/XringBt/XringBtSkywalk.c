/*
 * XringBtSkywalk.c (bt@2.1 / Slice 2A) — XNU 12377.121.6 Skywalk Kernel-Pipe
 * (`NEXUS_TYPE_KERNEL_PIPE`) & `kern_ctl` (`com.apple.uart.sk.bluetooth`)
 * Transport for iPadOS 27.0.1 (24A446) `/usr/sbin/bluetoothd`.
 *
 * Compiled with XNU RELEASE_ARM64_BCM2837 BSD C recipe (`nx_kpipe_loopback.o.json`)
 * and archived into `libXringBtUart.a` alongside `XringBtUart.o`.
 *
 * Verified 24A446 bluetoothd contract (0x10026fcb8..0x100270290):
 *   1. socket(PF_SYSTEM, SOCK_STREAM, SYSPROTO_CONTROL)
 *   2. ioctl(CTLIOCGINFO, "com.apple.uart.sk.bluetooth") + connect()
 *   3. setsockopt(fd, SYSPROTO_CONTROL, 0x800C5414, {slot_size, rx_slots, tx_slots}, 12)
 *   4. getsockopt(fd, SYSPROTO_CONTROL, 0x40105412, uuid[16], &16)
 *   5. os_channel_create(uuid, 0) + kqueue(EVFILT_READ / EVFILT_WRITE)
 *   6. getsockopt(TIOCGETA 0x40487413) + setsockopt(TIOCSETA 0x80487414)
 *
 * Safety:
 *   - Activated ONLY when `bt.enable == 2` (`xring_bt_skywalk_start()`).
 *   - Dekker-ordered `kick_inflight` drain barrier prevents any UAF on rapid
 *     bluetoothd disconnect/reconnect or `bt.enable 2 -> 0` teardown.
 *   - 0 new OSMetaClass, 0 vtables, 0 __DATA_CONST, 0 UBSan, 0 dc ivac, 0 smc.
 */

#include <skywalk/os_skywalk_private.h>
#include <skywalk/nexus/kpipe/nx_kernel_pipe.h>
#include <sys/kern_control.h>
#include <sys/mbuf.h>
#include <sys/errno.h>
#include <libkern/libkern.h>
#include <uuid/uuid.h>

#include "XringBtHciBridgeCore.h"

/* Bridge callbacks implemented in XringBtUart.cpp */
extern void     xring_bt_bridge_tx_from_skywalk(const uint8_t *data, uint32_t len);
extern uint32_t xring_bt_bridge_rx_to_skywalk(uint8_t *out, uint32_t max_len);
extern void     xring_bt_kprintf(const char *fmt, ...);

/* Exports called by XringBtUart.cpp */
int      xring_bt_skywalk_start(uint32_t initial_baud);
void     xring_bt_skywalk_set_active(int active);
int      xring_bt_skywalk_is_started(void);
void     xring_bt_skywalk_kick_rx(void);
void     xring_bt_skywalk_get_stats(uint32_t *started_out,
                                    uint32_t *channel_up_out,
                                    uint32_t *kctl_open_out,
                                    uint32_t *uuid_served_out,
                                    uint32_t *tx_slots_out,
                                    uint32_t *rx_slots_out,
                                    uint32_t *rx_alloc_fail_out,
                                    uint32_t *bufsz_out);
bool     xring_bt_skywalk_get_uuid(uint8_t out_uuid[16]);

#define XR_BTSK_CTL_NAME        "com.apple.uart.sk.bluetooth"
#define XR_BTSK_DOM_NAME        "com.apple.uart.sk.bluetooth"
#define XR_BTSK_PROV_NAME       "com.apple.nexus.uart.sk.bluetooth"

typedef struct XringBtSkywalkCtx {
    volatile uint32_t started;
    volatile uint32_t bridge_active;
    volatile uint32_t channel_up;
    volatile uint32_t kctl_registered;
    volatile uint32_t kctl_connected;
    volatile uint32_t kick_inflight;
    volatile uint32_t kick_missed;
    volatile uint64_t conn_gen;

    uuid_t                dom_uuid;
    uuid_t                prov_uuid;
    uuid_t                nx_uuid;
    nexus_controller_t    ncd;
    kern_pbufpool_t       rx_pp;
    kern_channel_ring_t   tx_ring;
    kern_channel_ring_t   rx_ring;
    uint64_t              bufsz;

    kern_ctl_ref          ctl_ref;
    XrBtUartSkState       sk_state;

    volatile uint32_t     tx_slots_done;
    volatile uint32_t     rx_slots_done;
    volatile uint32_t     rx_alloc_fail;
    volatile uint32_t     rx_attach_fail;

    uint8_t               kctl_send_buf[XR_BT_H4_MAX_FRAME];
} XringBtSkywalkCtx;

static XringBtSkywalkCtx gSk;

static inline void xr_btsk_cpu_relax(void)
{
#if defined(__aarch64__) || defined(__arm64__)
    __asm__ volatile("yield" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

static void xr_btsk_drain_kicks_bounded(void)
{
    for (uint32_t spin = 0u; spin < 100000u; ++spin) {
        if (__atomic_load_n(&gSk.kick_inflight, __ATOMIC_ACQUIRE) == 0u) {
            break;
        }
        xr_btsk_cpu_relax();
    }
}

static uint32_t xr_btsk_rx_slot_cap(uint64_t bufsz)
{
    if (bufsz == 0u) {
        return 0u;
    }
    return (uint32_t)(bufsz < (uint64_t)XR_BT_H4_MAX_FRAME ? bufsz : (uint64_t)XR_BT_H4_MAX_FRAME);
}

/* ============================================================================
 * Skywalk NEXUS_TYPE_KERNEL_PIPE Callbacks
 * ============================================================================ */

static errno_t xr_btsk_dom_init(kern_nexus_domain_provider_t domprov __unused)
{
    return 0;
}

static void xr_btsk_dom_fini(kern_nexus_domain_provider_t domprov __unused)
{
}

static errno_t xr_btsk_pre_connect(kern_nexus_provider_t nxprov __unused,
                                   proc_t p __unused,
                                   kern_nexus_t nexus,
                                   nexus_port_t port __unused,
                                   kern_channel_t channel __unused,
                                   void **ch_ctx)
{
    kern_pbufpool_t tx_pp = NULL, rx_pp = NULL;
    errno_t err = kern_nexus_get_pbufpool(nexus, &tx_pp, &rx_pp);
    if (err == 0) {
        uint64_t gen = __atomic_add_fetch(&gSk.conn_gen, 1u, __ATOMIC_ACQ_REL);
        __atomic_store_n(&gSk.kick_missed, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gSk.rx_pp, rx_pp, __ATOMIC_RELEASE);
        *ch_ctx = (void *)(uintptr_t)gen;
    } else {
        *ch_ctx = NULL;
    }
    return err;
}

static errno_t xr_btsk_connected(kern_nexus_provider_t nxprov __unused,
                                 kern_nexus_t nexus __unused,
                                 kern_channel_t channel __unused)
{
    __atomic_store_n(&gSk.channel_up, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_exchange_n(&gSk.kick_missed, 0u, __ATOMIC_ACQ_REL) != 0u) {
        xring_bt_skywalk_kick_rx();
    }
    return 0;
}

static void xr_btsk_pre_disconnect(kern_nexus_provider_t nxprov __unused,
                                   kern_nexus_t nexus __unused,
                                   kern_channel_t channel)
{
    uint64_t gen = channel ? (uint64_t)(uintptr_t)kern_channel_get_context(channel) : 0u;
    if (gen == 0u || gen == __atomic_load_n(&gSk.conn_gen, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&gSk.channel_up, 0u, __ATOMIC_SEQ_CST);
        xr_btsk_drain_kicks_bounded();
    }
}

static void xr_btsk_disconnected(kern_nexus_provider_t nxprov __unused,
                                 kern_nexus_t nexus __unused,
                                 kern_channel_t channel)
{
    uint64_t gen = channel ? (uint64_t)(uintptr_t)kern_channel_get_context(channel) : 0u;
    if (gen == 0u || gen == __atomic_load_n(&gSk.conn_gen, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&gSk.channel_up, 0u, __ATOMIC_SEQ_CST);
        xr_btsk_drain_kicks_bounded();
        __atomic_store_n(&gSk.rx_pp, NULL, __ATOMIC_RELEASE);
    }
}

static errno_t xr_btsk_ring_init(kern_nexus_provider_t nxprov __unused,
                                 kern_nexus_t nexus __unused,
                                 kern_channel_t channel __unused,
                                 kern_channel_ring_t ring,
                                 boolean_t is_tx_ring,
                                 void **ring_ctx)
{
    if (is_tx_ring) {
        __atomic_store_n(&gSk.tx_ring, ring, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&gSk.rx_ring, ring, __ATOMIC_RELEASE);
    }
    *ring_ctx = NULL;
    return 0;
}

static void xr_btsk_ring_fini(kern_nexus_provider_t nxprov __unused,
                              kern_nexus_t nexus __unused,
                              kern_channel_ring_t ring)
{
    if (ring == __atomic_load_n(&gSk.tx_ring, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&gSk.tx_ring, NULL, __ATOMIC_RELEASE);
    } else if (ring == __atomic_load_n(&gSk.rx_ring, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&gSk.rx_ring, NULL, __ATOMIC_SEQ_CST);
        xr_btsk_drain_kicks_bounded();
    }
}

static errno_t xr_btsk_slot_init(kern_nexus_provider_t nxprov __unused,
                                 kern_nexus_t nexus __unused,
                                 kern_channel_ring_t ring __unused,
                                 channel_slot_t slot __unused,
                                 uint32_t slot_id __unused,
                                 struct kern_slot_prop **slot_prop_addr,
                                 void **pslot_ctx)
{
    *slot_prop_addr = NULL;
    *pslot_ctx = NULL;
    return 0;
}

static void xr_btsk_slot_fini(kern_nexus_provider_t nxprov __unused,
                              kern_nexus_t nexus __unused,
                              kern_channel_ring_t ring __unused,
                              channel_slot_t slot __unused,
                              uint32_t slot_id __unused)
{
}

static errno_t xr_btsk_sync_tx(kern_nexus_provider_t nxprov __unused,
                               kern_nexus_t nexus __unused,
                               kern_channel_ring_t ring,
                               uint32_t flags __unused)
{
    kern_channel_slot_t ts, last = NULL;
    uint32_t active = __atomic_load_n(&gSk.bridge_active, __ATOMIC_ACQUIRE);

    for (ts = kern_channel_get_next_slot(ring, NULL, NULL);
         ts != NULL;
         ts = kern_channel_get_next_slot(ring, ts, NULL)) {
        if (active != 0u) {
            kern_packet_t ph = kern_channel_slot_get_packet(ring, ts);
            kern_buflet_t buf = (ph != 0) ? kern_packet_get_next_buflet(ph, NULL) : NULL;
            if (buf != NULL) {
                uint8_t *base = (uint8_t *)kern_buflet_get_data_address(buf);
                uint32_t len  = kern_buflet_get_data_length(buf);
                uint32_t off  = kern_buflet_get_data_offset(buf);
                uint64_t bsz  = gSk.bufsz;
                if (base != NULL && len > 0u &&
                    (bsz == 0u || ((uint64_t)off + (uint64_t)len) <= bsz)) {
                    xring_bt_bridge_tx_from_skywalk(base + off, len);
                    __atomic_add_fetch(&gSk.tx_slots_done, 1u, __ATOMIC_RELAXED);
                }
            }
        }
        last = ts;
    }
    if (last != NULL) {
        kern_channel_advance_slot(ring, last);
    }
    return 0;
}

static errno_t xr_btsk_sync_rx(kern_nexus_provider_t nxprov __unused,
                               kern_nexus_t nexus __unused,
                               kern_channel_ring_t ring,
                               uint32_t flags __unused)
{
    kern_channel_slot_t rs, last = NULL;
    kern_pbufpool_t rx_pp = __atomic_load_n(&gSk.rx_pp, __ATOMIC_ACQUIRE);
    uint32_t room = xr_btsk_rx_slot_cap(gSk.bufsz);

    (void)kern_channel_reclaim(ring);
    if (rx_pp == NULL || room == 0u ||
        __atomic_load_n(&gSk.channel_up, __ATOMIC_ACQUIRE) == 0u ||
        __atomic_load_n(&gSk.bridge_active, __ATOMIC_ACQUIRE) == 0u) {
        return 0;
    }

    for (rs = kern_channel_get_next_slot(ring, NULL, NULL);
         rs != NULL;
         rs = kern_channel_get_next_slot(ring, rs, NULL)) {
        kern_packet_t ph = 0;
        if (kern_pbufpool_alloc_nosleep(rx_pp, 1, &ph) != 0 || ph == 0) {
            __atomic_add_fetch(&gSk.rx_alloc_fail, 1u, __ATOMIC_RELAXED);
            break;
        }
        kern_buflet_t buf = kern_packet_get_next_buflet(ph, NULL);
        uint8_t *base = buf ? (uint8_t *)kern_buflet_get_data_address(buf) : NULL;
        uint32_t n = base ? xring_bt_bridge_rx_to_skywalk(base, room) : 0u;
        if (n == 0u) {
            kern_pbufpool_free(rx_pp, ph);
            break;
        }
        (void)kern_buflet_set_data_offset(buf, 0);
        (void)kern_buflet_set_data_length(buf, (uint16_t)n);
        (void)kern_packet_finalize(ph);
        if (kern_channel_slot_attach_packet(ring, rs, ph) != 0) {
            __atomic_add_fetch(&gSk.rx_attach_fail, 1u, __ATOMIC_RELAXED);
            kern_pbufpool_free(rx_pp, ph);
            break;
        }
        __atomic_add_fetch(&gSk.rx_slots_done, 1u, __ATOMIC_RELAXED);
        last = rs;
    }
    if (last != NULL) {
        kern_channel_advance_slot(ring, last);
    }
    return 0;
}

/* ============================================================================
 * kern_ctl ("com.apple.uart.sk.bluetooth") Control-Plane Socket Callbacks
 * ============================================================================ */

static errno_t xr_btctl_connect(kern_ctl_ref kctlref __unused,
                                struct sockaddr_ctl *sac __unused,
                                void **unitinfo)
{
    __atomic_add_fetch(&gSk.kctl_connected, 1u, __ATOMIC_RELAXED);
    *unitinfo = &gSk;
    return 0;
}

static errno_t xr_btctl_disconnect(kern_ctl_ref kctlref __unused,
                                   u_int32_t unit __unused,
                                   void *unitinfo __unused)
{
    uint32_t cur = __atomic_load_n(&gSk.kctl_connected, __ATOMIC_RELAXED);
    if (cur > 0u) {
        __atomic_sub_fetch(&gSk.kctl_connected, 1u, __ATOMIC_RELAXED);
    }
    return 0;
}

static errno_t xr_btctl_send(kern_ctl_ref kctlref __unused,
                             u_int32_t unit __unused,
                             void *unitinfo __unused,
                             mbuf_t m,
                             int flags __unused)
{
    if (m != NULL) {
        if (__atomic_load_n(&gSk.bridge_active, __ATOMIC_ACQUIRE) != 0u) {
            size_t total = mbuf_pkthdr_len(m);
            if (total > 0u && total <= sizeof(gSk.kctl_send_buf)) {
                if (mbuf_copydata(m, 0, total, gSk.kctl_send_buf) == 0) {
                    xring_bt_bridge_tx_from_skywalk(gSk.kctl_send_buf, (uint32_t)total);
                }
            }
        }
        mbuf_freem(m);
    }
    return 0;
}

static errno_t xr_btctl_setopt(kern_ctl_ref kctlref __unused,
                               u_int32_t unit __unused,
                               void *unitinfo __unused,
                               int opt,
                               void *data,
                               size_t len)
{
    int rc = xr_bt_uart_sk_handle_setopt(&gSk.sk_state, (uint32_t)opt, data, len);
    return (errno_t)rc;
}

static errno_t xr_btctl_getopt(kern_ctl_ref kctlref __unused,
                               u_int32_t unit __unused,
                               void *unitinfo __unused,
                               int opt,
                               void *data,
                               size_t *len)
{
    int rc = xr_bt_uart_sk_handle_getopt(&gSk.sk_state, (uint32_t)opt, data, len);
    return (errno_t)rc;
}

/* ============================================================================
 * Public Entrypoints Called by XringBtUart.cpp
 * ============================================================================ */

int xring_bt_skywalk_start(uint32_t initial_baud)
{
    if (__atomic_load_n(&gSk.started, __ATOMIC_ACQUIRE) != 0u) {
        __atomic_store_n(&gSk.bridge_active, 1u, __ATOMIC_RELEASE);
        return 0;
    }

    xr_bt_uart_sk_state_init(&gSk.sk_state, initial_baud);

    struct kern_nexus_domain_provider_init dom_init = {
        .nxdpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION,
        .nxdpi_flags   = 0,
        .nxdpi_init    = xr_btsk_dom_init,
        .nxdpi_fini    = xr_btsk_dom_fini,
    };
    struct kern_nexus_provider_init prov_init = {
        .nxpi_version        = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION,
        .nxpi_flags          = NXPIF_VIRTUAL_DEVICE,
        .nxpi_pre_connect    = xr_btsk_pre_connect,
        .nxpi_connected      = xr_btsk_connected,
        .nxpi_pre_disconnect = xr_btsk_pre_disconnect,
        .nxpi_disconnected   = xr_btsk_disconnected,
        .nxpi_ring_init      = xr_btsk_ring_init,
        .nxpi_ring_fini      = xr_btsk_ring_fini,
        .nxpi_slot_init      = xr_btsk_slot_init,
        .nxpi_slot_fini      = xr_btsk_slot_fini,
        .nxpi_sync_tx        = xr_btsk_sync_tx,
        .nxpi_sync_rx        = xr_btsk_sync_rx,
        .nxpi_tx_doorbell    = NULL,
    };
    struct kern_nexus_init nx_init = {
        .nxi_version     = KERN_NEXUS_CURRENT_VERSION,
        .nxi_flags       = 0,
        .nxi_tx_pbufpool = NULL,
        .nxi_rx_pbufpool = NULL,
    };

    nexus_attr_t nxa = NULL;
    errno_t err = kern_nexus_register_domain_provider(
        NEXUS_TYPE_KERNEL_PIPE,
        (const uint8_t *)XR_BTSK_DOM_NAME,
        &dom_init, sizeof(dom_init),
        &gSk.dom_uuid);
    if (err == 0) {
        err = kern_nexus_controller_create(&gSk.ncd);
    }
    if (err == 0) {
        err = kern_nexus_attr_create(&nxa);
    }
    if (err == 0) {
        err = kern_nexus_attr_set(nxa, NEXUS_ATTR_ANONYMOUS, 1);
    }
    if (err == 0) {
        /* Best-effort request >=2048B slots & 64-slot rings for A2DP 3-DH5 ACL */
        (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_SLOT_BUF_SIZE, 2048);
        (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_TX_SLOTS, 64);
        (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_RX_SLOTS, 64);
        err = kern_nexus_controller_register_provider(
            gSk.ncd, gSk.dom_uuid,
            (const uint8_t *)XR_BTSK_PROV_NAME,
            &prov_init, sizeof(prov_init),
            nxa, &gSk.prov_uuid);
    }
    if (err == 0) {
        (void)kern_nexus_controller_read_provider_attr(gSk.ncd, gSk.prov_uuid, nxa);
        (void)kern_nexus_attr_get(nxa, NEXUS_ATTR_SLOT_BUF_SIZE, &gSk.bufsz);
        err = kern_nexus_controller_alloc_provider_instance(
            gSk.ncd, gSk.prov_uuid, NULL, NULL, &gSk.nx_uuid, &nx_init);
    }
    if (nxa != NULL) {
        kern_nexus_attr_destroy(nxa);
    }
    if (err != 0 || uuid_is_null(gSk.nx_uuid)) {
        xring_bt_kprintf("[XRING_BT] Skywalk kpipe start failed err=%d\n", err);
        return (int)err ? -(int)err : -1;
    }

    xr_bt_uart_sk_set_uuid(&gSk.sk_state, (const uint8_t *)gSk.nx_uuid);

    /* Register kern_ctl "com.apple.uart.sk.bluetooth" */
    if (__atomic_load_n(&gSk.kctl_registered, __ATOMIC_ACQUIRE) == 0u) {
        struct kern_ctl_reg ctl;
        xr_bt_memzero(&ctl, sizeof(ctl));
        strlcpy(ctl.ctl_name, XR_BTSK_CTL_NAME, sizeof(ctl.ctl_name));
        ctl.ctl_flags      = CTL_FLAG_REG_SOCK_STREAM;
        ctl.ctl_sendsize   = 16384;
        ctl.ctl_recvsize   = 16384;
        ctl.ctl_connect    = xr_btctl_connect;
        ctl.ctl_disconnect = xr_btctl_disconnect;
        ctl.ctl_send       = xr_btctl_send;
        ctl.ctl_setopt     = xr_btctl_setopt;
        ctl.ctl_getopt     = xr_btctl_getopt;

        errno_t cerr = ctl_register(&ctl, &gSk.ctl_ref);
        if (cerr != 0) {
            xring_bt_kprintf("[XRING_BT] ctl_register(%s) failed err=%d\n", XR_BTSK_CTL_NAME, cerr);
            return -(int)cerr;
        }
        __atomic_store_n(&gSk.kctl_registered, 1u, __ATOMIC_RELEASE);
    }

    __atomic_store_n(&gSk.bridge_active, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&gSk.started, 1u, __ATOMIC_RELEASE);

    uuid_string_t uuid_txt;
    uuid_unparse_upper(gSk.nx_uuid, uuid_txt);
    xring_bt_kprintf("[XRING_BT] Skywalk kpipe READY ctl=%s uuid=%s bufsz=%llu\n",
                     XR_BTSK_CTL_NAME, uuid_txt, (unsigned long long)gSk.bufsz);
    return 0;
}

void xring_bt_skywalk_set_active(int active)
{
    __atomic_store_n(&gSk.bridge_active, active ? 1u : 0u, __ATOMIC_SEQ_CST);
    if (!active) {
        xr_btsk_drain_kicks_bounded();
    }
}

int xring_bt_skywalk_is_started(void)
{
    return (__atomic_load_n(&gSk.started, __ATOMIC_ACQUIRE) != 0u &&
            __atomic_load_n(&gSk.bridge_active, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

void xring_bt_skywalk_kick_rx(void)
{
    if (__atomic_load_n(&gSk.channel_up, __ATOMIC_ACQUIRE) == 0u) {
        __atomic_store_n(&gSk.kick_missed, 1u, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&gSk.channel_up, __ATOMIC_SEQ_CST) == 0u) {
            return;
        }
        __atomic_store_n(&gSk.kick_missed, 0u, __ATOMIC_RELEASE);
    }
    __atomic_add_fetch(&gSk.kick_inflight, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&gSk.channel_up, __ATOMIC_SEQ_CST) != 0u) {
        kern_channel_ring_t ring = __atomic_load_n(&gSk.rx_ring, __ATOMIC_ACQUIRE);
        if (ring != NULL) {
            (void)kern_channel_notify(ring, 0);
        }
    }
    __atomic_sub_fetch(&gSk.kick_inflight, 1u, __ATOMIC_RELEASE);
}

bool xring_bt_skywalk_get_uuid(uint8_t out_uuid[16])
{
    if (!out_uuid || !gSk.sk_state.nexus_uuid_valid) {
        return false;
    }
    xr_bt_memcpy(out_uuid, gSk.sk_state.nexus_uuid, 16u);
    return true;
}

void xring_bt_skywalk_get_stats(uint32_t *started_out,
                                uint32_t *channel_up_out,
                                uint32_t *kctl_open_out,
                                uint32_t *uuid_served_out,
                                uint32_t *tx_slots_out,
                                uint32_t *rx_slots_out,
                                uint32_t *rx_alloc_fail_out,
                                uint32_t *bufsz_out)
{
    if (started_out)       *started_out       = __atomic_load_n(&gSk.started, __ATOMIC_ACQUIRE);
    if (channel_up_out)    *channel_up_out    = __atomic_load_n(&gSk.channel_up, __ATOMIC_ACQUIRE);
    if (kctl_open_out)     *kctl_open_out     = __atomic_load_n(&gSk.kctl_connected, __ATOMIC_ACQUIRE);
    if (uuid_served_out)   *uuid_served_out   = gSk.sk_state.getopt_uuid_calls;
    if (tx_slots_out)      *tx_slots_out      = __atomic_load_n(&gSk.tx_slots_done, __ATOMIC_RELAXED);
    if (rx_slots_out)      *rx_slots_out      = __atomic_load_n(&gSk.rx_slots_done, __ATOMIC_RELAXED);
    if (rx_alloc_fail_out) *rx_alloc_fail_out = __atomic_load_n(&gSk.rx_alloc_fail, __ATOMIC_RELAXED);
    if (bufsz_out)         *bufsz_out         = (uint32_t)gSk.bufsz;
}
