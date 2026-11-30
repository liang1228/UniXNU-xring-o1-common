/*
 * Freestanding Pure C11 Core for XRING O1 Mali CSF (Immortalis-G925 MC16):
 *   - CSF v0.3 firmware parser & section policy resolver
 *   - 48-bit AArch64 4K LPAE MMU page-table builder & software walker
 *   - CSF Global Shared Interface header decoder & GLB_REQ/ACK handshake helpers
 *
 * Zero OS dependencies: compiles cleanly for Host TDD, bare-metal ARM64 probes,
 * and XNU arm64e kernel driver integration.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

#ifndef XRING_MALI_CSF_CORE_H
#define XRING_MALI_CSF_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_MALI_PAGE_SIZE        4096U
#define XRING_MALI_PAGE_SHIFT       12U
#define XRING_MALI_FW_MAX_SECTIONS  16U

typedef enum {
    XRING_MALI_OK = 0,
    XRING_MALI_ERR_INVAL = -1,
    XRING_MALI_ERR_BAD_MAGIC = -2,
    XRING_MALI_ERR_BAD_VERSION = -3,
    XRING_MALI_ERR_TRUNCATED = -4,
    XRING_MALI_ERR_UNALIGNED = -5,
    XRING_MALI_ERR_UNSUPPORTED_FLAGS = -6,
    XRING_MALI_ERR_NO_SHARED_IFACE = -7,
    XRING_MALI_ERR_OOM = -8,
    XRING_MALI_ERR_NOT_MAPPED = -9,
    XRING_MALI_ERR_RANGE = -10,
} xring_mali_err_t;

typedef struct {
    uint32_t flags;
    uint32_t va_start;
    uint32_t va_end;
    uint32_t data_start;
    uint32_t data_end;
    uint32_t num_pages;
    uint8_t  memattr_idx;   /* Resolved AArch64 MEMATTR slot (0 or 5 for COHERENCY_NONE) */
    uint8_t  is_read;
    uint8_t  is_write;
    uint8_t  is_exec;
    uint8_t  is_protected;
    uint8_t  is_shared;
    uint8_t  is_zero;
} xring_mali_fw_section_t;

typedef struct {
    uint8_t  ver_major;
    uint8_t  ver_minor;
    uint32_t version_hash;
    uint32_t header_end;
    uint32_t section_count;
    uint32_t mapped_pages_non_prot;
    int32_t  shared_section_idx;
    uint32_t build_info_offset;
    uint32_t build_info_size;
    xring_mali_fw_section_t sections[XRING_MALI_FW_MAX_SECTIONS];
} xring_mali_fw_info_t;

/* Parse and validate a Mali CSF v0.3 firmware blob (coherency_none=1 on XRING O1). */
xring_mali_err_t xring_mali_fw_parse(
    const uint8_t *fw_bytes,
    size_t fw_size,
    int coherency_none,
    xring_mali_fw_info_t *out_info);

/* ---- 48-bit AArch64 4K LPAE MMU Table Builder ---- */
/* Optional dynamic 4 KiB page-table allocator callbacks (used for large user VA spaces). */
typedef struct {
    xring_mali_err_t (*alloc_page)(void *cookie, uint64_t *pa_out, uint8_t **cpu_out);
    uint8_t *(*pa_to_cpu)(void *cookie, uint64_t pa);
    void (*flush_page)(void *cookie, uint8_t *cpu); /* optional: cache clean on modified 4 KiB table */
} xring_mali_lpae_ops_t;

typedef struct {
    uint8_t *pool_cpu_base;   /* Contiguous mode: 4 KiB-aligned CPU pointer to page-table pool */
    uint64_t pool_phys_base;  /* Contiguous mode: 4 KiB-aligned GPU PA matching pool_cpu_base */
    uint8_t *pgd_cpu;         /* Root L0 PGD CPU pointer (valid in both contiguous & dynamic modes) */
    uint64_t pgd_pa;          /* Root L0 PGD GPU PA (40-bit, 4 KiB aligned) */
    uint32_t max_tables;      /* Total 4 KiB tables allowed */
    uint32_t used_tables;     /* Allocated count (table 0 = L0 PGD) */
    const xring_mali_lpae_ops_t *ops; /* NULL for contiguous pool mode */
    void *ops_cookie;
} xring_mali_lpae_ctx_t;

