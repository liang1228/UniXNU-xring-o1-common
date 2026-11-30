/*
 * Host TDD Unit Tests for XringMaliCsfCore (Firmware Parser, 48-bit LPAE MMU, GLB Handshake).
 * Compiles with -Wall -Wextra -Werror -fsanitize=address,undefined.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../XringMaliCsfCore.h"
#include "../XringMaliCsfRegs.h"
#include "../XringMaliCsfABI.h"
#include "../XringMaliCsfKmdCore.h"

static void put_le32(uint8_t *buf, size_t off, uint32_t v) {
    buf[off + 0] = (uint8_t)(v & 0xFFU);
    buf[off + 1] = (uint8_t)((v >> 8) & 0xFFU);
    buf[off + 2] = (uint8_t)((v >> 16) & 0xFFU);
    buf[off + 3] = (uint8_t)((v >> 24) & 0xFFU);
}

static size_t build_synthetic_fw(uint8_t *buf, size_t cap) {
    memset(buf, 0, cap);
    /* Header (20 bytes) + 3 interface entries (32 bytes each) = 116 bytes */
    put_le32(buf, 0x00, MALI_CSF_FW_MAGIC);
    buf[0x04] = MALI_CSF_FW_VER_MINOR;
    buf[0x05] = MALI_CSF_FW_VER_MAJOR;
    put_le32(buf, 0x08, 0x030A0000U);
    put_le32(buf, 0x0C, 0x00000000U);
    put_le32(buf, 0x10, 20U + 32U * 3U);

    /* Entry 0: Code section RX CACHED (va 0x00800000..0x00802000, 2 pages) */
    size_t e0 = 20U;
    put_le32(buf, e0 + 0,  MALI_CSF_ENTRY_INTERFACE | (32U << 8));
    put_le32(buf, e0 + 4,  MALI_CSF_FLAG_READ | MALI_CSF_FLAG_EXECUTE | MALI_CSF_FLAG_CACHE_CACHED);
    put_le32(buf, e0 + 8,  0x00800000U);
    put_le32(buf, e0 + 12, 0x00802000U);
    put_le32(buf, e0 + 16, 0x200U);
    put_le32(buf, e0 + 20, 0x300U);

    /* Entry 1: Protected section (should be skipped in non-protected count) */
    size_t e1 = e0 + 32U;
    put_le32(buf, e1 + 0,  MALI_CSF_ENTRY_INTERFACE | (32U << 8));
    put_le32(buf, e1 + 4,  MALI_CSF_FLAG_READ | MALI_CSF_FLAG_WRITE | MALI_CSF_FLAG_CACHE_CACHED | MALI_CSF_FLAG_PROTECTED);
    put_le32(buf, e1 + 8,  0x03000000U);
    put_le32(buf, e1 + 12, 0x03004000U);
    put_le32(buf, e1 + 16, 0U);
    put_le32(buf, e1 + 20, 0U);

    /* Entry 2: Shared interface section RW CACHED_COH | SHARED | ZERO (va 0x04000000..0x04010000, 16 pages) */
    size_t e2 = e1 + 32U;
    put_le32(buf, e2 + 0,  MALI_CSF_ENTRY_INTERFACE | (32U << 8));
    put_le32(buf, e2 + 4,  MALI_CSF_FLAG_READ | MALI_CSF_FLAG_WRITE | MALI_CSF_FLAG_CACHE_CACHED_COH |
                           MALI_CSF_FLAG_SHARED | MALI_CSF_FLAG_ZERO);
    put_le32(buf, e2 + 8,  0x04000000U);
    put_le32(buf, e2 + 12, 0x04010000U);
    put_le32(buf, e2 + 16, 0x300U);
    put_le32(buf, e2 + 20, 0x400U);

    return 0x500U;
}

static void test_fw_parser_synthetic(void) {
    uint8_t fw[0x600];
    size_t sz = build_synthetic_fw(fw, sizeof(fw));
    xring_mali_fw_info_t info;

    /* Valid parse with COHERENCY_NONE=1 */
    assert(xring_mali_fw_parse(fw, sz, 1, &info) == XRING_MALI_OK);
    assert(info.ver_major == 0U && info.ver_minor == 3U);
    assert(info.section_count == 3U);
    assert(info.mapped_pages_non_prot == 18U); /* 2 + 16, skipping 4 protected */
    assert(info.shared_section_idx == 2);
    assert(info.sections[0].memattr_idx == MALI_MEMATTR_IDX_IMPL_DEF);
    assert(info.sections[0].is_exec == 1U && info.sections[0].is_write == 0U);
    assert(info.sections[1].is_protected == 1U);
    /* Shared CACHED_COH MUST downgrade to NON_CACHEABLE(5) when coherency_none=1 */
    assert(info.sections[2].is_shared == 1U);
    assert(info.sections[2].memattr_idx == MALI_MEMATTR_IDX_NON_CACHEABLE);
    assert(info.sections[2].is_exec == 0U && info.sections[2].is_write == 1U);

    /* Reject bad magic */
    fw[0] ^= 0xFFU;
    assert(xring_mali_fw_parse(fw, sz, 1, &info) == XRING_MALI_ERR_BAD_MAGIC);
    fw[0] ^= 0xFFU;

    /* Reject bad version */
    fw[4] = 9U;
    assert(xring_mali_fw_parse(fw, sz, 1, &info) == XRING_MALI_ERR_BAD_VERSION);
    fw[4] = MALI_CSF_FW_VER_MINOR;

    /* Reject truncated payload */
    assert(xring_mali_fw_parse(fw, 0x250U, 1, &info) == XRING_MALI_ERR_TRUNCATED);

    /* Reject unaligned VA */
    put_le32(fw, 20U + 8U, 0x00800100U);
    assert(xring_mali_fw_parse(fw, sz, 1, &info) == XRING_MALI_ERR_UNALIGNED);

    printf("  [PASS] test_fw_parser_synthetic\n");
}

