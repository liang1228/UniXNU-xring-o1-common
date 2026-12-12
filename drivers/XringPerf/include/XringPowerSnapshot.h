/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringPowerSnapshot.h — Freestanding C11 Bounded Read-Only Power Snapshot Formatter
 * (ZERO libc / snprintf required; kern.unixnu_cpufreq-compatible key=value text format).
 *
 * Verified against:
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/04-power-management-audit.md (§3.1, §5.1 P0-5)
 *   - UniXNU-sheng CpuFreqSnapshot.h & CpuFreqProbe.cpp (L870-905, kern.unixnu_cpufreq contract)
 *   - source/UniXNU-xring-o1-common/drivers/XringCpuProfile/XringCpuProfileCore.h (5 CPU/L3 domains)
 *
 * Combines:
 *   - 5-domain CPU/L3 BL31 frequency/voltage + 4-cluster (+ L3) Mode-2 vote readback
 *   - 10-core per-CPU busy telemetry (cpu 0..9)
 *   - Mali G925 GPU frequency/vote/busy
 *   - LPDDR5T current Mbps (LPIS 0xE1508794) + MIN/MAX votes + residual floor flag
 *   - 22-channel Tsensor domain max/min + global 0xEB00A200 cross-check mismatch flag
 *   - Dual-cell bq27z561 / SC6601A battery SOC, temp (0.01 C), current, voltage
 *   - Fused thermal pressure level (0..4), IOPM warning (0/100/110), and DVFS thermal cap %
 */
#ifndef XRING_POWER_SNAPSHOT_H
#define XRING_POWER_SNAPSHOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringThermalLevelCore.h"
#include "XringTsensCore.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_POWER_SNAPSHOT_VERSION      1u
#define XRING_POWER_SNAPSHOT_TEXT_CAP     2048u
#define XRING_POWER_CPU_DOMAINS           5u  /* d0=A520, d1=A725L, d2=A725H, d3=X925, d4=L3 */
#define XRING_POWER_CPU_CORES             10u

typedef struct {
    bool     valid;
    uint32_t state_mhz;      /* BL31 0xC3002400 frequency */
    uint16_t logic_mv;       /* BL31 0xC3002400 logic voltage */
    uint16_t mem_mv;         /* BL31 0xC3002400 mem voltage */
    uint32_t vote_dmd_mhz;   /* xctrlcpu CH0 DMD readback */
    uint32_t vote_max_mhz;   /* xctrlcpu CH2 MAX readback */
    uint32_t arb_dmd_mhz;    /* hardware-arbitrated DMD */
    uint32_t arb_max_mhz;    /* hardware-arbitrated MAX */
    uint32_t busy_pm;        /* busiest core in cluster (0..1000) */
    uint32_t min_mhz;        /* OPP floor */
    uint32_t max_mhz;        /* OPP non-turbo ceiling */
    bool     turbo_active;   /* true only on d3 (X925) at 3590 MHz */
    bool     residual_floor; /* non-kernel channel floor detected */
} xring_power_domain_snap_t;

typedef struct {
    bool     valid;
    uint32_t state_mhz;
    uint32_t vote_dmd_mhz;
    uint32_t arb_dmd_mhz;
    uint32_t busy_pm;
    uint32_t cap_mhz;
} xring_power_gpu_snap_t;

typedef struct {
    bool     valid;
    uint32_t cur_mbps;       /* LPIS_ACTRL 0xE1508794 & 0x7FFF */
    uint32_t vote_min_mbps;  /* xctrlddr CH1 MIN */
    uint32_t vote_max_mbps;  /* xctrlddr CH1 MAX */
    uint32_t arb_min_mbps;   /* hardware-arbitrated MIN */
    uint32_t arb_max_mbps;   /* hardware-arbitrated MAX */
    bool     residual_floor; /* non-CH1 residual floor detected */
} xring_power_ddr_snap_t;

typedef struct {
    uint32_t valid_mask;
    int32_t  soc_max_c;
    int32_t  soc_min_c;
    int32_t  cpu_max_c;
    int32_t  gpu_max_c;
    int32_t  media_max_c;
    int32_t  npu_max_c;
    int32_t  peri_c;
    bool     mmsg_mismatch;
} xring_power_tsens_snap_t;