typedef struct {
    uint8_t read;
    uint8_t write;
    uint8_t exec;
    uint8_t memattr_idx;      /* 0..7 */
    uint8_t share_inner;      /* 1 => AArch64 LPAE SH=3 (Inner Shareable: GPU LSC<->L2<->Tiler coherent) */
} xring_mali_map_attr_t;

xring_mali_err_t xring_mali_lpae_init(
    xring_mali_lpae_ctx_t *ctx,
    uint8_t *pool_cpu_base,
    uint64_t pool_phys_base,
    uint32_t max_tables);

xring_mali_err_t xring_mali_lpae_init_dynamic(
    xring_mali_lpae_ctx_t *ctx,
    const xring_mali_lpae_ops_t *ops,
    void *ops_cookie,
    uint32_t max_tables);

uint64_t xring_mali_lpae_pgd_pa(const xring_mali_lpae_ctx_t *ctx);

/* Map a single 4 KiB page (va < 2^48, pa < 2^40, both 4 KiB aligned). */
xring_mali_err_t xring_mali_lpae_map_page(
    xring_mali_lpae_ctx_t *ctx,
    uint64_t va,
    uint64_t pa,
    xring_mali_map_attr_t attr);

/* Unmap a single 4 KiB page (clears L3 leaf PTE to 0). */
xring_mali_err_t xring_mali_lpae_unmap_page(
    xring_mali_lpae_ctx_t *ctx,
    uint64_t va);

/* Software walker for unit tests & self-verification. */
xring_mali_err_t xring_mali_lpae_translate(
    const xring_mali_lpae_ctx_t *ctx,
    uint64_t va,
    uint64_t *pa_out,
    uint64_t *pte_out);

/* ---- CSF Shared Global Interface Helpers ---- */
typedef struct {
    uint32_t version;
    uint8_t  ver_major;      /* GLB_VERSION[31:24] */
    uint8_t  ver_minor;      /* GLB_VERSION[23:16] */
    uint16_t ver_patch;      /* GLB_VERSION[15:0]  */
    uint32_t features;
    uint32_t input_va;
    uint32_t output_va;
    uint32_t input_offset;   /* Offset inside shared section */
    uint32_t output_offset;  /* Offset inside shared section */
    uint32_t group_num;
    uint32_t group_stride;
    uint32_t prfcnt_size;
    uint32_t instr_features;
} xring_mali_glb_info_t;

xring_mali_err_t xring_mali_glb_parse_header(
    const uint8_t *shared_mem,
    uint32_t shared_va_start,
    uint32_t shared_size,
    xring_mali_glb_info_t *out_glb);

/* Compute next GLB_REQ toggling bitmask relative to current GLB_ACK while preserving other bits. */
uint32_t xring_mali_glb_toggle_req(uint32_t cur_req, uint32_t cur_ack, uint32_t mask);

/* Return 1 if every bit in mask matches between GLB_REQ and GLB_ACK, else 0. */
int xring_mali_glb_is_acked(uint32_t req, uint32_t ack, uint32_t mask);

/* ---- CSG & CS Shared Interface Capability Parsers ---- */
typedef struct {
    uint32_t features;
    uint32_t input_va;
    uint32_t output_va;
    uint32_t input_offset;
    uint32_t output_offset;
    uint32_t suspend_size;
    uint32_t protm_suspend_size;
    uint32_t stream_num;
    uint32_t stream_stride;
    uint32_t group_ctrl_offset;
} xring_mali_csg_info_t;

typedef struct {
    uint32_t features;
    uint32_t input_va;
    uint32_t output_va;
    uint32_t input_offset;
    uint32_t output_offset;
} xring_mali_cs_info_t;

xring_mali_err_t xring_mali_csg_parse_info(
    const uint8_t *shared_mem,
    uint32_t shared_va_start,
    uint32_t shared_size,
    const xring_mali_glb_info_t *glb,
    uint32_t csg_idx,
    xring_mali_csg_info_t *out_csg);

xring_mali_err_t xring_mali_cs_parse_info(
    const uint8_t *shared_mem,
    uint32_t shared_va_start,
    uint32_t shared_size,
    const xring_mali_csg_info_t *csg,
    uint32_t cs_idx,
    xring_mali_cs_info_t *out_cs);