static void test_lpae_mmu_builder(void) {
    static uint8_t pool[64U * XRING_MALI_PAGE_SIZE] __attribute__((aligned(4096)));
    const uint64_t pool_pa = 0x10000000ULL;
    xring_mali_lpae_ctx_t ctx;

    assert(xring_mali_lpae_init(&ctx, pool, pool_pa, 64U) == XRING_MALI_OK);
    assert(xring_mali_lpae_pgd_pa(&ctx) == pool_pa);
    assert(ctx.used_tables == 1U);

    /* Map RX cached at VA 0x00000000 -> PA 0x10100000 (MCU/non-shareable) */
    xring_mali_map_attr_t rx = { .read = 1, .write = 0, .exec = 1, .memattr_idx = MALI_MEMATTR_IDX_IMPL_DEF, .share_inner = 0 };
    assert(xring_mali_lpae_map_page(&ctx, 0x00000000ULL, 0x10100000ULL, rx) == XRING_MALI_OK);

    /* Map RW cached inner-shareable at VA 0x00004000 -> PA 0x10104000 (client GPU LSC<->L2<->Tiler) */
    xring_mali_map_attr_t rw_ish = { .read = 1, .write = 1, .exec = 0, .memattr_idx = MALI_MEMATTR_IDX_IMPL_DEF, .share_inner = 1 };
    assert(xring_mali_lpae_map_page(&ctx, 0x00004000ULL, 0x10104000ULL, rw_ish) == XRING_MALI_OK);

    /* Map RW NX non-cacheable at VA 0x04000000 -> 40-bit PA 0x0812345000 */
    xring_mali_map_attr_t rw_nc = { .read = 1, .write = 1, .exec = 0, .memattr_idx = MALI_MEMATTR_IDX_NON_CACHEABLE, .share_inner = 0 };
    assert(xring_mali_lpae_map_page(&ctx, 0x04000000ULL, 0x0812345000ULL, rw_nc) == XRING_MALI_OK);

    /* Map near top of 48-bit VA space */
    assert(xring_mali_lpae_map_page(&ctx, 0x0000FFFFF000ULL, 0x10200000ULL, rw_nc) == XRING_MALI_OK);

    /* Verify translation and exact Mali AArch64 PTE bits */
    uint64_t pa = 0, pte = 0;
    assert(xring_mali_lpae_translate(&ctx, 0x00000000ULL, &pa, &pte) == XRING_MALI_OK);
    assert(pa == 0x10100000ULL);
    assert((pte & 3ULL) == 3ULL);                 /* L3 ATE */
    assert((pte & (1ULL << 10)) != 0ULL);         /* AF */
    assert(((pte >> 8) & 3ULL) == 0ULL);          /* Non-Shareable */
    assert(((pte >> 6) & 3ULL) == 3ULL);          /* RO */
    assert((pte & (1ULL << 54)) == 0ULL);         /* Exec allowed */
    assert(((pte >> 2) & 7ULL) == 0ULL);          /* memattr 0 */

    assert(xring_mali_lpae_translate(&ctx, 0x00004000ULL, &pa, &pte) == XRING_MALI_OK);
    assert(pa == 0x10104000ULL);
    assert(((pte >> 8) & 3ULL) == 3ULL);          /* SH=3 Inner Shareable (GPU LSC<->L2<->Tiler) */
    assert(((pte >> 6) & 3ULL) == 1ULL);          /* RW */
    assert((pte & (1ULL << 54)) != 0ULL);         /* NX */
    assert(((pte >> 2) & 7ULL) == 0ULL);          /* memattr 0 (IMPL_DEF) */

    assert(xring_mali_lpae_translate(&ctx, 0x04000000ULL, &pa, &pte) == XRING_MALI_OK);
    assert(pa == 0x0812345000ULL);
    assert(((pte >> 8) & 3ULL) == 0ULL);          /* Non-Shareable for NON_CACHEABLE */
    assert(((pte >> 6) & 3ULL) == 1ULL);          /* RW */
    assert((pte & (1ULL << 54)) != 0ULL);         /* NX */
    assert(((pte >> 2) & 7ULL) == 5ULL);          /* Non-Cacheable */

    assert(xring_mali_lpae_translate(&ctx, 0x0000FFFFF000ULL, &pa, &pte) == XRING_MALI_OK);
    assert(pa == 0x10200000ULL);

    /* Unmapped VA returns ERR_NOT_MAPPED */
    assert(xring_mali_lpae_translate(&ctx, 0x00001000ULL, &pa, &pte) == XRING_MALI_ERR_NOT_MAPPED);

    /* Out-of-range VA (>= 2^48) or PA (>= 2^40) rejected */
    assert(xring_mali_lpae_map_page(&ctx, 1ULL << 48, 0x10200000ULL, rw_nc) == XRING_MALI_ERR_RANGE);
    assert(xring_mali_lpae_map_page(&ctx, 0x00002000ULL, 1ULL << 40, rw_nc) == XRING_MALI_ERR_RANGE);
    assert(xring_mali_lpae_map_page(&ctx, 0x00002001ULL, 0x10200000ULL, rw_nc) == XRING_MALI_ERR_UNALIGNED);

    /* Unmap a mapped page and confirm it becomes NOT_MAPPED */
    assert(xring_mali_lpae_unmap_page(&ctx, 0x04000000ULL) == XRING_MALI_OK);
    assert(xring_mali_lpae_translate(&ctx, 0x04000000ULL, &pa, &pte) == XRING_MALI_ERR_NOT_MAPPED);
    assert(xring_mali_lpae_unmap_page(&ctx, 0x04000000ULL) == XRING_MALI_ERR_NOT_MAPPED);
    assert(xring_mali_lpae_unmap_page(&ctx, 0x04000001ULL) == XRING_MALI_ERR_UNALIGNED);

    /* Table pool OOM fails cleanly */
    xring_mali_lpae_ctx_t tiny;
    assert(xring_mali_lpae_init(&tiny, pool, pool_pa, 2U) == XRING_MALI_OK);
    assert(xring_mali_lpae_map_page(&tiny, 0x0ULL, 0x10100000ULL, rx) == XRING_MALI_ERR_OOM);

    printf("  [PASS] test_lpae_mmu_builder (used_tables=%u)\n", ctx.used_tables);
}

