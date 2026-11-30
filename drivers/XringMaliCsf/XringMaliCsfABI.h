/*
 * Versioned Kernel/User-Client Wire ABI v2 for XringMaliCsf (Immortalis-G925 MC16 / Arch v13).
 *
 * Fixed-size, naturally aligned, little-endian structs transferred across IOKit
 * IOUserClient::externalMethod() (direct or via 0x4e544e4c 'NTNL' sandbox tunnel)
 * between userspace (pan_kmod_darwin / test tools) and AGXDeviceUserClient / XringMaliCsf.
 *
 * Zero pointers inside wire structs; unknown versions, methods, or flags are refused.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

#ifndef XRING_MALI_CSF_ABI_H
#define XRING_MALI_CSF_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_MALI_ABI_VERSION          2U
#define XRING_MALI_SERVICE_NAME         "XringMaliCsf"
#define XRING_MALI_ACCEL_SERVICE_NAME   "IOAcceleratorES"
#define XRING_MALI_PLUGIN_OPEN_TYPE     0x4147U        /* 'AG' */
#define XRING_MALI_HANDOFF_OPEN_TYPE    0x4148U
#define XRING_MALI_TUNNEL_MAGIC         0x4E544E4CU    /* 'NTNL' */
#define XRING_MALI_TUNNEL_PROBE         0xFFFFFFFFU

#define XRING_MALI_USER_VA_MIN          0x0000000000100000ULL /* 1 MiB guard */
#define XRING_MALI_USER_VA_MAX          0x0000FD0000000000ULL /* 253 TiB userspace VA */
#define XRING_MALI_KERN_GROUP_VA_BASE   0x0000FE0000000000ULL /* Kernel-owned group rings & fences */
#define XRING_MALI_KERN_TILER_VA_BASE   0x0000FE8000000000ULL /* Kernel-owned tiler heaps */
#define XRING_MALI_MAX_BO_BYTES         (256ULL * 1024ULL * 1024ULL)
#define XRING_MALI_GROUP_MAX_SUBQUEUES  4U
#define XRING_MALI_FENCE_TOKEN_BASE     0x00010000U
/* Mali CSF SYNC_SET64 writes a 16-byte sync64 object (seqno + error) and requires >=16-byte alignment;
 * space each subqueue's fence slot by 64 bytes (1 cache line) to satisfy hardware alignment and avoid false sharing. */
#define XRING_MALI_FENCE_SLOT_BYTES     64U
#define XRING_MALI_FENCE_SLOT_QWORDS    (XRING_MALI_FENCE_SLOT_BYTES / sizeof(uint64_t))

/* External method selectors (1-based, matching IOExternalMethodDispatch & NTNL tunnel table) */
enum {
    XRING_MALI_METHOD_QUERY_DEVICE_INFO   = 1U,
    XRING_MALI_METHOD_BO_ALLOC            = 2U,
    XRING_MALI_METHOD_BO_FREE             = 3U,
    XRING_MALI_METHOD_BO_CPU_MAP          = 4U,
    XRING_MALI_METHOD_BO_CPU_UNMAP        = 5U,
    XRING_MALI_METHOD_VM_MAP              = 6U,
    XRING_MALI_METHOD_VM_UNMAP            = 7U,
    XRING_MALI_METHOD_QUEUE_CREATE        = 8U,
    XRING_MALI_METHOD_QUEUE_DESTROY       = 9U,
    XRING_MALI_METHOD_SUBMIT_CS           = 10U,
    XRING_MALI_METHOD_WAIT_SYNC           = 11U,
    XRING_MALI_METHOD_GET_STATUS          = 12U,
    XRING_MALI_METHOD_BO_IMPORT           = 13U,
    XRING_MALI_METHOD_GROUP_CREATE        = 14U,
    XRING_MALI_METHOD_GROUP_DESTROY       = 15U,
    XRING_MALI_METHOD_GROUP_SUBMIT        = 16U,
    XRING_MALI_METHOD_GROUP_WAIT          = 17U,
    XRING_MALI_METHOD_GROUP_GET_STATE     = 18U,
    XRING_MALI_METHOD_TILER_HEAP_CREATE   = 19U,
    XRING_MALI_METHOD_TILER_HEAP_DESTROY  = 20U,
    XRING_MALI_METHOD_GET_TIMESTAMP       = 21U,
    XRING_MALI_METHOD_BO_CPU_SYNC         = 22U,
    XRING_MALI_METHOD_SCANOUT_WRITE_BEGIN = 23U,
    XRING_MALI_METHOD_SCANOUT_WRITE_END   = 24U,
    XRING_MALI_METHOD_MAX                 = 24U
};

/* Begin takes this command ID followed by its writable host aliases. End takes
 * the same ID after the command's actual completion. */