typedef struct {
    bool     valid;
    uint32_t soc_pct;
    int32_t  temp_centi_c;   /* 0.01 degC, e.g. 2590 = 25.90 C */
    int32_t  current_ma;     /* >0 charging, <0 discharging */
    uint32_t voltage_mv;
    bool     external_connected;
    bool     is_charging;
} xring_power_batt_snap_t;

typedef struct {
    uint32_t version;
    uint64_t sequence;
    uint64_t sample_ns;
    uint64_t age_ns;
    uint64_t interval_ns;
    uint32_t mode;
    bool     busy_valid;
    bool     touch_boost;
    bool     frame_floor;
    bool     turbo_enabled;
    bool     qemu_synthetic;

    xring_power_domain_snap_t domains[XRING_POWER_CPU_DOMAINS];
    uint32_t                  cpu_busy_pm[XRING_POWER_CPU_CORES];
    xring_power_gpu_snap_t    gpu;
    xring_power_ddr_snap_t    ddr;
    xring_power_tsens_snap_t  tsens;
    xring_power_batt_snap_t   batt;

    uint32_t thermal_level;   /* 0..4 */
    uint32_t iopm_warning;    /* 0 / 100 / 110 */
    uint32_t thermal_cap_pct; /* 50..100 */
} xring_power_snapshot_t;

/* Tiny freestanding bounded text builder (ZERO libc calls). */
typedef struct {
    char  *buf;
    size_t cap;
    size_t pos;
    bool   truncated;
} xring_fmt_buf_t;

static inline void xring_fmt_init(xring_fmt_buf_t *fb, char *buf, size_t cap)
{
    fb->buf = buf;
    fb->cap = cap;
    fb->pos = 0u;
    fb->truncated = false;
    if (buf != NULL && cap > 0u) {
        buf[0] = '\0';
    }
}

static inline void xring_fmt_putc(xring_fmt_buf_t *fb, char ch)
{
    if (fb->buf == NULL || fb->cap == 0u) {
        fb->truncated = true;
        return;
    }
    if (fb->pos + 1u < fb->cap) {
        fb->buf[fb->pos++] = ch;
        fb->buf[fb->pos] = '\0';
    } else {
        fb->truncated = true;
    }
}

static inline void xring_fmt_puts(xring_fmt_buf_t *fb, const char *s)
{
    if (s == NULL) {
        return;
    }
    while (*s != '\0') {
        xring_fmt_putc(fb, *s++);
    }
}

static inline void xring_fmt_u64(xring_fmt_buf_t *fb, uint64_t val)
{
    char tmp[24];
    uint32_t n = 0u;
    if (val == 0ULL) {
        xring_fmt_putc(fb, '0');
        return;
    }
    while (val > 0ULL && n < 24u) {
        tmp[n++] = (char)('0' + (val % 10ULL));
        val /= 10ULL;
    }
    while (n > 0u) {
        xring_fmt_putc(fb, tmp[--n]);
    }
}

static inline void xring_fmt_u32(xring_fmt_buf_t *fb, uint32_t val)
{
    xring_fmt_u64(fb, (uint64_t)val);
}

static inline void xring_fmt_i32(xring_fmt_buf_t *fb, int32_t val)
{
    if (val < 0) {
        xring_fmt_putc(fb, '-');
        uint32_t mag = 0u - (uint32_t)val; /* UB-free even for INT32_MIN */
        xring_fmt_u32(fb, mag);
    } else {
        xring_fmt_u32(fb, (uint32_t)val);
    }
}

static inline void xring_fmt_hex32(xring_fmt_buf_t *fb, uint32_t val)
{
    static const char k_hex[16] = {
        '0', '1', '2', '3', '4', '5', '6', '7',
        '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'
    };
    char tmp[8];
    uint32_t n = 0u;
    if (val == 0u) {
        xring_fmt_putc(fb, '0');
        return;
    }
    while (val > 0u && n < 8u) {
        tmp[n++] = k_hex[val & 0xFu];
        val >>= 4;
    }
    while (n > 0u) {
        xring_fmt_putc(fb, tmp[--n]);
    }
}

static inline void xring_fmt_temp_c(xring_fmt_buf_t *fb, int32_t temp_c)
{
    if (temp_c == XRING_TSENS_TEMP_INVALID) {
        xring_fmt_putc(fb, '-');
    } else {
        xring_fmt_i32(fb, temp_c);
    }
}