static void test_glb_header_and_ping(void) {
    uint8_t shared[0x10000];
    memset(shared, 0, sizeof(shared));
    /* Official Mali CSF GLB_VERSION layout: [31:24]=major, [23:16]=minor, [15:0]=patch (v3.10.5) */
    put_le32(shared, MALI_GLB_VERSION,      0x030A0005U);
    put_le32(shared, MALI_GLB_FEATURES,     0x0000001FU);
    put_le32(shared, MALI_GLB_INPUT_VA,     0x04001000U);
    put_le32(shared, MALI_GLB_OUTPUT_VA,    0x04002000U);
    put_le32(shared, MALI_GLB_GROUP_NUM,    8U);
    put_le32(shared, MALI_GLB_GROUP_STRIDE, 0x0100U);
    put_le32(shared, MALI_GLB_PRFCNT_SIZE,  0x01000400U);
    put_le32(shared, MALI_GLB_INSTR_FEATURES, 0x00000007U);

    xring_mali_glb_info_t glb;
    assert(xring_mali_glb_parse_header(shared, 0x04000000U, sizeof(shared), &glb) == XRING_MALI_OK);
    assert(glb.ver_major == 3U && glb.ver_minor == 10U && glb.ver_patch == 5U);
    assert(glb.input_offset == 0x1000U && glb.output_offset == 0x2000U);
    assert(glb.group_num == 8U && glb.group_stride == 0x100U);

    /* Reject zero version (uninitialized firmware) */
    put_le32(shared, MALI_GLB_VERSION, 0U);
    assert(xring_mali_glb_parse_header(shared, 0x04000000U, sizeof(shared), &glb) == XRING_MALI_ERR_BAD_VERSION);

    /* Toggle ping logic preserves unrelated bits */
    uint32_t req = 0x00000002U;
    uint32_t ack = 0x00000002U;
    uint32_t req1 = xring_mali_glb_toggle_req(req, ack, MALI_GLB_REQ_PING_MASK);
    assert(req1 == 0x00000102U);
    assert(xring_mali_glb_is_acked(req1, ack, MALI_GLB_REQ_PING_MASK) == 0);
    ack |= MALI_GLB_REQ_PING_MASK;
    assert(xring_mali_glb_is_acked(req1, ack, MALI_GLB_REQ_PING_MASK) == 1);
    uint32_t req2 = xring_mali_glb_toggle_req(req1, ack, MALI_GLB_REQ_PING_MASK);
    assert(req2 == 0x00000002U);

    printf("  [PASS] test_glb_header_and_ping\n");
}

static void test_csg_cs_parsers_and_isa_encoders(void) {
    uint8_t shared[0x10000];
    memset(shared, 0, sizeof(shared));
    put_le32(shared, MALI_GLB_VERSION,      0x030A0000U);
    put_le32(shared, MALI_GLB_INPUT_VA,     0x04002000U);
    put_le32(shared, MALI_GLB_OUTPUT_VA,    0x04006000U);
    put_le32(shared, MALI_GLB_GROUP_NUM,    8U);
    put_le32(shared, MALI_GLB_GROUP_STRIDE, 0xA0U);

    /* Populate CSG0 capability block at GROUP_CONTROL_0 (0x1000) */
    uint32_t g0 = MALI_GROUP_CONTROL_0;
    put_le32(shared, g0 + MALI_GROUP_FEATURES,         0x00000001U);
    put_le32(shared, g0 + MALI_GROUP_INPUT_VA,         0x04002100U);
    put_le32(shared, g0 + MALI_GROUP_OUTPUT_VA,        0x04006100U);
    put_le32(shared, g0 + MALI_GROUP_SUSPEND_SIZE,     0x00010000U);
    put_le32(shared, g0 + MALI_GROUP_PROTM_SUSPEND_SIZE, 0x00004000U);
    put_le32(shared, g0 + MALI_GROUP_STREAM_NUM,       4U);
    put_le32(shared, g0 + MALI_GROUP_STREAM_STRIDE,    12U);

    /* Populate CS0 capability block at g0 + STREAM_CONTROL_0 (0x40) */
    uint32_t s0 = g0 + MALI_STREAM_CONTROL_0;
    put_le32(shared, s0 + MALI_STREAM_FEATURES,        0x00000020U);
    put_le32(shared, s0 + MALI_STREAM_INPUT_VA,        0x04002200U);
    put_le32(shared, s0 + MALI_STREAM_OUTPUT_VA,       0x04006200U);

    xring_mali_glb_info_t glb;
    xring_mali_csg_info_t csg;
    xring_mali_cs_info_t cs;
    assert(xring_mali_glb_parse_header(shared, 0x04000000U, sizeof(shared), &glb) == XRING_MALI_OK);
    assert(glb.ver_major == 3U && glb.ver_minor == 10U && glb.ver_patch == 0U);
    assert(xring_mali_csg_parse_info(shared, 0x04000000U, sizeof(shared), &glb, 0U, &csg) == XRING_MALI_OK);
    assert(csg.input_offset == 0x2100U && csg.output_offset == 0x6100U);
    assert(csg.suspend_size == 0x10000U && csg.stream_num == 4U && csg.stream_stride == 12U);
    assert(xring_mali_csg_parse_info(shared, 0x04000000U, sizeof(shared), &glb, 8U, &csg) == XRING_MALI_ERR_RANGE);

    assert(xring_mali_cs_parse_info(shared, 0x04000000U, sizeof(shared), &csg, 0U, &cs) == XRING_MALI_OK);
    assert(cs.input_offset == 0x2200U && cs.output_offset == 0x6200U);
    assert(xring_mali_cs_parse_info(shared, 0x04000000U, sizeof(shared), &csg, 4U, &cs) == XRING_MALI_ERR_RANGE);

    /* Verify exact v13.xml bit encodings of 64-bit Mali CSF instructions */
    assert(xring_mali_cs_nop() == 0ULL);
    assert(xring_mali_cs_move48(0U, 0x000010010000ULL) == ((1ULL << 56) | 0x10010000ULL));
    assert(xring_mali_cs_move32(2U, 0x56494F4CU) == ((2ULL << 56) | (2ULL << 48) | 0x56494F4CULL));
    assert(xring_mali_cs_store_multiple(2U, 0U, 0x0007U, 0) == ((21ULL << 56) | (2ULL << 48) | (0ULL << 40) | (7ULL << 16)));
    assert(xring_mali_cs_wait(0xFFFFU) == ((3ULL << 56) | (0xFFFFULL << 16)));
    assert(xring_mali_cs_sync_set32(5U, 6U, MALI_CS_SYNC_SCOPE_SYSTEM, 0U, 0U) ==
           ((38ULL << 56) | (6ULL << 40) | (5ULL << 32)));
    assert(xring_mali_cs_sync_add32(8U, 6U, MALI_CS_SYNC_SCOPE_SYSTEM, 0U, 0U) ==
           ((37ULL << 56) | (6ULL << 40) | (8ULL << 32)));

    printf("  [PASS] test_csg_cs_parsers_and_isa_encoders\n");
}