typedef struct {
    uint64_t command;
    uint32_t alias_count;
    uint32_t reserved;
} XringMaliAbiScanoutWriteBegin;

typedef struct {
    uint64_t command;
    uint32_t gpu_status;
    uint32_t reserved;
} XringMaliAbiScanoutWriteEnd;

/* Device info feature flags */
enum {
    XRING_MALI_DEV_FLAG_HW_LIVE           = (1U << 0),
    XRING_MALI_DEV_FLAG_MCU_READY         = (1U << 1),
    XRING_MALI_DEV_FLAG_NON_COHERENT      = (1U << 2),
    XRING_MALI_DEV_FLAG_HOST_IMPORT       = (1U << 3)
};

/* BO allocation / import flags */
enum {
    XRING_MALI_BO_FLAG_CONTIGUOUS         = (1U << 0),
    XRING_MALI_BO_FLAG_WRITE_COMBINE      = (1U << 1),
    XRING_MALI_BO_FLAG_EXEC               = (1U << 2),
    XRING_MALI_BO_FLAG_HOST_IMPORTED      = (1U << 3),
    XRING_MALI_BO_FLAGS_MASK              = 0x0FU
};

/* GPU VM mapping permission/cache flags */
enum {
    XRING_MALI_VM_FLAG_READ               = (1U << 0),
    XRING_MALI_VM_FLAG_WRITE              = (1U << 1),
    XRING_MALI_VM_FLAG_EXEC               = (1U << 2),
    XRING_MALI_VM_FLAG_NON_CACHEABLE      = (1U << 3),
    XRING_MALI_VM_FLAGS_MASK              = 0x0FU
};

/* Submit flags */
enum {
    XRING_MALI_SUBMIT_FLAG_WAIT_SYNC      = (1U << 0),
    XRING_MALI_SUBMIT_FLAGS_MASK          = 0x01U
};

/* Group state flags (matching DRM_PANTHOR_GROUP_STATE_*) */
enum {
    XRING_MALI_GROUP_STATE_OK             = 0U,
    XRING_MALI_GROUP_STATE_TIMEDOUT       = (1U << 0),
    XRING_MALI_GROUP_STATE_FATAL_FAULT    = (1U << 1)
};

/* BO CPU sync direction (for host-imported WB buffers on COHERENCY_NONE SoCs) */
enum {
    XRING_MALI_SYNC_TO_DEVICE             = 0U,
    XRING_MALI_SYNC_FROM_DEVICE           = 1U
};

typedef struct XringMaliAbiDeviceInfo {
    uint32_t abi_version;
    uint32_t gpu_id;
    uint32_t l2_features;
    uint32_t core_features;
    uint32_t tiler_features;
    uint32_t mem_features;
    uint32_t mmu_features;
    uint32_t as_present;
    uint32_t csf_id;
    uint32_t glb_version;
    uint32_t group_num;
    uint32_t group_stride;
    uint32_t stream_num;
    uint32_t coherency_mode;
    uint32_t va_bits;
    uint32_t pa_bits;
    uint64_t shader_present;
    uint64_t tiler_present;
    uint64_t l2_present;
    uint64_t va_start;
    uint64_t va_size;
    uint64_t max_bo_bytes;
    uint32_t flags;
    uint32_t coherency_features;
    uint64_t gpu_features;
    uint32_t thread_max_threads;
    uint32_t thread_max_workgroup_size;
    uint32_t thread_max_barrier_size;
    uint32_t thread_features;
    uint32_t texture_features[4];
    uint32_t cs_reg_count;
    uint32_t scoreboard_slot_count;
    uint32_t unpreserved_cs_reg_count;
    uint32_t max_subqueues;
    uint64_t timestamp_frequency;
} XringMaliAbiDeviceInfo;

typedef struct XringMaliAbiBoAlloc {
    uint64_t bytes;
    uint32_t flags;
    uint32_t align_log2; /* 12..21 */
} XringMaliAbiBoAlloc;

typedef struct XringMaliAbiBoAllocReply {
    uint64_t handle;
    uint64_t bytes;
} XringMaliAbiBoAllocReply;

typedef struct XringMaliAbiBoImport {
    uint64_t user_va;    /* Page-aligned userspace pointer in caller task */
    uint64_t bytes;      /* 4 KiB-aligned byte length */
    uint32_t flags;
    uint32_t reserved;
} XringMaliAbiBoImport;

typedef struct XringMaliAbiBoFree {
    uint64_t handle;
} XringMaliAbiBoFree;

typedef struct XringMaliAbiBoCpuMap {
    uint64_t handle;
} XringMaliAbiBoCpuMap;