static inline void xring_fmt_centi_c(xring_fmt_buf_t *fb, int32_t centi_c)
{
    if (centi_c == XRING_THERMAL_NONE) {
        xring_fmt_putc(fb, '-');
        return;
    }
    uint32_t mag = 0u;
    if (centi_c < 0) {
        xring_fmt_putc(fb, '-');
        mag = 0u - (uint32_t)centi_c;
    } else {
        mag = (uint32_t)centi_c;
    }
    uint32_t whole = mag / 100u;
    uint32_t frac = mag % 100u;
    xring_fmt_u32(fb, whole);
    xring_fmt_putc(fb, '.');
    xring_fmt_putc(fb, (char)('0' + (frac / 10u)));
    xring_fmt_putc(fb, (char)('0' + (frac % 10u)));
}

static inline void xring_power_snapshot_reset(xring_power_snapshot_t *snap)
{
    if (snap == NULL) {
        return;
    }
    snap->version = XRING_POWER_SNAPSHOT_VERSION;
    snap->sequence = 0ULL;
    snap->sample_ns = 0ULL;
    snap->age_ns = 0ULL;
    snap->interval_ns = 0ULL;
    snap->mode = 0u;
    snap->busy_valid = false;
    snap->touch_boost = false;
    snap->frame_floor = false;
    snap->turbo_enabled = false;
    snap->qemu_synthetic = false;

    for (uint32_t d = 0u; d < XRING_POWER_CPU_DOMAINS; ++d) {
        snap->domains[d].valid = false;
        snap->domains[d].state_mhz = 0u;
        snap->domains[d].logic_mv = 0u;
        snap->domains[d].mem_mv = 0u;
        snap->domains[d].vote_dmd_mhz = 0u;
        snap->domains[d].vote_max_mhz = 0u;
        snap->domains[d].arb_dmd_mhz = 0u;
        snap->domains[d].arb_max_mhz = 0u;
        snap->domains[d].busy_pm = 0u;
        snap->domains[d].min_mhz = 0u;
        snap->domains[d].max_mhz = 0u;
        snap->domains[d].turbo_active = false;
        snap->domains[d].residual_floor = false;
    }
    for (uint32_t c = 0u; c < XRING_POWER_CPU_CORES; ++c) {
        snap->cpu_busy_pm[c] = 0u;
    }

    snap->gpu.valid = false;
    snap->gpu.state_mhz = 0u;
    snap->gpu.vote_dmd_mhz = 0u;
    snap->gpu.arb_dmd_mhz = 0u;
    snap->gpu.busy_pm = 0u;
    snap->gpu.cap_mhz = 0u;

    snap->ddr.valid = false;
    snap->ddr.cur_mbps = 0u;
    snap->ddr.vote_min_mbps = 0u;
    snap->ddr.vote_max_mbps = 0u;
    snap->ddr.arb_min_mbps = 0u;
    snap->ddr.arb_max_mbps = 0u;
    snap->ddr.residual_floor = false;

    snap->tsens.valid_mask = 0u;
    snap->tsens.soc_max_c = XRING_TSENS_TEMP_INVALID;
    snap->tsens.soc_min_c = XRING_TSENS_TEMP_INVALID;
    snap->tsens.cpu_max_c = XRING_TSENS_TEMP_INVALID;
    snap->tsens.gpu_max_c = XRING_TSENS_TEMP_INVALID;
    snap->tsens.media_max_c = XRING_TSENS_TEMP_INVALID;
    snap->tsens.npu_max_c = XRING_TSENS_TEMP_INVALID;
    snap->tsens.peri_c = XRING_TSENS_TEMP_INVALID;
    snap->tsens.mmsg_mismatch = false;

    snap->batt.valid = false;
    snap->batt.soc_pct = 0u;
    snap->batt.temp_centi_c = XRING_THERMAL_NONE;
    snap->batt.current_ma = 0;
    snap->batt.voltage_mv = 0u;
    snap->batt.external_connected = false;
    snap->batt.is_charging = false;

    snap->thermal_level = XRING_THERMAL_LEVEL_NOMINAL;
    snap->iopm_warning = XRING_IOPM_THERMAL_NORMAL;
    snap->thermal_cap_pct = 100u;
}