static void test_live_mali_csffw_if_provided(const char *path) {
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    assert(sz > 0);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);

    xring_mali_fw_info_t info;
    assert(xring_mali_fw_parse(buf, (size_t)sz, 1, &info) == XRING_MALI_OK);
    assert(info.ver_major == 0U && info.ver_minor == 3U);
    assert(info.section_count == 9U);
    assert(info.mapped_pages_non_prot == 240U);
    assert(info.shared_section_idx == 8);
    assert(info.sections[8].va_start == 0x04000000U);
    assert(info.sections[8].va_end == 0x04010000U);
    assert(info.sections[8].memattr_idx == MALI_MEMATTR_IDX_NON_CACHEABLE);
    assert(info.build_info_size > 0U);
    assert(strstr((const char *)(buf + info.build_info_offset), "9b52ba16") != NULL);

    /* Build full AS0 page table for all 240 non-protected firmware pages and verify every page! */
    static uint8_t pt_pool[64U * XRING_MALI_PAGE_SIZE] __attribute__((aligned(4096)));
    xring_mali_lpae_ctx_t mmu;
    assert(xring_mali_lpae_init(&mmu, pt_pool, 0x10000000ULL, 64U) == XRING_MALI_OK);

    uint64_t next_pa = 0x10100000ULL;
    uint32_t mapped = 0;
    for (uint32_t i = 0; i < info.section_count; i++) {
        const xring_mali_fw_section_t *s = &info.sections[i];
        if (s->is_protected) continue;
        xring_mali_map_attr_t attr = {
            .read = s->is_read,
            .write = s->is_write,
            .exec = s->is_exec,
            .memattr_idx = s->memattr_idx,
        };
        for (uint32_t p = 0; p < s->num_pages; p++) {
            uint64_t va = (uint64_t)s->va_start + (uint64_t)p * XRING_MALI_PAGE_SIZE;
            uint64_t pa = next_pa;
            next_pa += XRING_MALI_PAGE_SIZE;
            assert(xring_mali_lpae_map_page(&mmu, va, pa, attr) == XRING_MALI_OK);
            uint64_t check_pa = 0, check_pte = 0;
            assert(xring_mali_lpae_translate(&mmu, va, &check_pa, &check_pte) == XRING_MALI_OK);
            assert(check_pa == pa);
            mapped++;
        }
    }
    assert(mapped == 240U);
    assert(mmu.used_tables <= 16U);
    printf("  [PASS] test_live_mali_csffw (sections=%u mapped=%u pages pt_tables=%u)\n",
           info.section_count, mapped, mmu.used_tables);
    free(buf);
}