/* ---- Mali Arch v13 64-bit CSF Instruction Encoders (Mesa v13.xml) ---- */
#define XRING_MALI_SUBMIT_PKT_QWORDS 16U
#define XRING_MALI_SUBMIT_PKT_BYTES  (XRING_MALI_SUBMIT_PKT_QWORDS * 8U)

uint64_t xring_mali_cs_nop(void);
uint64_t xring_mali_cs_move48(uint8_t dst_reg, uint64_t imm48);
uint64_t xring_mali_cs_move32(uint8_t dst_reg, uint32_t imm32);
uint64_t xring_mali_cs_store_multiple(uint8_t base_reg, uint8_t addr_reg, uint16_t mask, int16_t offset);
uint64_t xring_mali_cs_wait(uint16_t wait_mask);
uint64_t xring_mali_cs_call(uint8_t addr_reg, uint8_t len_reg);
uint64_t xring_mali_cs_flush_cache2(
    uint8_t l2_mode, uint8_t lsc_mode, uint8_t other_mode,
    uint16_t wait_mask, uint8_t flush_id_reg, uint8_t signal_slot);
uint64_t xring_mali_cs_sync_set32(
    uint8_t data_reg, uint8_t addr_reg, uint8_t scope, uint16_t wait_mask, uint8_t signal_slot);
uint64_t xring_mali_cs_sync_add32(
    uint8_t data_reg, uint8_t addr_reg, uint8_t scope, uint16_t wait_mask, uint8_t signal_slot);
uint64_t xring_mali_cs_sync_set64(
    uint8_t data_reg, uint8_t addr_reg, uint8_t scope, uint16_t wait_mask, uint8_t signal_slot);
uint64_t xring_mali_cs_sync_add64(
    uint8_t data_reg, uint8_t addr_reg, uint8_t scope, uint16_t wait_mask, uint8_t signal_slot);

/*
 * Encode a 16-qword (128 B) PanVK-compatible ring-buffer submission packet using ONLY the
 * top 4 kernel-reserved CS registers [cs_reg_count - 4 .. cs_reg_count - 1].
 * If stream_size == 0, omits CALL and still executes cache flush + 64-bit fence signal.
 */
xring_mali_err_t xring_mali_cs_encode_submit_packet(
    uint64_t out_pkt[XRING_MALI_SUBMIT_PKT_QWORDS],
    uint32_t cs_reg_count,
    uint64_t stream_addr,
    uint32_t stream_size,
    uint32_t latest_flush,
    uint64_t fence_gpu_va,
    uint64_t next_fence);

/* Encode next tiler heap chunk pointer word (avalon_r49p1 encode_chunk_ptr). Returns 0 if next_va == 0. */
uint64_t xring_mali_tiler_encode_chunk_ptr(uint64_t next_chunk_va, uint32_t chunk_size);

/* ---- Krake v13 & XRING O1 Platform Helpers (Pure C11, Host-TDD Verified) ---- */
/* Compute XRING O1 GPU_XCTRL + 0x8C SRAM memory repair bitmask from shader_ready/present popcount. */
uint32_t xring_mali_calc_memrepair_mask(uint64_t shader_mask);

/* RMW helper for Arch >= 12.0.1 AMBA_ENABLE (+0x304): updates [4:0] while preserving [31:5]. */
uint32_t xring_mali_amba_enable_rmw(uint32_t cur_val, uint32_t coherency_protocol);

/* Pack CSG_EP_REQ_LO: [7:0]=compute, [15:8]=fragment, [19:16]=tiler, [31:28]=priority (0..15). */
uint32_t xring_mali_csg_ep_req_lo(uint8_t compute_max, uint8_t fragment_max, uint8_t tiler_max, uint8_t priority);

/* Extract Mali CSF MMU page-fault bits [15:0] from MMU_IRQ_RAWSTAT, ignoring [31:16] REQ_COMPLETE (PRJ-066). */
uint32_t xring_mali_mmu_irq_page_faults(uint32_t rawstat);

#ifdef __cplusplus
}
#endif

#endif /* XRING_MALI_CSF_CORE_H */