static inline void xring_power_snapshot_make_qemu_synthetic(xring_power_snapshot_t *snap)
{
    if (snap == NULL) {
        return;
    }
    xring_power_snapshot_reset(snap);
    snap->sequence = 1ULL;
    snap->qemu_synthetic = true;
    static const uint32_t k_min_mhz[5] = { 334u, 418u, 691u, 1891u, 239u };
    static const uint32_t k_max_mhz[5] = { 1795u, 1891u, 3043u, 3398u, 1594u };
    for (uint32_t d = 0u; d < XRING_POWER_CPU_DOMAINS; ++d) {
        snap->domains[d].valid = true;
        snap->domains[d].state_mhz = k_min_mhz[d];
        snap->domains[d].logic_mv = 550u;
        snap->domains[d].mem_mv = 650u;
        snap->domains[d].vote_dmd_mhz = k_min_mhz[d];
        snap->domains[d].arb_dmd_mhz = k_min_mhz[d];
        snap->domains[d].min_mhz = k_min_mhz[d];
        snap->domains[d].max_mhz = k_max_mhz[d];
    }
    snap->gpu.valid = true;
    snap->gpu.state_mhz = 209u;
    snap->gpu.vote_dmd_mhz = 209u;
    snap->gpu.arb_dmd_mhz = 209u;
    snap->gpu.cap_mhz = 1200u;

    snap->ddr.valid = true;
    snap->ddr.cur_mbps = 836u;
    snap->ddr.vote_min_mbps = 836u;
    snap->ddr.vote_max_mbps = 9600u;
    snap->ddr.arb_min_mbps = 836u;
    snap->ddr.arb_max_mbps = 9600u;

    snap->tsens.valid_mask = XRING_TSENS_MASK_ALL;
    snap->tsens.soc_max_c = 30;
    snap->tsens.soc_min_c = 25;
    snap->tsens.cpu_max_c = 30;
    snap->tsens.gpu_max_c = 27;
    snap->tsens.media_max_c = 26;
    snap->tsens.npu_max_c = 25;
    snap->tsens.peri_c = 25;

    snap->batt.valid = true;
    snap->batt.soc_pct = 100u;
    snap->batt.temp_centi_c = 2500;
    snap->batt.current_ma = 0;
    snap->batt.voltage_mv = 4300u;
    snap->batt.external_connected = true;
    snap->batt.is_charging = false;
}

/*
 * Format a kern.unixnu_cpufreq-compatible read-only text snapshot into out[0..capacity-1].
 * Always NUL-terminates whenever capacity > 0.
 * Returns total bytes written including NUL (matches sheng_cpufreq_snapshot_text CTLTYPE_STRING ABI),
 * or 0 if out == NULL || capacity == 0 || snap == NULL.
 */