static void test_kmd_core_bo_vma_and_hw_alloc(void) {
    /* 1. Client BO table + CPU map lease + VMA overlap & aperture tests */
    xring_mali_kmd_client_t cli;
    xring_mali_kmd_client_init(&cli, XRING_MALI_USER_VA_MIN, XRING_MALI_USER_VA_MAX);

    int cookie_a = 0xAA, cookie_b = 0xBB;
    uint64_t h1 = 0, h2 = 0;

    /* Reject unaligned or zero or oversized BO */
    assert(xring_mali_kmd_bo_register(&cli, 0U, 0U, &cookie_a, &h1) == XRING_MALI_ERR_INVAL);
    assert(xring_mali_kmd_bo_register(&cli, 4097U, 0U, &cookie_a, &h1) == XRING_MALI_ERR_UNALIGNED);
    assert(xring_mali_kmd_bo_register(&cli, XRING_MALI_MAX_BO_BYTES + 4096ULL, 0U, &cookie_a, &h1) == XRING_MALI_ERR_RANGE);
    assert(xring_mali_kmd_bo_register(&cli, 4096U, 0x100U, &cookie_a, &h1) == XRING_MALI_ERR_UNSUPPORTED_FLAGS);

    /* Valid BO registrations */
    assert(xring_mali_kmd_bo_register(&cli, 16384U, XRING_MALI_BO_FLAG_WRITE_COMBINE, &cookie_a, &h1) == XRING_MALI_OK);
    assert(xring_mali_kmd_bo_register(&cli, 8192U, XRING_MALI_BO_FLAG_CONTIGUOUS, &cookie_b, &h2) == XRING_MALI_OK);
    assert(h1 != 0U && h2 != 0U && h1 != h2);
    assert(cli.live_bos == 2U);

    /* CPU map token lease acquire/release */
    uint32_t tok1 = 0;
    uint64_t map_bytes = 0;
    assert(xring_mali_kmd_bo_cpu_map_acquire(&cli, h1, &tok1, &map_bytes) == XRING_MALI_OK);
    assert(tok1 >= 1U && map_bytes == 16384U);
    xring_mali_kmd_bo_t *b1 = xring_mali_kmd_bo_find_by_token(&cli, tok1);
    assert(b1 != NULL && b1->handle == h1 && b1->os_cookie == &cookie_a && b1->cpu_map_leases == 1U);

    /* Cannot unregister BO while CPU map lease is held unless forced */
    void *out_cookie = NULL;
    assert(xring_mali_kmd_bo_unregister(&cli, h1, 0, &out_cookie) == XRING_MALI_ERR_INVAL);
    assert(xring_mali_kmd_bo_cpu_map_release(&cli, h1, tok1 + 99U) == XRING_MALI_ERR_INVAL);
    assert(xring_mali_kmd_bo_cpu_map_release(&cli, h1, tok1) == XRING_MALI_OK);

    /* VMA aperture, size, and overlap validation */
    assert(xring_mali_kmd_vma_add(&cli, h1, 0x00000000ULL, 16384U, XRING_MALI_VM_FLAG_READ) == XRING_MALI_ERR_RANGE);
    assert(xring_mali_kmd_vma_add(&cli, h1, 0x10000001ULL, 16384U, XRING_MALI_VM_FLAG_READ) == XRING_MALI_ERR_UNALIGNED);
    assert(xring_mali_kmd_vma_add(&cli, h1, 0x10000000ULL, 32768U, XRING_MALI_VM_FLAG_READ) == XRING_MALI_ERR_RANGE);
    assert(xring_mali_kmd_vma_add(&cli, h1, 0x10000000ULL, 16384U, 0U) == XRING_MALI_ERR_INVAL); /* READ required */

    assert(xring_mali_kmd_vma_add(&cli, h1, 0x10000000ULL, 16384U,
                                  XRING_MALI_VM_FLAG_READ | XRING_MALI_VM_FLAG_WRITE | XRING_MALI_VM_FLAG_NON_CACHEABLE) == XRING_MALI_OK);
    assert(cli.live_vmas == 1U && b1->vm_map_count == 1U);

    /* Reject overlapping VMA at start, middle, and enclosing */
    assert(xring_mali_kmd_vma_add(&cli, h2, 0x10000000ULL, 4096U, XRING_MALI_VM_FLAG_READ) == XRING_MALI_ERR_RANGE);
    assert(xring_mali_kmd_vma_add(&cli, h2, 0x10002000ULL, 8192U, XRING_MALI_VM_FLAG_READ) == XRING_MALI_ERR_RANGE);
    assert(xring_mali_kmd_vma_add(&cli, h2, 0x0FFFF000ULL, 8192U, XRING_MALI_VM_FLAG_READ) == XRING_MALI_ERR_RANGE);

    /* Adjacent non-overlapping VMA succeeds */
    assert(xring_mali_kmd_vma_add(&cli, h2, 0x10004000ULL, 8192U, XRING_MALI_VM_FLAG_READ) == XRING_MALI_OK);
    assert(xring_mali_kmd_vma_find(&cli, 0x10004000ULL) != NULL);

    /* Cannot unregister BO while still mapped in GPU VM unless forced */
    assert(xring_mali_kmd_bo_unregister(&cli, h1, 0, &out_cookie) == XRING_MALI_ERR_INVAL);
    uint64_t unmapped_h = 0;
    assert(xring_mali_kmd_vma_remove(&cli, 0x10000000ULL, 4096U, &unmapped_h) == XRING_MALI_ERR_INVAL); /* size mismatch */
    assert(xring_mali_kmd_vma_remove(&cli, 0x10000000ULL, 16384U, &unmapped_h) == XRING_MALI_OK);
    assert(unmapped_h == h1 && b1->vm_map_count == 0U);
    assert(xring_mali_kmd_bo_unregister(&cli, h1, 0, &out_cookie) == XRING_MALI_OK);
    assert(out_cookie == &cookie_a && cli.live_bos == 1U);
    /* Double-free rejected */
    assert(xring_mali_kmd_bo_unregister(&cli, h1, 0, &out_cookie) == XRING_MALI_ERR_NOT_MAPPED);

    /* Force unregister works for teardown */
    assert(xring_mali_kmd_bo_unregister(&cli, h2, 1, &out_cookie) == XRING_MALI_OK);
    assert(out_cookie == &cookie_b && cli.live_bos == 0U);

    /* 2. Global HW AS/CSG/Doorbell Allocator (AS0 & DB0 strictly reserved for MCU) */
    xring_mali_hw_alloc_t hw;
    xring_mali_hw_alloc_init(&hw);

    uint32_t as_list[7];
    for (uint32_t i = 0; i < 7U; i++) {
        assert(xring_mali_hw_alloc_as(&hw, &as_list[i]) == XRING_MALI_OK);
        assert(as_list[i] == i + 1U); /* AS1..AS7 */
    }
    uint32_t dummy = 0;
    assert(xring_mali_hw_alloc_as(&hw, &dummy) == XRING_MALI_ERR_OOM);
    assert(xring_mali_hw_free_as(&hw, 0U) == XRING_MALI_ERR_RANGE); /* AS0 reserved */
    assert(xring_mali_hw_free_as(&hw, 3U) == XRING_MALI_OK);
    assert(xring_mali_hw_free_as(&hw, 3U) == XRING_MALI_ERR_INVAL); /* double free */
    assert(xring_mali_hw_alloc_as(&hw, &dummy) == XRING_MALI_OK && dummy == 3U);

    uint32_t csg_list[8];
    for (uint32_t i = 0; i < 8U; i++) {
        assert(xring_mali_hw_alloc_csg(&hw, &csg_list[i]) == XRING_MALI_OK);
        assert(csg_list[i] == i);
    }
    assert(xring_mali_hw_alloc_csg(&hw, &dummy) == XRING_MALI_ERR_OOM);
    assert(xring_mali_hw_free_csg(&hw, 2U) == XRING_MALI_OK);
    assert(xring_mali_hw_alloc_csg(&hw, &dummy) == XRING_MALI_OK && dummy == 2U);

    uint32_t db_list[7];
    for (uint32_t i = 0; i < 7U; i++) {
        assert(xring_mali_hw_alloc_db(&hw, &db_list[i]) == XRING_MALI_OK);
        assert(db_list[i] == i + 1U); /* DB1..DB7 */
    }
    assert(xring_mali_hw_alloc_db(&hw, &dummy) == XRING_MALI_ERR_OOM);
    assert(xring_mali_hw_free_db(&hw, 0U) == XRING_MALI_ERR_RANGE); /* DB0 reserved */
    assert(xring_mali_hw_free_db(&hw, 5U) == XRING_MALI_OK);
    assert(xring_mali_hw_alloc_db(&hw, &dummy) == XRING_MALI_OK && dummy == 5U);

    printf("  [PASS] test_kmd_core_bo_vma_and_hw_alloc\n");
}