typedef struct XringMaliAbiBoCpuMapReply {
    uint32_t token;     /* clientMemoryForType selector (1-based) */
    uint32_t reserved;
    uint64_t bytes;
} XringMaliAbiBoCpuMapReply;

typedef struct XringMaliAbiBoCpuUnmap {
    uint64_t handle;
    uint32_t token;
    uint32_t reserved;
} XringMaliAbiBoCpuUnmap;

typedef struct XringMaliAbiBoCpuSync {
    uint64_t handle;
    uint64_t offset;
    uint64_t size;
    uint32_t direction; /* XRING_MALI_SYNC_TO_DEVICE or XRING_MALI_SYNC_FROM_DEVICE */
    uint32_t reserved;
} XringMaliAbiBoCpuSync;

typedef struct XringMaliAbiVmMap {
    uint64_t handle;
    uint64_t gpu_va;
    uint64_t size;
    uint64_t bo_offset; /* Byte offset into BO (4 KiB-aligned) */
    uint32_t flags;
    uint32_t reserved;
} XringMaliAbiVmMap;

typedef struct XringMaliAbiVmMapReply {
    uint64_t gpu_va;
} XringMaliAbiVmMapReply;

typedef struct XringMaliAbiVmUnmap {
    uint64_t gpu_va;
    uint64_t size;
} XringMaliAbiVmUnmap;

typedef struct XringMaliAbiQueueCreate {
    uint32_t ring_bytes; /* 4096..65536, power of 2 */
    uint32_t priority;   /* 0..15 */
    uint64_t ring_gpu_va;
} XringMaliAbiQueueCreate;

typedef struct XringMaliAbiQueueCreateReply {
    uint64_t queue_id;
    uint32_t csg_slot;
    uint32_t cs_slot;
    uint32_t doorbell_nr;
    uint32_t as_nr;
} XringMaliAbiQueueCreateReply;

typedef struct XringMaliAbiQueueDestroy {
    uint64_t queue_id;
} XringMaliAbiQueueDestroy;

typedef struct XringMaliAbiSubmitCs {
    uint64_t queue_id;
    uint64_t cmd_gpu_va;
    uint64_t sync_gpu_va;
    uint64_t sync_expected;
    uint32_t cmd_bytes;  /* multiple of 8 bytes (64-bit CSF instructions) */
    uint32_t flags;
} XringMaliAbiSubmitCs;

typedef struct XringMaliAbiSubmitCsReply {
    uint64_t fence;
    uint64_t exec_us;
} XringMaliAbiSubmitCsReply;

typedef struct XringMaliAbiWaitSync {
    uint64_t fence;
    uint64_t timeout_ns;
} XringMaliAbiWaitSync;

typedef struct XringMaliAbiWaitSyncReply {
    uint64_t completed_fence;
} XringMaliAbiWaitSyncReply;

typedef struct XringMaliAbiStatus {
    uint64_t submissions;
    uint64_t completions;
    uint64_t faults;
    uint32_t mcu_status;
    uint32_t hw_ready;
} XringMaliAbiStatus;

typedef struct XringMaliAbiGroupCreate {
    uint32_t subqueue_count;     /* 1..XRING_MALI_GROUP_MAX_SUBQUEUES */
    uint32_t priority;           /* 0..15 */
    uint64_t compute_core_mask;
    uint64_t fragment_core_mask;
    uint64_t tiler_core_mask;
    uint32_t max_compute_cores;
    uint32_t max_fragment_cores;
    uint32_t max_tiler_cores;
    uint32_t ring_bytes;         /* 0 -> default 65536, else 4096..65536 power of 2 */
} XringMaliAbiGroupCreate;

typedef struct XringMaliAbiGroupCreateReply {
    uint64_t group_id;
    uint64_t fence_gpu_va;
    uint64_t fence_bytes;
    uint32_t fence_token;        /* clientMemoryForType selector for WC fence page */
    uint32_t subqueue_count;
} XringMaliAbiGroupCreateReply;

typedef struct XringMaliAbiGroupDestroy {
    uint64_t group_id;
} XringMaliAbiGroupDestroy;

typedef struct XringMaliAbiGroupSubmit {
    uint64_t group_id;
    uint64_t stream_addr;        /* Userspace CS GPU VA (8-byte aligned; 0 if stream_size==0) */
    uint32_t stream_size;        /* Bytes (multiple of 8; may be 0 for pure fence/flush submit) */
    uint32_t subqueue_idx;       /* 0..subqueue_count-1 */
    uint32_t latest_flush;       /* Latest flush ID for FLUSH_CACHE2 */
    uint32_t flags;              /* XRING_MALI_SUBMIT_FLAG_* */
} XringMaliAbiGroupSubmit;