static inline size_t xring_power_snapshot_format(
    const xring_power_snapshot_t *snap,
    char *out,
    size_t capacity)
{
    if (snap == NULL || out == NULL || capacity == 0u) {
        return 0u;
    }

    xring_fmt_buf_t fb;
    xring_fmt_init(&fb, out, capacity);

    /* Header line (aligned with UniXNU-sheng kern.unixnu_cpufreq) */
    xring_fmt_puts(&fb, "version="); xring_fmt_u32(&fb, snap->version ? snap->version : XRING_POWER_SNAPSHOT_VERSION);
    xring_fmt_puts(&fb, " available="); xring_fmt_u32(&fb, snap->sequence != 0ULL ? 1u : 0u);
    xring_fmt_puts(&fb, " sequence="); xring_fmt_u64(&fb, snap->sequence);
    xring_fmt_puts(&fb, " sample_ns="); xring_fmt_u64(&fb, snap->sample_ns);
    xring_fmt_puts(&fb, " age_ns="); xring_fmt_u64(&fb, snap->age_ns);
    xring_fmt_puts(&fb, " interval_ns="); xring_fmt_u64(&fb, snap->interval_ns);
    xring_fmt_puts(&fb, " mode="); xring_fmt_u32(&fb, snap->mode);
    xring_fmt_puts(&fb, " busy_valid="); xring_fmt_u32(&fb, snap->busy_valid ? 1u : 0u);
    xring_fmt_puts(&fb, " touch_boost="); xring_fmt_u32(&fb, snap->touch_boost ? 1u : 0u);
    xring_fmt_puts(&fb, " frame_floor="); xring_fmt_u32(&fb, snap->frame_floor ? 1u : 0u);
    xring_fmt_puts(&fb, " turbo_enabled="); xring_fmt_u32(&fb, snap->turbo_enabled ? 1u : 0u);
    xring_fmt_puts(&fb, " qemu="); xring_fmt_u32(&fb, snap->qemu_synthetic ? 1u : 0u);
    xring_fmt_putc(&fb, '\n');

    /* 4 CPU clusters + L3 */
    static const char *const k_dom_tag[XRING_POWER_CPU_DOMAINS]   = { "d0", "d1", "d2", "d3", "l3" };
    static const char *const k_dom_cpus[XRING_POWER_CPU_DOMAINS]  = { "0-1", "2-3", "4-7", "8-9", "0-9" };
    static const char *const k_dom_cores[XRING_POWER_CPU_DOMAINS] = { "A520", "A725L", "A725H", "X925", "DSU_L3" };

    for (uint32_t d = 0u; d < XRING_POWER_CPU_DOMAINS; ++d) {
        const xring_power_domain_snap_t *v = &snap->domains[d];
        xring_fmt_puts(&fb, k_dom_tag[d]);
        xring_fmt_puts(&fb, " cpus="); xring_fmt_puts(&fb, k_dom_cpus[d]);
        xring_fmt_puts(&fb, " cores="); xring_fmt_puts(&fb, k_dom_cores[d]);
        xring_fmt_puts(&fb, " valid="); xring_fmt_u32(&fb, v->valid ? 1u : 0u);
        xring_fmt_puts(&fb, " state_mhz="); xring_fmt_u32(&fb, v->state_mhz);
        xring_fmt_puts(&fb, " logic_mv="); xring_fmt_u32(&fb, v->logic_mv);
        xring_fmt_puts(&fb, " mem_mv="); xring_fmt_u32(&fb, v->mem_mv);
        xring_fmt_puts(&fb, " vote_dmd="); xring_fmt_u32(&fb, v->vote_dmd_mhz);
        xring_fmt_puts(&fb, " arb_dmd="); xring_fmt_u32(&fb, v->arb_dmd_mhz);
        xring_fmt_puts(&fb, " arb_max="); xring_fmt_u32(&fb, v->arb_max_mhz);
        xring_fmt_puts(&fb, " busy_pm="); xring_fmt_u32(&fb, v->busy_pm);
        xring_fmt_puts(&fb, " min_mhz="); xring_fmt_u32(&fb, v->min_mhz);
        xring_fmt_puts(&fb, " max_mhz="); xring_fmt_u32(&fb, v->max_mhz);
        if (d == 3u) {
            xring_fmt_puts(&fb, " turbo_active="); xring_fmt_u32(&fb, v->turbo_active ? 1u : 0u);
        }
        xring_fmt_puts(&fb, " res_floor="); xring_fmt_u32(&fb, v->residual_floor ? 1u : 0u);
        xring_fmt_putc(&fb, '\n');
    }

    /* GPU */
    xring_fmt_puts(&fb, "gpu valid="); xring_fmt_u32(&fb, snap->gpu.valid ? 1u : 0u);
    xring_fmt_puts(&fb, " state_mhz="); xring_fmt_u32(&fb, snap->gpu.state_mhz);
    xring_fmt_puts(&fb, " vote_dmd="); xring_fmt_u32(&fb, snap->gpu.vote_dmd_mhz);
    xring_fmt_puts(&fb, " arb_dmd="); xring_fmt_u32(&fb, snap->gpu.arb_dmd_mhz);
    xring_fmt_puts(&fb, " busy_pm="); xring_fmt_u32(&fb, snap->gpu.busy_pm);
    xring_fmt_puts(&fb, " cap_mhz="); xring_fmt_u32(&fb, snap->gpu.cap_mhz);
    xring_fmt_putc(&fb, '\n');

    /* DDR */
    xring_fmt_puts(&fb, "ddr valid="); xring_fmt_u32(&fb, snap->ddr.valid ? 1u : 0u);
    xring_fmt_puts(&fb, " cur_mbps="); xring_fmt_u32(&fb, snap->ddr.cur_mbps);
    xring_fmt_puts(&fb, " vote_min="); xring_fmt_u32(&fb, snap->ddr.vote_min_mbps);
    xring_fmt_puts(&fb, " vote_max="); xring_fmt_u32(&fb, snap->ddr.vote_max_mbps);
    xring_fmt_puts(&fb, " arb_min="); xring_fmt_u32(&fb, snap->ddr.arb_min_mbps);
    xring_fmt_puts(&fb, " arb_max="); xring_fmt_u32(&fb, snap->ddr.arb_max_mbps);
    xring_fmt_puts(&fb, " res_floor="); xring_fmt_u32(&fb, snap->ddr.residual_floor ? 1u : 0u);
    xring_fmt_putc(&fb, '\n');

    /* Tsensor 22-ch domains */
    xring_fmt_puts(&fb, "tsens mask=0x"); xring_fmt_hex32(&fb, snap->tsens.valid_mask);
    xring_fmt_puts(&fb, " soc="); xring_fmt_temp_c(&fb, snap->tsens.soc_max_c);
    xring_fmt_putc(&fb, '/'); xring_fmt_temp_c(&fb, snap->tsens.soc_min_c);
    xring_fmt_puts(&fb, " cpu="); xring_fmt_temp_c(&fb, snap->tsens.cpu_max_c);
    xring_fmt_puts(&fb, " gpu="); xring_fmt_temp_c(&fb, snap->tsens.gpu_max_c);
    xring_fmt_puts(&fb, " media="); xring_fmt_temp_c(&fb, snap->tsens.media_max_c);
    xring_fmt_puts(&fb, " npu="); xring_fmt_temp_c(&fb, snap->tsens.npu_max_c);
    xring_fmt_puts(&fb, " peri="); xring_fmt_temp_c(&fb, snap->tsens.peri_c);
    xring_fmt_puts(&fb, " mmsg_err="); xring_fmt_u32(&fb, snap->tsens.mmsg_mismatch ? 1u : 0u);
    xring_fmt_putc(&fb, '\n');

    /* Battery */
    xring_fmt_puts(&fb, "batt valid="); xring_fmt_u32(&fb, snap->batt.valid ? 1u : 0u);
    xring_fmt_puts(&fb, " soc="); xring_fmt_u32(&fb, snap->batt.soc_pct);
    xring_fmt_puts(&fb, " temp_c=");
    if (snap->batt.valid) {
        xring_fmt_centi_c(&fb, snap->batt.temp_centi_c);
    } else {
        xring_fmt_putc(&fb, '-');
    }
    xring_fmt_puts(&fb, " curr_ma="); xring_fmt_i32(&fb, snap->batt.current_ma);
    xring_fmt_puts(&fb, " volt_mv="); xring_fmt_u32(&fb, snap->batt.voltage_mv);
    xring_fmt_puts(&fb, " ext="); xring_fmt_u32(&fb, snap->batt.external_connected ? 1u : 0u);
    xring_fmt_puts(&fb, " chg="); xring_fmt_u32(&fb, snap->batt.is_charging ? 1u : 0u);
    xring_fmt_putc(&fb, '\n');

    /* Thermal level */
    xring_fmt_puts(&fb, "thermal level="); xring_fmt_u32(&fb, snap->thermal_level);
    xring_fmt_puts(&fb, " name="); xring_fmt_puts(&fb, xring_thermal_level_name(snap->thermal_level));
    xring_fmt_puts(&fb, " iopm="); xring_fmt_u32(&fb, snap->iopm_warning);
    xring_fmt_puts(&fb, " cap_pct="); xring_fmt_u32(&fb, snap->thermal_cap_pct);
    xring_fmt_putc(&fb, '\n');

    /* 10-core per-CPU busy share */
    xring_fmt_puts(&fb, "cpu_busy_pm=");
    for (uint32_t c = 0u; c < XRING_POWER_CPU_CORES; ++c) {
        if (c > 0u) xring_fmt_putc(&fb, ',');
        xring_fmt_u32(&fb, snap->cpu_busy_pm[c]);
    }
    xring_fmt_putc(&fb, '\n');

    return fb.pos + 1u; /* Includes NUL terminator; guaranteed <= capacity */
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_POWER_SNAPSHOT_H */