static void test_krake_v13_and_xring_o1_audit_fixes(void) {
    /* Verify PRJ-063 / PRJ-064 Krake v13 & XRING O1 register constants and IRQ safety */
    assert(MALI_REG_PWR_KEY == 0x0050U);
    assert(MALI_REG_PWR_OVERRIDE0 == 0x0054U);
    assert(MALI_PWR_KEY_UNLOCK == 0x2968A819U);
    assert(MALI_PWR_OVERRIDE0_INIT == 0x00010000U);
    assert(MALI_PWR_OVERRIDE0_ACTIVE == 0x000F0000U);
    assert(MALI_REG_TIMESTAMP_OFFSET_LO == 0x0088U);
    assert(MALI_REG_TIMESTAMP_LO == 0x0098U);
    assert(MALI_REG_GPU_COMMAND_ARG0_LO == 0x00D0U);
    assert(MALI_REG_GPU_COMMAND_ARG1_LO == 0x00D8U);
    assert(MALI_REG_SHADER_PWRFEATURES == 0x0188U);
    assert(MALI_REG_SHADER_PWRTRANS_LO == 0x0200U);
    assert(MALI_REG_AMBA_ENABLE == 0x0304U);
    assert(MALI_REG_CSF_CONFIG == 0x0F00U);
    assert(MALI_REG_SHADER_CONFIG == 0x0F04U);
    assert(MALI_REG_TILER_CONFIG == 0x0F08U);
    assert(MALI_REG_L2_MMU_CONFIG == 0x0F0CU);
    assert(MALI_SC_DISABLE_CRC_AFBC_COMPRESSED == (1U << 1));
    assert(MALI_AS_STATUS_ACTIVE_INT == (1U << 1));
    assert(MALI_CSG_REQ_STATUS_UPDATE_MASK == (1U << 5));
    assert(MALI_GPU_KMD_MAP_SIZE == 0x00200000U);

    /* Verify Krake v13 GPU_COMMAND cache flush encodings */
    assert(MALI_GPU_CMD_CACHE_CLN_INV_L2 == 0x00000304U);
    assert(MALI_GPU_CMD_CACHE_CLN_INV_L2_LSC == 0x00003304U);
    assert(MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2 == 0x00004308U);
    assert(MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2_LSC == 0x00006308U);

    /* Verify GPU_IRQ_MASK avoids DOORBELL_MIRROR (BIT 18) storm and CLEAN_CACHES_COMPLETED (BIT 17) */
    assert(MALI_GPU_IRQ_REG_COMMON == 0x00080503U);
    assert((MALI_GPU_IRQ_REG_COMMON & MALI_GPU_IRQ_DOORBELL_MIRROR) == 0U);
    assert((MALI_GPU_IRQ_REG_COMMON & MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED) == 0U);
    assert(MALI_MMU_IRQ_PAGE_FAULT_MASK == 0x0000FFFFU);
    assert(MALI_MMU_IRQ_REQ_COMPLETE_MASK == 0xFFFF0000U);

    /* Mali CSF MMU_IRQ_RAWSTAT[31:16] = REQ_COMPLETE (AS0+AS1 = 0x30000 is NOT a fault, PRJ-066) */
    assert(xring_mali_mmu_irq_page_faults(0x00030000U) == 0U);
    assert(xring_mali_mmu_irq_page_faults(0xFFFF0000U) == 0U);
    assert(xring_mali_mmu_irq_page_faults(0x00030002U) == 0x00000002U);

    /* TrustZone +0x800 firewall guard (PRJ-060) */
    assert((XRING_PERI_CRG_AUTOFSCTRL27 - XRING_PERI_CRG_BASE) < 0x800ULL);
    assert((XRING_LPCTRL_TOP_LP_STAT - XRING_GPU_LPCTRL_BASE) < 0x800ULL);

    /* XRING O1 Shader Core SRAM Memory Repair bitmask calculation (live 16-core 0x05770677 -> 0xFFFF) */
    assert(xring_mali_calc_memrepair_mask(0x05770677ULL) == 0x0000FFFFU);
    assert(xring_mali_calc_memrepair_mask(0ULL) == 0U);
    assert(xring_mali_calc_memrepair_mask(1ULL) == 1U);
    assert(xring_mali_calc_memrepair_mask(0xFFFFFFFFULL) == 0xFFFFFFFFU);
    assert(xring_mali_calc_memrepair_mask(0xFFFFFFFFFFFFFFFFULL) == 0xFFFFFFFFU);

    /* AMBA_ENABLE (+0x304) RMW preserves bits [6:5] (SHAREABLE_CACHE_SUPPORT / INVALIDATE_HINT) */
    assert(xring_mali_amba_enable_rmw(0x00000060U, MALI_COHERENCY_NONE) == 0x0000007FU);
    assert(xring_mali_amba_enable_rmw(0x00000041U, MALI_COHERENCY_NONE) == 0x0000005FU);
    assert(xring_mali_amba_enable_rmw(0x00000020U, 0xFFFF001FU) == 0x0000003FU);

    /* CSG_EP_REQ_LO packing ([7:0]=compute, [15:8]=fragment, [19:16]=tiler, [31:28]=priority) */
    assert(xring_mali_csg_ep_req_lo(16U, 16U, 1U, 0U) == 0x00011010U);
    assert(xring_mali_csg_ep_req_lo(16U, 16U, 1U, 8U) == 0x80011010U);
    assert(xring_mali_csg_ep_req_lo(16U, 16U, 1U, 15U) == 0xF0011010U);

    /* 16 KiB WC page alignment helper (PRJ-065) with overflow & max-BO bounds */
    assert(xring_mali_align_wc_size(0ULL) == 0ULL);
    assert(xring_mali_align_wc_size(4096ULL) == 16384ULL);
    assert(xring_mali_align_wc_size(8192ULL) == 16384ULL);
    assert(xring_mali_align_wc_size(16384ULL) == 16384ULL);
    assert(xring_mali_align_wc_size(20480ULL) == 32768ULL);
    assert(xring_mali_align_wc_size(XRING_MALI_MAX_BO_BYTES) == XRING_MALI_MAX_BO_BYTES);
    assert(xring_mali_align_wc_size(XRING_MALI_MAX_BO_BYTES + 4096ULL) == 0ULL);
    assert(xring_mali_align_wc_size(UINT64_MAX) == 0ULL);

    printf("  [PASS] test_krake_v13_and_xring_o1_audit_fixes\n");
}

/* ---- Stage-9B-3 v2 Host TDD: Dynamic LPAE, 16-qword CALL submit packet, Tiler chunk link, VMA bo_offset, LRU ---- */
typedef struct {
    uint8_t *pages[128];
    uint64_t pas[128];
    uint32_t count;
    uint32_t flushes;
} fake_dyn_pt_t;

static xring_mali_err_t fake_pt_alloc(void *cookie, uint64_t *pa_out, uint8_t **cpu_out) {
    fake_dyn_pt_t *f = (fake_dyn_pt_t *)cookie;
    if (f->count >= 128U) return XRING_MALI_ERR_OOM;
    uint8_t *mem = (uint8_t *)aligned_alloc(4096U, 4096U);
    if (!mem) return XRING_MALI_ERR_OOM;
    /* Intentionally non-contiguous 40-bit physical addresses */
    uint64_t pa = 0x0400000000ULL + (uint64_t)f->count * 0x00023000ULL;
    f->pages[f->count] = mem;
    f->pas[f->count] = pa;
    f->count++;
    *pa_out = pa;
    *cpu_out = mem;
    return XRING_MALI_OK;
}