typedef struct XringMaliAbiGroupSubmitReply {
    uint64_t fence;
    uint64_t exec_us;
} XringMaliAbiGroupSubmitReply;

typedef struct XringMaliAbiGroupWait {
    uint64_t group_id;
    uint64_t fence;
    uint64_t timeout_ns;
    uint32_t subqueue_idx;
    uint32_t reserved;
} XringMaliAbiGroupWait;

typedef struct XringMaliAbiGroupWaitReply {
    uint64_t completed_fence;
    uint32_t group_state;
    uint32_t reserved;
} XringMaliAbiGroupWaitReply;

typedef struct XringMaliAbiGroupGetState {
    uint64_t group_id;
} XringMaliAbiGroupGetState;

typedef struct XringMaliAbiGroupGetStateReply {
    uint32_t state;
    uint32_t fatal_queues;
} XringMaliAbiGroupGetStateReply;

typedef struct XringMaliAbiTilerHeapCreate {
    uint32_t chunk_size;         /* 128 KiB..8 MiB, 4 KiB-aligned */
    uint32_t initial_chunks;     /* >= 1 */
    uint32_t max_chunks;         /* >= initial_chunks */
    uint32_t target_in_flight;
} XringMaliAbiTilerHeapCreate;

typedef struct XringMaliAbiTilerHeapCreateReply {
    uint64_t handle;
    uint64_t tiler_heap_ctx_gpu_va;
    uint64_t first_heap_chunk_gpu_va;
} XringMaliAbiTilerHeapCreateReply;

typedef struct XringMaliAbiTilerHeapDestroy {
    uint64_t handle;
} XringMaliAbiTilerHeapDestroy;

typedef struct XringMaliAbiTimestampReply {
    uint64_t timestamp;
    uint32_t latest_flush;
    uint32_t reserved;
} XringMaliAbiTimestampReply;

#if defined(__cplusplus)
#define XRING_MALI_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define XRING_MALI_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#else
#define XRING_MALI_STATIC_ASSERT(cond, msg)
#endif

XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiDeviceInfo) == 184, "XringMaliAbiDeviceInfo size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiBoAlloc) == 16, "XringMaliAbiBoAlloc size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiBoAllocReply) == 16, "XringMaliAbiBoAllocReply size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiBoImport) == 24, "XringMaliAbiBoImport size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiBoFree) == 8, "XringMaliAbiBoFree size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiBoCpuMap) == 8, "XringMaliAbiBoCpuMap size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiBoCpuMapReply) == 16, "XringMaliAbiBoCpuMapReply size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiBoCpuUnmap) == 16, "XringMaliAbiBoCpuUnmap size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiBoCpuSync) == 32, "XringMaliAbiBoCpuSync size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiVmMap) == 40, "XringMaliAbiVmMap size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiVmMapReply) == 8, "XringMaliAbiVmMapReply size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiVmUnmap) == 16, "XringMaliAbiVmUnmap size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiQueueCreate) == 16, "XringMaliAbiQueueCreate size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiQueueCreateReply) == 24, "XringMaliAbiQueueCreateReply size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiQueueDestroy) == 8, "XringMaliAbiQueueDestroy size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiSubmitCs) == 40, "XringMaliAbiSubmitCs size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiSubmitCsReply) == 16, "XringMaliAbiSubmitCsReply size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiWaitSync) == 16, "XringMaliAbiWaitSync size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiWaitSyncReply) == 8, "XringMaliAbiWaitSyncReply size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiStatus) == 32, "XringMaliAbiStatus size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiGroupCreate) == 48, "XringMaliAbiGroupCreate size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiGroupCreateReply) == 32, "XringMaliAbiGroupCreateReply size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiGroupDestroy) == 8, "XringMaliAbiGroupDestroy size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiGroupSubmit) == 32, "XringMaliAbiGroupSubmit size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiGroupSubmitReply) == 16, "XringMaliAbiGroupSubmitReply size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiGroupWait) == 32, "XringMaliAbiGroupWait size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiGroupWaitReply) == 16, "XringMaliAbiGroupWaitReply size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiGroupGetState) == 8, "XringMaliAbiGroupGetState size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiGroupGetStateReply) == 8, "XringMaliAbiGroupGetStateReply size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiTilerHeapCreate) == 16, "XringMaliAbiTilerHeapCreate size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiTilerHeapCreateReply) == 24, "XringMaliAbiTilerHeapCreateReply size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiTilerHeapDestroy) == 8, "XringMaliAbiTilerHeapDestroy size");
XRING_MALI_STATIC_ASSERT(sizeof(XringMaliAbiTimestampReply) == 16, "XringMaliAbiTimestampReply size");

#ifdef __cplusplus
}
#endif

#endif /* XRING_MALI_CSF_ABI_H */