static uint8_t *fake_pt_pa_to_cpu(void *cookie, uint64_t pa) {
    fake_dyn_pt_t *f = (fake_dyn_pt_t *)cookie;
    for (uint32_t i = 0; i < f->count; i++) {
        if (f->pas[i] == pa) return f->pages[i];
    }
    return NULL;
}

static void fake_pt_flush(void *cookie, uint8_t *cpu) {
    fake_dyn_pt_t *f = (fake_dyn_pt_t *)cookie;
    assert(cpu != NULL);
    f->flushes++;
}

static void test_stage9b3_v2_core_and_lru(void) {
    /* 1. Dynamic non-contiguous 48-bit LPAE page-table pool */
    fake_dyn_pt_t dyn;
    memset(&dyn, 0, sizeof(dyn));
    xring_mali_lpae_ops_t ops = {
        .alloc_page = fake_pt_alloc,
        .pa_to_cpu = fake_pt_pa_to_cpu,
        .flush_page = fake_pt_flush,
    };
    xring_mali_lpae_ctx_t ctx;
    assert(xring_mali_lpae_init_dynamic(&ctx, &ops, &dyn, 64U) == XRING_MALI_OK);
    assert(xring_mali_lpae_pgd_pa(&ctx) == dyn.pas[0]);
    assert(ctx.used_tables == 1U && dyn.flushes >= 1U);

    xring_mali_map_attr_t rw_nc = { .read = 1, .write = 1, .exec = 0, .memattr_idx = MALI_MEMATTR_IDX_NON_CACHEABLE };
    uint64_t vas[4] = {
        0x0000000010000000ULL,
        0x0000004000000000ULL,
        XRING_MALI_KERN_GROUP_VA_BASE,
        XRING_MALI_KERN_TILER_VA_BASE + 0x200000ULL,
    };
    for (uint32_t i = 0; i < 4U; i++) {
        uint64_t target_pa = 0x0180000000ULL + (uint64_t)i * 0x10000ULL;
        assert(xring_mali_lpae_map_page(&ctx, vas[i], target_pa, rw_nc) == XRING_MALI_OK);
        uint64_t got_pa = 0, got_pte = 0;
        assert(xring_mali_lpae_translate(&ctx, vas[i], &got_pa, &got_pte) == XRING_MALI_OK);
        assert(got_pa == target_pa);
    }
    assert(xring_mali_lpae_unmap_page(&ctx, vas[2]) == XRING_MALI_OK);
    uint64_t tmp_pa = 0;
    assert(xring_mali_lpae_translate(&ctx, vas[2], &tmp_pa, NULL) == XRING_MALI_ERR_NOT_MAPPED);
    for (uint32_t i = 0; i < dyn.count; i++) free(dyn.pages[i]);

    /* 2. Exact v13.xml bit encodings for CALL, FLUSH_CACHE2, SYNC_SET64, SYNC_ADD64 + 16-qword packet */
    assert(xring_mali_cs_call(92U, 94U) == ((32ULL << 56) | (92ULL << 40) | (94ULL << 32)));
    assert(xring_mali_cs_flush_cache2(3U, 3U, 2U, 0xFFFFU, 94U, 0U) ==
           ((36ULL << 56) | (94ULL << 40) | (0xFFFFULL << 16) | (2ULL << 8) | (3ULL << 4) | 3ULL));
    assert(xring_mali_cs_sync_set64(94U, 92U, MALI_CS_SYNC_SCOPE_SYSTEM, 0xFFFFU, 0U) ==
           ((52ULL << 56) | (92ULL << 40) | (94ULL << 32) | (0xFFFFULL << 16)));
    assert(xring_mali_cs_sync_add64(94U, 92U, MALI_CS_SYNC_SCOPE_CSG, 0U, 3U) ==
           ((51ULL << 56) | (3ULL << 48) | (92ULL << 40) | (94ULL << 32) | (2ULL << 1)));

    uint64_t pkt[XRING_MALI_SUBMIT_PKT_QWORDS];
    assert(xring_mali_cs_encode_submit_packet(
        pkt, 96U, 0x10002000ULL, 256U, 0x42U, XRING_MALI_KERN_GROUP_VA_BASE, 7ULL) == XRING_MALI_OK);
    assert(pkt[0] == xring_mali_cs_move32(94U, 0x42U));
    assert(pkt[3] == xring_mali_cs_move48(92U, 0x10002000ULL));
    assert(pkt[4] == xring_mali_cs_move32(94U, 256U));
    assert(pkt[5] == xring_mali_cs_call(92U, 94U));
    assert(pkt[9] == xring_mali_cs_move48(92U, XRING_MALI_KERN_GROUP_VA_BASE));
    assert(pkt[10] == xring_mali_cs_move48(94U, 7ULL));
    assert(pkt[11] == xring_mali_cs_sync_set64(94U, 92U, MALI_CS_SYNC_SCOPE_SYSTEM, 0xFFFFU, 0U));
    assert(pkt[15] == xring_mali_cs_nop());

    /* Fence-only empty submit emits NOPs instead of CALL */
    assert(xring_mali_cs_encode_submit_packet(
        pkt, 128U, 0ULL, 0U, 0U, XRING_MALI_KERN_GROUP_VA_BASE, 8ULL) == XRING_MALI_OK);
    assert(pkt[3] == xring_mali_cs_nop() && pkt[5] == xring_mali_cs_nop());
    assert(pkt[11] == xring_mali_cs_sync_set64(126U, 124U, MALI_CS_SYNC_SCOPE_SYSTEM, 0xFFFFU, 0U));
    /* Reject unaligned stream_size, invalid reg count, or non-16B-aligned SYNC_SET64 fence_gpu_va */
    assert(xring_mali_cs_encode_submit_packet(pkt, 96U, 0x10002000ULL, 12U, 0U, 0x1000ULL, 1ULL) == XRING_MALI_ERR_UNALIGNED);
    assert(xring_mali_cs_encode_submit_packet(pkt, 95U, 0x10002000ULL, 16U, 0U, 0x1000ULL, 1ULL) == XRING_MALI_ERR_INVAL);
    assert(xring_mali_cs_encode_submit_packet(pkt, 96U, 0x10002000ULL, 16U, 0U, 0x1008ULL, 1ULL) == XRING_MALI_ERR_INVAL);
    for (uint32_t q = 0U; q < XRING_MALI_GROUP_MAX_SUBQUEUES; q++) {
        assert(xring_mali_cs_encode_submit_packet(
            pkt, 96U, 0x10002000ULL, 16U, 0U,
            XRING_MALI_KERN_GROUP_VA_BASE + (uint64_t)q * XRING_MALI_FENCE_SLOT_BYTES, q + 1ULL) == XRING_MALI_OK);
    }

    /* 3. Tiler Heap chunk link encoding (avalon_r49p1) + v2 register constants */
    assert(MALI_REG_GPU_FEATURES_LO == 0x0060U && MALI_REG_THREAD_MAX_THREADS == 0x00A0U);
    assert(MALI_REG_TEXTURE_FEATURES_0 == 0x00B0U && MALI_REG_USER_LATEST_FLUSH == 0x10000U);
    assert(MALI_AS_FAULTEXTRA_LO(1U) == 0x2478U && MALI_AS_FAULTEXTRA_HI(1U) == 0x247CU);
    assert(MALI_STREAM_FEATURES_WORK_REGS(0x0007107FU) == 128U);
    assert(MALI_STREAM_FEATURES_WORK_REGS(0x0000085FU) == 96U);
    assert(MALI_STREAM_FEATURES_SCOREBOARDS(0x0007107FU) == 16U);
    assert(xring_mali_tiler_encode_chunk_ptr(0ULL, 2U * 1024U * 1024U) == 0ULL);
    assert(xring_mali_tiler_encode_chunk_ptr(0x0000FE8000200000ULL, 2U * 1024U * 1024U) ==
           (0x0000FE8000200000ULL | 0x200ULL));

    /* 4. VMA bo_offset bounds check */
    xring_mali_kmd_client_t *cli = (xring_mali_kmd_client_t *)calloc(1, sizeof(*cli));
    assert(cli != NULL);
    xring_mali_kmd_client_init(cli, XRING_MALI_USER_VA_MIN, XRING_MALI_USER_VA_MAX);
    uint64_t bo_h = 0;
    assert(xring_mali_kmd_bo_register(cli, 65536ULL, XRING_MALI_BO_FLAG_HOST_IMPORTED, (void *)0x1234, &bo_h) == XRING_MALI_OK);
    assert(xring_mali_kmd_vma_add_ex(cli, bo_h, 0x20000000ULL, 16384ULL, 49152ULL, XRING_MALI_VM_FLAG_READ) == XRING_MALI_OK);
    const xring_mali_kmd_vma_t *vma = xring_mali_kmd_vma_find(cli, 0x20000000ULL);
    assert(vma != NULL && vma->bo_offset == 49152ULL);
    /* Overflow past BO end rejected */
    assert(xring_mali_kmd_vma_add_ex(cli, bo_h, 0x20010000ULL, 20480ULL, 49152ULL, XRING_MALI_VM_FLAG_READ) == XRING_MALI_ERR_RANGE);
    assert(xring_mali_kmd_vma_add_ex(cli, bo_h, 0x20010000ULL, 4096ULL, 100ULL, XRING_MALI_VM_FLAG_READ) == XRING_MALI_ERR_UNALIGNED);
    free(cli);

    /* 5. LRU 7-AS Hardware Slot Multiplexer (multiplexing 12 concurrent Metal clients onto AS1..AS7) */
    xring_mali_lru_pool_t as_pool;
    assert(xring_mali_lru_init(&as_pool, XRING_MALI_HW_USER_AS_FIRST, 7U) == XRING_MALI_OK);
    uint32_t hw_id = 0;
    int resident = 0;
    uint64_t evicted = 0;
    for (uint64_t cid = 1; cid <= 7; cid++) {
        assert(xring_mali_lru_acquire(&as_pool, cid, &hw_id, &resident, &evicted) == XRING_MALI_OK);
        assert(hw_id == (uint32_t)cid && resident == 0 && evicted == 0ULL);
    }
    /* Refresh client 1 (making client 2 the LRU) and pin client 2 (making client 3 the oldest evictable) */
    assert(xring_mali_lru_acquire(&as_pool, 1ULL, &hw_id, &resident, &evicted) == XRING_MALI_OK);
    assert(hw_id == 1U && resident == 1 && evicted == 0ULL);
    assert(xring_mali_lru_pin(&as_pool, 2U) == XRING_MALI_OK);

    /* Client 8 must evict client 3 (NOT resident client 1, NOT pinned client 2) */
    assert(xring_mali_lru_acquire(&as_pool, 8ULL, &hw_id, &resident, &evicted) == XRING_MALI_OK);
    assert(hw_id == 3U && resident == 0 && evicted == 3ULL);

    /* Pin all remaining slots -> client 9 gets ERR_OOM cleanly */
    for (uint32_t s = 1; s <= 7; s++) {
        if (s != 2U) assert(xring_mali_lru_pin(&as_pool, s) == XRING_MALI_OK);
    }
    assert(xring_mali_lru_acquire(&as_pool, 9ULL, &hw_id, &resident, &evicted) == XRING_MALI_ERR_OOM);

    /* Unpin slot 2 -> client 2 can now be evicted or released cleanly */
    assert(xring_mali_lru_release(&as_pool, 2ULL, 0, &hw_id) == XRING_MALI_ERR_INVAL); /* still pinned */
    assert(xring_mali_lru_unpin(&as_pool, 2U) == XRING_MALI_OK);
    assert(xring_mali_lru_release(&as_pool, 2ULL, 0, &hw_id) == XRING_MALI_OK && hw_id == 2U);
    assert(xring_mali_lru_acquire(&as_pool, 9ULL, &hw_id, &resident, &evicted) == XRING_MALI_OK);
    assert(hw_id == 2U && resident == 0 && evicted == 0ULL);

    printf("  [PASS] test_stage9b3_v2_core_and_lru\n");
}

int main(int argc, char **argv) {
    printf("=== XringMaliCsfCore Host TDD Suite ===\n");
    test_fw_parser_synthetic();
    test_lpae_mmu_builder();
    test_glb_header_and_ping();
    test_csg_cs_parsers_and_isa_encoders();
    test_kmd_core_bo_vma_and_hw_alloc();
    test_krake_v13_and_xring_o1_audit_fixes();
    test_stage9b3_v2_core_and_lru();
    if (argc > 1) {
        test_live_mali_csffw_if_provided(argv[1]);
    }
    printf("ALL_TESTS_PASSED=1\n");
    return 0;
}
