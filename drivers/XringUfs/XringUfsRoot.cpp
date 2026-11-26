// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringUfsRoot — Dual-Boot D1 SHNGROOT v2 + VerifiedRoot RO provider AND
 * 6-layer range-fenced SHNGDATA persistent store for Xiaomi XRING O1 UFSHCI 4.0 LUN 2.
 *
 * Security & Safety Invariants:
 *   - XringUfsRootWindow (OS / SystemOS) is STRICTLY READ-ONLY: reportWriteProtection()
 *     ALWAYS returns true; any non-kIODirectionIn request immediately returns
 *     kIOReturnNotWritable and NEVER touches writeBlocks().
 *   - Discovers Dual-Boot D1 raw tail strictly above GPT #80 "userdata" via
 *     ShngRootCore.h (validates Primary GPT + Backup GPT CRC32 and rejects any
 *     partition overlap with [tail_first_lba .. last_usable_lba]).
 *   - Authenticates SHNGROOT v2 manifest SHA-256 and RSA-3072-SHA256 VerifiedRoot
 *     envelopes ("OS.vroot", "SystemOS.vroot") into VM_PROT_READ kernel memory.
 *   - Verifies EVERY 4 KiB root block via vr_verify_block() in a private non-DMA
 *     snapshot buffer before exposing any bytes to APFS / IOStorageFamily.
 *   - SHNGDATA writes are ONLY armed when xring-ufs-data=2 AND Primary GPT + Backup GPT +
 *     SHNGROOT 4 KiB SHA-256 verify intact; EVERY write is double-checked at BOTH
 *     ShngDataCore window translation AND SCSI WRITE(10) CDB construction against
 *     an immutable writeFence_ strictly inside [SHNGROOT_end + 4 MiB .. BackupGPT - 1 GiB].
 *   - NEVER accesses TrustZone-firewalled offset 0x0CC (UFS_SECURITY).
 */

#include "XringUfsRoot.h"
#include "ShngDataCore.h"
#include "ShngRootCore.h"
#include "verified_root.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <libkern/crypto/sha2.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>

extern "C" {
void kprintf(const char *fmt, ...);
extern const struct vr_crypto vr_xnu_crypto;
extern const uint8_t verified_root_key[VR_KEY_BYTES];
}

static_assert(sizeof(IOBlockStorageDevice) == 0x90, "24A446 IOBlockStorageDevice ABI size mismatch");

extern "C" {
volatile uint32_t xring_ufs_root_ready = 0;
volatile uint32_t xring_ufs_root_windows = 0;
volatile uint64_t xring_ufs_root_tail_lba = 0;
volatile uint64_t xring_ufs_root_tail_lbas = 0;
volatile uint64_t xring_ufs_root_verified_blocks = 0;
volatile uint64_t xring_ufs_root_read_requests = 0;
volatile uint64_t xring_ufs_root_read_failures = 0;
volatile uint32_t xring_ufs_root_integrity_failures = 0;
volatile uint64_t xring_ufs_root_write_rejects = 0;

volatile uint32_t xring_ufs_data_open_ok = 0;
volatile uint32_t xring_ufs_data_mode_active = 0;
volatile uint64_t xring_ufs_data_first_lba = 0;
volatile uint64_t xring_ufs_data_blocks = 0;
volatile uint64_t xring_ufs_data_reads = 0;
volatile uint64_t xring_ufs_data_writes_fua = 0;
volatile uint64_t xring_ufs_data_writes_cached = 0;
volatile uint64_t xring_ufs_data_syncs = 0;
volatile uint64_t xring_ufs_data_errors = 0;
volatile uint64_t xring_ufs_data_write_rejects = 0;
}

namespace {

constexpr uint32_t kRegCap       = 0x000u;
constexpr uint32_t kRegIs        = 0x020u;
constexpr uint32_t kRegHcs       = 0x030u;
constexpr uint32_t kRegHce       = 0x034u;
constexpr uint32_t kRegUtrlba    = 0x050u;
constexpr uint32_t kRegUtrlbau   = 0x054u;
constexpr uint32_t kRegUtrldbr   = 0x058u;
constexpr uint32_t kRegUtrlclr   = 0x05Cu;
constexpr uint32_t kRegUtrlrsr   = 0x060u;
constexpr uint32_t kRegUtrlcnr   = 0x064u;
constexpr uint32_t kRegConfig    = 0x300u;

constexpr uint32_t kCapAs64          = 1u << 24;
constexpr uint32_t kIsUtrcs          = 1u << 0;
constexpr uint32_t kHcsReadyMask     = 0x0Fu;
constexpr uint32_t kHcsUtrlrdy       = 1u << 1;

constexpr uint32_t kUtrdCmdTypeUfs   = 1u << 28;
constexpr uint32_t kUtrdNoData       = 0u << 25;
constexpr uint32_t kUtrdHostToDev    = 1u << 25; /* FENCED SHNGDATA WRITE ONLY */
constexpr uint32_t kUtrdDevToHost    = 2u << 25; /* READ */
constexpr uint32_t kUtrdInterrupt    = 1u << 24;
constexpr uint32_t kOcsSuccess       = 0x00u;
constexpr uint32_t kOcsInvalid       = 0x0Fu;

constexpr uint8_t kUpiuNopOut        = 0x00u;
constexpr uint8_t kUpiuCommand       = 0x01u;
constexpr uint8_t kUpiuNopIn         = 0x20u;
constexpr uint8_t kUpiuResponse      = 0x21u;
constexpr uint8_t kUpiuFlagRead      = 0x40u;
constexpr uint8_t kUpiuFlagWrite     = 0x20u;

constexpr uint8_t kScsiRead10        = 0x28u;
constexpr uint8_t kScsiServiceAction = 0x9Eu;
constexpr uint8_t kSaReadCapacity16  = 0x10u;

constexpr uint32_t kUcdReqOffset     = 0x000u;
constexpr uint32_t kUcdRspOffset     = 0x200u;
constexpr uint32_t kUcdRspBytes      = 0x200u;
constexpr uint32_t kUcdPrdtOffset    = 0x400u;

constexpr uint8_t  kPrimaryLun       = 2u;
/* 64 * 4 KiB = 256 KiB fits in one UFSHCI PRDT entry (max 256 KiB = 0x40000). */
constexpr uint32_t kMaxChunkBlocks   = SHNG_DATA_MAX_CHUNK_LBAS;
constexpr size_t   kDataBufBytes     = kMaxChunkBlocks * 4096u;

struct UtrdSlot {
    uint32_t dw[8];
};
struct PrdtEntry {
    uint32_t baseLo;
    uint32_t baseHi;
    uint32_t reserved;
    uint32_t byteCountMinus1;
};
static_assert(sizeof(UtrdSlot) == 32 && sizeof(PrdtEntry) == 16, "UFSHCI wire sizes");

inline void cleanToMemory(const void *start, size_t length)
{
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uintptr_t line = static_cast<uintptr_t>(4u) << ((ctr >> 16) & 15u);
    if (line < 16u) line = 64u;
    uintptr_t addr = reinterpret_cast<uintptr_t>(start) & ~(line - 1u);
    uintptr_t end = reinterpret_cast<uintptr_t>(start) + length;
    for (; addr < end; addr += line) {
        __asm__ volatile("dc civac, %0" :: "r"(addr) : "memory");
    }
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}

inline uint32_t readBe32(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |  static_cast<uint32_t>(p[3]);
}
inline uint64_t readBe64(const uint8_t *p)
{
    return (static_cast<uint64_t>(readBe32(p)) << 32) | readBe32(p + 4);
}
inline void writeBe32(uint8_t *p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v >> 24); p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);  p[3] = static_cast<uint8_t>(v);
}

int kernelSha256(const void *data, size_t len, uint8_t out[32])
{
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, data, len);
    SHA256_Final(out, &ctx);
    return 0;
}

bool lookupUfshcCtrlRegion(uint64_t *ctrlPa, uint64_t *ctrlSz)
{
    IORegistryEntry *soc = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    IORegistryEntry *ufs = IORegistryEntry::fromPath("/arm-io/ufshc", gIODTPlane);
    if (!soc || !ufs) {
        if (soc) soc->release();
        if (ufs) ufs->release();
        return false;
    }
    OSData *ranges = OSDynamicCast(OSData, soc->getProperty("ranges"));
    OSData *reg = OSDynamicCast(OSData, ufs->getProperty("reg"));
    OSData *compat = OSDynamicCast(OSData, ufs->getProperty("compatible"));

    uint64_t bus[3] = {};
    uint64_t regions[6] = {};
    bool valid = (ranges != nullptr) && (ranges->getLength() == sizeof(bus)) &&
                 (reg != nullptr) && (reg->getLength() >= 2u * sizeof(uint64_t)) &&
                 (compat != nullptr) && (compat->getLength() >= 10u) &&
                 (memcmp(compat->getBytesNoCopy(), "xring,ufs", 10u) == 0);
    if (valid) {
        memcpy(bus, ranges->getBytesNoCopy(), sizeof(bus));
        size_t copyLen = reg->getLength();
        if (copyLen > sizeof(regions)) copyLen = sizeof(regions);
        memcpy(regions, reg->getBytesNoCopy(), copyLen);
    }
    soc->release();
    ufs->release();
    if (!valid) return false;
    uint64_t off = regions[0], sz = regions[1];
    if (off < bus[0] || (off - bus[0]) > bus[2] || sz < 0x400u || sz > bus[2] - (off - bus[0])) {
        return false;
    }
    *ctrlPa = bus[1] + (off - bus[0]);
    *ctrlSz = sz;
    return true;
}

class XringUfsTransport {
    IOLock *lock_ = nullptr;
    IOMemoryDescriptor *ctrlDesc_ = nullptr;
    IOMemoryMap *ctrlMap_ = nullptr;
    IOBufferMemoryDescriptor *utrlBuf_ = nullptr;
    IOBufferMemoryDescriptor *ucdBuf_ = nullptr;
    IOBufferMemoryDescriptor *dataBuf_ = nullptr;

    uintptr_t ctrlBase_ = 0;
    uint8_t *utrlVa_ = nullptr;
    uint8_t *ucdVa_ = nullptr;
    uint8_t *dataVa_ = nullptr;
    uint64_t utrlPa_ = 0;
    uint64_t ucdPa_ = 0;
    uint64_t dataPa_ = 0;

    uint32_t origUtrlba_ = 0;
    uint32_t origUtrlbau_ = 0;
    uint32_t origUtrlrsr_ = 0;
    uint32_t maxChunkBlocks_ = kMaxChunkBlocks;
    bool adopted_ = false;
    bool online_ = false;
    uint8_t nextTag_ = 1u;
    uint32_t blockSize_ = 0;
    uint64_t lastLba_ = 0;

    /* Immutable once armed for SHNGDATA (xring-ufs-data=2 only). */
    ShngWriteGuard writeFence_ = {};
    bool writeFenceArmed_ = false;

    static inline uint16_t readBe16(const uint8_t *p) {
        return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
    }
    uint32_t read32(uint32_t off) const {
        if (off == 0x0CCu) return 0xDEAD00CCu;
        uint32_t v = *reinterpret_cast<volatile uint32_t *>(ctrlBase_ + off);
        __asm__ volatile("dsb ld" ::: "memory");
        return v;
    }
    void write32(uint32_t off, uint32_t val) const {
        if (off == 0x0CCu) return;
        __asm__ volatile("dsb st" ::: "memory");
        *reinterpret_cast<volatile uint32_t *>(ctrlBase_ + off) = val;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    bool pollMask(uint32_t off, uint32_t mask, uint32_t expected, uint32_t timeoutMs, uint32_t stepUs) const {
        uint64_t deadline = 0;
        clock_interval_to_deadline(timeoutMs, kMillisecondScale, &deadline);
        while (true) {
            if ((read32(off) & mask) == expected) return true;
            if (mach_absolute_time() >= deadline) return false;
            IODelay(stepUs);
        }
    }
    uint8_t allocTag() {
        uint8_t t = nextTag_++;
        if (nextTag_ == 0u) nextTag_ = 1u;
        return t;
    }
    bool adoptLocked() {
        origUtrlba_ = read32(kRegUtrlba);
        origUtrlbau_ = read32(kRegUtrlbau);
        origUtrlrsr_ = read32(kRegUtrlrsr);
        if (origUtrlrsr_ & 1u) {
            write32(kRegUtrlrsr, 0u);
            if (!pollMask(kRegUtrlrsr, 1u, 0u, 50, 10)) return false;
        }
        write32(kRegUtrlcnr, 0xFFFFFFFFu);
        uint32_t is = read32(kRegIs);
        if (is != 0u) {
            write32(kRegIs, is);
        }
        write32(kRegUtrlba, static_cast<uint32_t>(utrlPa_ & 0xFFFFFFFFULL));
        write32(kRegUtrlbau, static_cast<uint32_t>(utrlPa_ >> 32));
        write32(kRegUtrlrsr, 1u);
        if (!pollMask(kRegUtrlrsr, 1u, 1u, 50, 10) || !pollMask(kRegHcs, kHcsUtrlrdy, kHcsUtrlrdy, 50, 10)) {
            return false;
        }
        adopted_ = true;
        return true;
    }
    bool submitSlot0Locked(uint32_t ddir, uint16_t prdtCount, uint32_t timeoutMs) {
        auto *utrd = reinterpret_cast<UtrdSlot *>(utrlVa_);
        bzero(utrd, sizeof(*utrd));
        utrd->dw[0] = kUtrdCmdTypeUfs | ddir | kUtrdInterrupt;
        utrd->dw[2] = kOcsInvalid;
        utrd->dw[4] = static_cast<uint32_t>(ucdPa_ & 0xFFFFFFFFULL);
        utrd->dw[5] = static_cast<uint32_t>(ucdPa_ >> 32);
        /* UFSHCI 4.0 (JESD223E): DW6 = RUO[31:16] | RUL[15:0]; DW7 = PRDTO[31:16] | PRDTL[15:0] */
        utrd->dw[6] = ((kUcdRspOffset / 4u) << 16) | (kUcdRspBytes / 4u);
        utrd->dw[7] = ((kUcdPrdtOffset / 4u) << 16) | static_cast<uint32_t>(prdtCount);
        cleanToMemory(ucdVa_, 2048u);
        cleanToMemory(utrlVa_, 64u);
        write32(kRegIs, kIsUtrcs);
        write32(kRegUtrlcnr, 1u);
        write32(kRegUtrldbr, 1u);
        if (!pollMask(kRegUtrldbr, 1u, 0u, timeoutMs, 5)) {
            kprintf("[XRING_UFS_ROOT] TIMEOUT slot0: ddir=0x%x dbr=0x%x cnr=0x%x is=0x%x hcs=0x%x\n",
                    ddir, read32(kRegUtrldbr), read32(kRegUtrlcnr), read32(kRegIs), read32(kRegHcs));
            write32(kRegUtrlclr, ~1u);
            (void)pollMask(kRegUtrldbr, 1u, 0u, 50, 10);
            return false;
        }
        write32(kRegUtrlcnr, 1u);
        write32(kRegIs, kIsUtrcs);
        cleanToMemory(utrlVa_, 64u);
        cleanToMemory(ucdVa_, 2048u);
        uint32_t ocs = utrd->dw[2] & 0xFFu;
        if (ocs != kOcsSuccess) {
            kprintf("[XRING_UFS_ROOT] OCS FAIL: ddir=0x%x ocs=0x%x\n", ddir, ocs);
            return false;
        }
        return true;
    }
    bool nopOutLocked() {
        bzero(ucdVa_, 2048u);
        uint8_t *req = ucdVa_ + kUcdReqOffset;
        uint8_t tag = allocTag();
        req[0] = kUpiuNopOut;
        req[3] = tag;
        if (!submitSlot0Locked(kUtrdNoData, 0u, 250)) return false;
        const uint8_t *rsp = ucdVa_ + kUcdRspOffset;
        return (rsp[0] & 0x3Fu) == kUpiuNopIn && rsp[3] == tag && rsp[6] == 0u;
    }
    bool scsiXferLocked(uint32_t ddir,
                        uint8_t upiuFlags,
                        const uint8_t *cdb,
                        size_t cdbLen,
                        uint32_t xferBytes,
                        uint32_t timeoutMs)
    {
        if (ddir == kUtrdNoData) {
            if (xferBytes != 0u || upiuFlags != 0u) return false;
        } else {
            if (xferBytes == 0u || xferBytes > maxChunkBlocks_ * 4096u || (xferBytes & 3u) != 0u) {
                return false;
            }
        }
        for (unsigned attempt = 0u; attempt < 3u; ++attempt) {
            bzero(ucdVa_, 2048u);
            uint8_t *req = ucdVa_ + kUcdReqOffset;
            uint8_t tag = allocTag();
            req[0] = kUpiuCommand;
            req[1] = upiuFlags;
            req[2] = kPrimaryLun;
            req[3] = tag;
            writeBe32(req + 12, xferBytes);
            memcpy(req + 16, cdb, cdbLen);

            uint16_t prdtCount = 0u;
            if (xferBytes > 0u) {
                auto *prdt = reinterpret_cast<PrdtEntry *>(ucdVa_ + kUcdPrdtOffset);
                prdt[0].baseLo = static_cast<uint32_t>(dataPa_ & 0xFFFFFFFFULL);
                prdt[0].baseHi = static_cast<uint32_t>(dataPa_ >> 32);
                prdt[0].reserved = 0u;
                prdt[0].byteCountMinus1 = (xferBytes - 1u) & 0x3FFFFu;
                prdtCount = 1u;
                cleanToMemory(dataVa_, xferBytes);
            }

            if (!submitSlot0Locked(ddir, prdtCount, timeoutMs)) return false;
            if (ddir == kUtrdDevToHost && xferBytes > 0u) {
                cleanToMemory(dataVa_, xferBytes);
            }

            const uint8_t *rsp = ucdVa_ + kUcdRspOffset;
            uint8_t rspTxn = rsp[0] & 0x3Fu;
            uint8_t rspCode = rsp[6];
            uint8_t scsiStatus = rsp[7];
            if (rspTxn == kUpiuResponse && rspCode == 0u && scsiStatus == 0x00u) {
                return true;
            }
            if (rspTxn == kUpiuResponse && rspCode == 0u && scsiStatus == 0x02u) {
                uint16_t senseLen = readBe16(rsp + 32);
                uint8_t senseKey = (senseLen >= 14u) ? (rsp[34 + 2] & 0x0Fu) : 0u;
                uint8_t asc = (senseLen >= 14u) ? rsp[34 + 12] : 0u;
                uint8_t ascq = (senseLen >= 14u) ? rsp[34 + 13] : 0u;
                if (senseKey == 0x06u && attempt < 2u) {
                    kprintf("[XRING_UFS_ROOT] lun%u cdb=0x%02x UNIT_ATTENTION (asc=0x%02x/%02x), retrying\n",
                            kPrimaryLun, cdb[0], asc, ascq);
                    continue;
                }
                kprintf("[XRING_UFS_ROOT] scsi cdb=0x%02x CHECK_COND: sk=0x%x asc=0x%02x ascq=0x%02x\n",
                        cdb[0], senseKey, asc, ascq);
                return false;
            }
            kprintf("[XRING_UFS_ROOT] scsi cdb=0x%02x fail: txn=0x%02x rsp=0x%02x st=0x%02x\n",
                    cdb[0], rspTxn, rspCode, scsiStatus);
            return false;
        }
        return false;
    }

public:
    uint64_t lastLba() const { return lastLba_; }
    uint32_t blockSize() const { return blockSize_; }
    bool isOnline() const { return online_; }

    bool open() {
        uint64_t ctrlPa = 0, ctrlSz = 0;
        if (!lookupUfshcCtrlRegion(&ctrlPa, &ctrlSz)) {
            kprintf("[XRING_UFS_ROOT] skip: /arm-io/ufshc absent\n");
            return false;
        }
        lock_ = IOLockAlloc();
        ctrlDesc_ = IOMemoryDescriptor::withPhysicalAddress(ctrlPa, ctrlSz, kIODirectionInOut);
        if (!lock_ || !ctrlDesc_) return false;
        ctrlMap_ = ctrlDesc_->map(kIOMapAnywhere | kIOMapInhibitCache);
        if (!ctrlMap_) return false;
        ctrlBase_ = static_cast<uintptr_t>(ctrlMap_->getVirtualAddress());

        uint32_t cap = read32(kRegCap), hce = read32(kRegHce), hcs = read32(kRegHcs);
        uint32_t cfg = read32(kRegConfig), dbr = read32(kRegUtrldbr);
        if ((cap & kCapAs64) == 0u || (hce & 1u) == 0u || (hcs & kHcsReadyMask) != kHcsReadyMask ||
            (cfg & 1u) != 0u || dbr != 0u) {
            kprintf("[XRING_UFS_ROOT] FAIL: handoff cap=0x%x hce=0x%x hcs=0x%x cfg=0x%x dbr=0x%x\n",
                    cap, hce, hcs, cfg, dbr);
            return false;
        }

        constexpr IOOptionBits kDmaOpts = static_cast<IOOptionBits>(kIODirectionInOut) |
                                          static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                                          static_cast<IOOptionBits>(kIOMapWriteCombineCache);
        utrlBuf_ = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kDmaOpts, 4096u, 4096u);
        ucdBuf_  = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kDmaOpts, 4096u, 4096u);
        if (!utrlBuf_ || !ucdBuf_) return false;
        static constexpr uint32_t kTryBlks[3] = {kMaxChunkBlocks, 16u, 4u};
        IOByteCount s0 = 0, s1 = 0, s2 = 0;
        utrlPa_ = utrlBuf_->getPhysicalSegment(0, &s0);
        ucdPa_  = ucdBuf_->getPhysicalSegment(0, &s1);
        utrlVa_ = static_cast<uint8_t *>(utrlBuf_->getBytesNoCopy());
        ucdVa_  = static_cast<uint8_t *>(ucdBuf_->getBytesNoCopy());
        if (!utrlPa_ || !ucdPa_ || s0 < 4096u || s1 < 4096u) return false;
        for (uint32_t tryBlks : kTryBlks) {
            size_t tryBytes = static_cast<size_t>(tryBlks) * 4096u;
            IOBufferMemoryDescriptor *cand = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kDmaOpts, tryBytes, 4096u);
            if (!cand) continue;
            s2 = 0;
            uint64_t pa = cand->getPhysicalSegment(0, &s2);
            if (pa && s2 >= tryBytes && (pa & 0xFFFu) == 0u) {
                dataBuf_ = cand;
                dataPa_ = pa;
                dataVa_ = static_cast<uint8_t *>(cand->getBytesNoCopy());
                maxChunkBlocks_ = tryBlks;
                break;
            }
            cand->release();
        }
        if (!dataBuf_ || !dataPa_ || !dataVa_) return false;
        size_t dataBytes = static_cast<size_t>(maxChunkBlocks_) * 4096u;
        bzero(utrlVa_, 4096u); bzero(ucdVa_, 4096u); bzero(dataVa_, dataBytes);
        cleanToMemory(utrlVa_, 4096u); cleanToMemory(ucdVa_, 4096u); cleanToMemory(dataVa_, dataBytes);
        kprintf("[XRING_UFS_ROOT] dma ready: chunk=%u blks (%zu KiB) utrl=0x%llx ucd=0x%llx data=0x%llx\n",
                maxChunkBlocks_, dataBytes >> 10,
                static_cast<unsigned long long>(utrlPa_),
                static_cast<unsigned long long>(ucdPa_),
                static_cast<unsigned long long>(dataPa_));

        IOLockLock(lock_);
        bool ok = adoptLocked() && nopOutLocked();
        if (ok) {
            uint8_t rc16[16] = {};
            rc16[0] = kScsiServiceAction;
            rc16[1] = kSaReadCapacity16;
            writeBe32(rc16 + 10, 32u);
            ok = scsiXferLocked(kUtrdDevToHost, kUpiuFlagRead, rc16, 16u, 32u, 1500u);
            if (ok) {
                lastLba_ = readBe64(dataVa_);
                blockSize_ = readBe32(dataVa_ + 8);
            }
        }
        online_ = ok && blockSize_ == 4096u && lastLba_ >= 8ULL && lastLba_ <= 0xFFFFFFFFULL;
        IOLockUnlock(lock_);
        return online_;
    }

    bool armWriteFence(const ShngWriteGuard &fence) {
        if (!online_) return false;
        if (fence.write_min_lba <= fence.userdata_last_lba ||
            fence.write_min_lba > fence.write_max_lba ||
            fence.write_max_lba >= lastLba_) {
            return false;
        }
        IOLockLock(lock_);
        if (writeFenceArmed_) {
            bool same = (writeFence_.userdata_last_lba == fence.userdata_last_lba &&
                         writeFence_.write_min_lba == fence.write_min_lba &&
                         writeFence_.write_max_lba == fence.write_max_lba);
            IOLockUnlock(lock_);
            return same;
        }
        writeFence_ = fence;
        __atomic_store_n(&writeFenceArmed_, true, __ATOMIC_RELEASE);
        IOLockUnlock(lock_);
        return true;
    }

    bool readBlocks(uint64_t lba, uint64_t nblks, void *dst) {
        if (!online_ || !dst || nblks == 0ULL || lba > lastLba_ || nblks > (lastLba_ - lba + 1ULL)) {
            return false;
        }
        uint8_t *out = static_cast<uint8_t *>(dst);
        IOLockLock(lock_);
        bool ok = true;
        uint64_t cur = lba, rem = nblks;
        while (rem > 0ULL) {
            uint16_t chunk = static_cast<uint16_t>(rem > maxChunkBlocks_ ? maxChunkBlocks_ : rem);
            uint8_t cdb[10] = {};
            cdb[0] = kScsiRead10;
            writeBe32(cdb + 2, static_cast<uint32_t>(cur));
            cdb[7] = static_cast<uint8_t>(chunk >> 8);
            cdb[8] = static_cast<uint8_t>(chunk & 0xFFu);
            uint32_t xfer = static_cast<uint32_t>(chunk) * 4096u;
            if (!scsiXferLocked(kUtrdDevToHost, kUpiuFlagRead, cdb, 10u, xfer, 1500u)) {
                ok = false;
                break;
            }
            memcpy(out, dataVa_, xfer);
            out += xfer;
            cur += chunk;
            rem -= chunk;
        }
        IOLockUnlock(lock_);
        return ok;
    }

    bool writeBlocks(uint64_t lba, uint64_t nblks, const void *src, bool fua) {
        if (!online_ || !__atomic_load_n(&writeFenceArmed_, __ATOMIC_ACQUIRE) ||
            !src || nblks == 0ULL || !shng_write_allowed(&writeFence_, lba, nblks)) {
            __atomic_fetch_add(&xring_ufs_data_write_rejects, 1ULL, __ATOMIC_RELAXED);
            kprintf("[XRING_UFS_DATA] BLOCKED WRITE lba=%llu nblks=%llu armed=%u fence=[%llu..%llu]\n",
                    static_cast<unsigned long long>(lba),
                    static_cast<unsigned long long>(nblks),
                    writeFenceArmed_ ? 1u : 0u,
                    static_cast<unsigned long long>(writeFence_.write_min_lba),
                    static_cast<unsigned long long>(writeFence_.write_max_lba));
            return false;
        }
        const uint8_t *in = static_cast<const uint8_t *>(src);
        IOLockLock(lock_);
        bool ok = true;
        uint64_t cur = lba, rem = nblks;
        while (rem > 0ULL) {
            uint16_t chunk = static_cast<uint16_t>(rem > maxChunkBlocks_ ? maxChunkBlocks_ : rem);
            uint8_t cdb[10] = {};
            if (shng_build_scsi_write10_cdb(&writeFence_, cur, chunk, fua, cdb) != SHNG_OK) {
                __atomic_fetch_add(&xring_ufs_data_write_rejects, 1ULL, __ATOMIC_RELAXED);
                kprintf("[XRING_UFS_DATA] BLOCKED CHUNK CDB lba=%llu chunk=%u\n",
                        static_cast<unsigned long long>(cur), chunk);
                ok = false;
                break;
            }
            uint32_t xfer = static_cast<uint32_t>(chunk) * 4096u;
            memcpy(dataVa_, in, xfer);
            if (!scsiXferLocked(kUtrdHostToDev, kUpiuFlagWrite, cdb, 10u, xfer, 3000u)) {
                ok = false;
                break;
            }
            in += xfer;
            cur += chunk;
            rem -= chunk;
        }
        IOLockUnlock(lock_);
        return ok;
    }

    bool syncCache() {
        if (!online_) return false;
        uint8_t cdb[10] = {};
        shng_build_scsi_sync_cache10_cdb(cdb);
        IOLockLock(lock_);
        bool ok = scsiXferLocked(kUtrdNoData, 0u, cdb, 10u, 0u, 5000u);
        IOLockUnlock(lock_);
        return ok;
    }
};

XringUfsTransport gTransport;
ShngTailRegion gTail = {};
ShngManifest gManifest = {};
uint8_t gShngRootHdrSha256[32] = {};
bool gBackupGptVerified = false;
ShngDataWindow gDataWin = {};

} // namespace

class XringUfsRootWindow final : public IOBlockStorageDevice {
    OSDeclareDefaultStructors(XringUfsRootWindow)

    XringUfsTransport *transport_ = nullptr;
    uint64_t ufsBaseLba_ = 0;
    uint64_t windowBytes_ = 0;
    uint64_t sectors512_ = 0;
    struct vr_view verified_ = {};
    vm_offset_t manifestAddr_ = 0;
    vm_size_t manifestAllocBytes_ = 0;
    uint8_t *snapBuf_ = nullptr;
    IOLock *snapLock_ = nullptr;
    bool online_ = false;
    char winName_[32] = {};
    char info_[64] = {};

public:
    bool configure(XringUfsTransport *transport,
                   const char *name,
                   uint64_t ufsBaseLba,
                   uint64_t windowBytes,
                   vm_offset_t manifestRoAddr,
                   vm_size_t manifestAllocBytes,
                   const struct vr_view &view)
    {
        transport_ = transport;
        ufsBaseLba_ = ufsBaseLba;
        windowBytes_ = windowBytes;
        sectors512_ = windowBytes / 512ULL;
        manifestAddr_ = manifestRoAddr;
        manifestAllocBytes_ = manifestAllocBytes;
        verified_ = view;
        strlcpy(winName_, name, sizeof(winName_));
        snprintf(info_, sizeof(info_), "XRING O1 UFS D1 SHNGROOT RO (%s)", winName_);
        snapLock_ = IOLockAlloc();
        snapBuf_ = static_cast<uint8_t *>(IOMallocData(kDataBufBytes));
        if (!snapLock_ || !snapBuf_) return false;
        online_ = true;
        return true;
    }

    bool authenticatesVolume(const char *uuid, uint8_t *manifestDigest) const
    {
        if (!uuid || !online_ || !manifestAddr_ || !verified_.hashes) return false;
        static const char hex[] = "0123456789ABCDEF";
        char expected[37];
        unsigned at = 0;
        for (unsigned i = 0; i < 16; ++i) {
            if (i == 4 || i == 6 || i == 8 || i == 10) expected[at++] = '-';
            expected[at++] = hex[verified_.volume_uuid[i] >> 4];
            expected[at++] = hex[verified_.volume_uuid[i] & 15u];
        }
        expected[at] = '\0';
        if (strcmp(uuid, expected) != 0) return false;
        if (manifestDigest) {
            const uint64_t bytes = VR_HEADER_BYTES + VR_SIGNATURE_BYTES + verified_.block_count * 32ULL;
            SHA384_CTX ctx;
            SHA384_Init(&ctx);
            SHA384_Update(&ctx, reinterpret_cast<const void *>(manifestAddr_), bytes);
            SHA384_Final(manifestDigest, &ctx);
        }
        return true;
    }

    bool start(IOService *provider) override
    {
        if (!IOBlockStorageDevice::start(provider) || !online_) return false;
        setName(winName_);
        OSDictionary *devChars = OSDictionary::withCapacity(1);
        OSString *ssd = OSString::withCString(kIOPropertyMediumTypeSolidStateKey);
        if (devChars && ssd && devChars->setObject(kIOPropertyMediumTypeKey, ssd)) {
            setProperty(kIOPropertyDeviceCharacteristicsKey, devChars);
        }
        OSSafeReleaseNULL(ssd);
        OSSafeReleaseNULL(devChars);
        registerService();
        return true;
    }

    void free() override
    {
        if (snapBuf_) { IOFreeData(snapBuf_, kDataBufBytes); snapBuf_ = nullptr; }
        if (snapLock_) { IOLockFree(snapLock_); snapLock_ = nullptr; }
        IOBlockStorageDevice::free();
    }

    IOReturn doEjectMedia() override { return kIOReturnUnsupported; }
    IOReturn doFormatMedia(UInt64) override { return kIOReturnNotWritable; }
    UInt32 doGetFormatCapacities(UInt64 *, UInt32) const override { return 0; }
    char *getVendorString() override { return const_cast<char *>("XRING"); }
    char *getProductString() override { return winName_; }
    char *getRevisionString() override { return const_cast<char *>("1.0"); }
    char *getAdditionalDeviceInfoString() override { return info_; }
    IOReturn reportBlockSize(UInt64 *v) override { if (!v) return kIOReturnBadArgument; *v = 512ULL; return kIOReturnSuccess; }
    IOReturn reportEjectability(bool *v) override { if (!v) return kIOReturnBadArgument; *v = false; return kIOReturnSuccess; }
    IOReturn reportMaxValidBlock(UInt64 *v) override { if (!v) return kIOReturnBadArgument; *v = sectors512_ ? (sectors512_ - 1ULL) : 0ULL; return kIOReturnSuccess; }
    IOReturn reportMediaState(bool *p, bool *c) override { if (p) *p = online_; if (c) *c = false; return kIOReturnSuccess; }
    IOReturn reportRemovability(bool *v) override { if (!v) return kIOReturnBadArgument; *v = false; return kIOReturnSuccess; }
    IOReturn reportWriteProtection(bool *v) override { if (!v) return kIOReturnBadArgument; *v = true; return kIOReturnSuccess; }
    IOReturn getWriteCacheState(bool *v) override { if (!v) return kIOReturnBadArgument; *v = false; return kIOReturnSuccess; }
    IOReturn setWriteCacheState(bool) override { return kIOReturnNotWritable; }
    IOReturn doSynchronizeCache() override { return kIOReturnSuccess; }
    IOReturn doSynchronize(UInt64, UInt64, IOStorageSynchronizeOptions) override { return kIOReturnSuccess; }
    IOReturn doUnmap(IOBlockStorageDeviceExtent *, UInt32, IOStorageUnmapOptions) override { return kIOReturnNotWritable; }

    IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer,
                              UInt64 block,
                              UInt64 nblks,
                              IOStorageAttributes *,
                              IOStorageCompletion *completion) override
    {
        if (!buffer || !completion || !completion->action) return kIOReturnBadArgument;
        if (buffer->getDirection() != kIODirectionIn) {
            __atomic_fetch_add(&xring_ufs_root_write_rejects, 1ULL, __ATOMIC_RELAXED);
            return kIOReturnNotWritable;
        }
        if (!online_ || !transport_ || nblks == 0ULL || block >= sectors512_ || nblks > (sectors512_ - block)) {
            return kIOReturnBadArgument;
        }
        const uint64_t totalBytes = nblks * 512ULL;
        if (buffer->getLength() < totalBytes) return kIOReturnBadArgument;

        __atomic_fetch_add(&xring_ufs_root_read_requests, 1ULL, __ATOMIC_RELAXED);

        uint64_t bytePos = block * 512ULL;
        uint64_t remBytes = totalBytes;
        uint64_t outOff = 0ULL;
        IOReturn status = kIOReturnSuccess;

        IOLockLock(snapLock_);
        while (remBytes > 0ULL) {
            uint64_t firstBlk4k = bytePos / 4096ULL;
            uint32_t leadOff = static_cast<uint32_t>(bytePos % 4096ULL);
            uint64_t maxCopyBytes = (kMaxChunkBlocks * 4096ULL) - leadOff;
            uint64_t copyNow = remBytes < maxCopyBytes ? remBytes : maxCopyBytes;
            uint32_t needBlk4k = static_cast<uint32_t>((leadOff + copyNow + 4095ULL) / 4096ULL);

            if (!transport_->readBlocks(ufsBaseLba_ + firstBlk4k, needBlk4k, snapBuf_)) {
                __atomic_fetch_add(&xring_ufs_root_read_failures, 1ULL, __ATOMIC_RELAXED);
                status = kIOReturnIOError;
                break;
            }
            for (uint32_t i = 0; i < needBlk4k; ++i) {
                uint64_t bIdx = firstBlk4k + i;
                uint64_t bOff = bIdx * 4096ULL;
                size_t validLen = (windowBytes_ - bOff < 4096ULL) ? static_cast<size_t>(windowBytes_ - bOff) : 4096u;
                if (vr_verify_block(&verified_, bIdx, snapBuf_ + static_cast<size_t>(i) * 4096u, validLen, &vr_xnu_crypto) != VR_OK) {
                    __atomic_fetch_add(&xring_ufs_root_integrity_failures, 1u, __ATOMIC_RELAXED);
                    status = kIOReturnIOError;
                    break;
                }
                __atomic_fetch_add(&xring_ufs_root_verified_blocks, 1ULL, __ATOMIC_RELAXED);
            }
            if (status != kIOReturnSuccess) break;

            if (buffer->writeBytes(outOff, snapBuf_ + leadOff, copyNow) != copyNow) {
                __atomic_fetch_add(&xring_ufs_root_read_failures, 1ULL, __ATOMIC_RELAXED);
                status = kIOReturnUnderrun;
                break;
            }
            bytePos += copyNow;
            outOff += copyNow;
            remBytes -= copyNow;
        }
        IOLockUnlock(snapLock_);

        completion->action(completion->target, completion->parameter, status, status == kIOReturnSuccess ? totalBytes : 0ULL);
        return kIOReturnSuccess;
    }
};

OSDefineMetaClassAndStructors(XringUfsRootWindow, IOBlockStorageDevice)

namespace {

bool loadAndOpenVrootObject(const ShngEntry *obj, vm_offset_t *roAddrOut, vm_size_t *allocOut, struct vr_view *viewOut)
{
    if (!obj || obj->size < (VR_HEADER_BYTES + VR_SIGNATURE_BYTES) || obj->size > (128ULL << 20)) {
        return false;
    }
    vm_size_t allocSz = static_cast<vm_size_t>((obj->size + 4095ULL) & ~4095ULL);
    vm_offset_t addr = 0;
    if (kmem_alloc(kernel_map, &addr, allocSz,
                   static_cast<kma_flags_t>(KMA_KOBJECT | KMA_DATA), VM_KERN_MEMORY_SECURITY) != KERN_SUCCESS || !addr) {
        return false;
    }
    uint64_t objLba = gTail.tail_first_lba + (obj->offset / SHNG_LBA_BYTES);
    uint64_t objBlks = allocSz / SHNG_LBA_BYTES;
    if (!gTransport.readBlocks(objLba, objBlks, reinterpret_cast<void *>(addr))) {
        kmem_free(kernel_map, addr, allocSz);
        return false;
    }
    uint8_t digest[32] = {};
    kernelSha256(reinterpret_cast<const void *>(addr), static_cast<size_t>(obj->size), digest);
    if (memcmp(digest, obj->sha256, 32u) != 0) {
        kprintf("[XRING_UFS_ROOT] FAIL: object '%s' SHA-256 mismatch vs SHNGROOT\n", obj->name);
        kmem_free(kernel_map, addr, allocSz);
        return false;
    }
    if (vm_map_protect(kernel_map, addr, addr + allocSz, TRUE, VM_PROT_READ) != KERN_SUCCESS) {
        kmem_free(kernel_map, addr, allocSz);
        return false;
    }
    int vrRc = vr_open(reinterpret_cast<const uint8_t *>(addr), static_cast<size_t>(obj->size),
                       verified_root_key, 1ULL, &vr_xnu_crypto, viewOut);
    if (vrRc != VR_OK) {
        kprintf("[XRING_UFS_ROOT] FAIL: vr_open('%s') rc=%d\n", obj->name, vrRc);
        kmem_free(kernel_map, addr, allocSz);
        return false;
    }
    *roAddrOut = addr;
    *allocOut = allocSz;
    return true;
}

bool attachRootWindow(IOService *nub, const char *winName, const char *objName)
{
    const ShngEntry *win = shng_find_entry(&gManifest, winName, SHNG_FLAG_WINDOW_RO);
    const ShngEntry *obj = shng_find_entry(&gManifest, objName, SHNG_FLAG_OBJECT_RO);
    if (!win || !obj) {
        kprintf("[XRING_UFS_ROOT] FAIL: missing manifest pair %s / %s\n", winName, objName);
        return false;
    }
    vm_offset_t roAddr = 0;
    vm_size_t allocSz = 0;
    struct vr_view view = {};
    if (!loadAndOpenVrootObject(obj, &roAddr, &allocSz, &view)) {
        return false;
    }
    if (view.image_bytes != win->size) {
        kprintf("[XRING_UFS_ROOT] FAIL: size mismatch win=%llu vr=%llu for %s\n",
                static_cast<unsigned long long>(win->size),
                static_cast<unsigned long long>(view.image_bytes), winName);
        kmem_free(kernel_map, roAddr, allocSz);
        return false;
    }
    uint64_t winBaseLba = gTail.tail_first_lba + (win->offset / SHNG_LBA_BYTES);
    auto *dev = new XringUfsRootWindow;
    if (!dev || !dev->init(nullptr) || !dev->configure(&gTransport, winName, winBaseLba, win->size, roAddr, allocSz, view) ||
        !dev->attach(nub) || !dev->start(nub)) {
        if (dev) dev->release();
        return false;
    }
    __atomic_fetch_add(&xring_ufs_root_windows, 1u, __ATOMIC_RELEASE);
    kprintf("[XRING_UFS_ROOT] window '%s' online: ufs_lba=%llu size=%llu B blocks4k=%llu ro=1\n",
            winName, static_cast<unsigned long long>(winBaseLba),
            static_cast<unsigned long long>(win->size),
            static_cast<unsigned long long>(view.block_count));
    return true;
}

} // namespace

extern "C" bool xring_ufs_root_start(IOService *nub)
{
    if (!nub) return false;
    if (!gTransport.open()) {
        return false;
    }
    uint8_t *gptBuf = static_cast<uint8_t *>(IOMallocData(6u * 4096u));
    if (!gptBuf) return false;
    bool rdOk = gTransport.readBlocks(1ULL, 5ULL, gptBuf);
    bool bakRdOk = rdOk && gTransport.readBlocks(gTransport.lastLba(), 1ULL, gptBuf + 5u * 4096u);
    if (!rdOk) {
        IOFreeData(gptBuf, 6u * 4096u);
        kprintf("[XRING_UFS_ROOT] FAIL: could not read LUN2 GPT LBA 1..5\n");
        return false;
    }
    ShngStatus st = shng_parse_gpt_tail(gptBuf, gptBuf + 4096u, 4u * 4096u, gTransport.lastLba(), &gTail);
    ShngStatus bakSt = bakRdOk ? shng_verify_backup_gpt(gptBuf + 5u * 4096u, gptBuf, gTransport.lastLba()) : SHNG_ERR_ARG;
    IOFreeData(gptBuf, 6u * 4096u);
    if (st != SHNG_OK) {
        kprintf("[XRING_UFS_ROOT] FAIL: shng_parse_gpt_tail rc=%d (disk_last_lba=%llu)\n",
                static_cast<int>(st), static_cast<unsigned long long>(gTransport.lastLba()));
        return false;
    }
    gBackupGptVerified = (bakSt == SHNG_OK);
    kprintf("[XRING_UFS_ROOT] Dual-Boot D1 tail verified: entries=%u ud_last=%llu tail=[%llu..%llu] (%llu GiB) bak_gpt=%u\n",
            gTail.num_entries,
            static_cast<unsigned long long>(gTail.userdata_last_lba),
            static_cast<unsigned long long>(gTail.tail_first_lba),
            static_cast<unsigned long long>(gTail.tail_last_lba),
            static_cast<unsigned long long>(gTail.tail_bytes >> 30),
            gBackupGptVerified ? 1u : 0u);

    uint8_t *manBuf = static_cast<uint8_t *>(IOMallocData(4096u));
    if (!manBuf) return false;
    rdOk = gTransport.readBlocks(gTail.tail_first_lba, 1ULL, manBuf);
    if (!rdOk) {
        IOFreeData(manBuf, 4096u);
        kprintf("[XRING_UFS_ROOT] FAIL: could not read SHNGROOT manifest @ LBA %llu\n",
                static_cast<unsigned long long>(gTail.tail_first_lba));
        return false;
    }
    st = shng_parse_manifest(manBuf, gTail.tail_bytes, kernelSha256, &gManifest);
    if (st == SHNG_OK) {
        kernelSha256(manBuf, 4096u, gShngRootHdrSha256);
    }
    IOFreeData(manBuf, 4096u);
    if (st != SHNG_OK) {
        kprintf("[XRING_UFS_ROOT] FAIL: shng_parse_manifest rc=%d\n", static_cast<int>(st));
        return false;
    }
    kprintf("[XRING_UFS_ROOT] SHNGROOT v%u verified: count=%u image=%llu B\n",
            gManifest.version, gManifest.count, static_cast<unsigned long long>(gManifest.image_bytes));

    if (!attachRootWindow(nub, "OS", "OS.vroot") || !attachRootWindow(nub, "SystemOS", "SystemOS.vroot")) {
        return false;
    }

    xring_ufs_root_tail_lba = gTail.tail_first_lba;
    xring_ufs_root_tail_lbas = gTail.tail_lbas;
    __atomic_store_n(&xring_ufs_root_ready, 1u, __ATOMIC_RELEASE);
    kprintf("[XRING_UFS_ROOT] PASS: 2 verified RO windows online\n");
    return true;
}

extern "C" int native_ufs_block_authenticates(IOService *provider, const char *uuid, uint8_t *manifestDigest)
{
    auto *win = OSDynamicCast(XringUfsRootWindow, provider);
    if (!win) {
        return -1;
    }
    return win->authenticatesVolume(uuid, manifestDigest) ? 1 : 0;
}

extern "C" {

unsigned xring_ufs_data_store_mode(void)
{
    uint32_t mode = 0u;
    if (!PE_parse_boot_argn("xring-ufs-data", &mode, sizeof(mode))) {
        return 0u;
    }
    if (mode > 2u) return 0u;
    return mode;
}

unsigned xring_ufs_data_store_gpt_check(void)
{
    if (!__atomic_load_n(&xring_ufs_root_ready, __ATOMIC_ACQUIRE) || !gTransport.isOnline()) {
        return 0xFFu;
    }
    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(7u * 4096u));
    if (!buf) return 0xFEu;
    bool ok = gTransport.readBlocks(1ULL, 5ULL, buf) &&
              gTransport.readBlocks(gTransport.lastLba(), 1ULL, buf + 5u * 4096u) &&
              gTransport.readBlocks(gTail.tail_first_lba, 1ULL, buf + 6u * 4096u);
    unsigned mask = 0xFDu;
    if (ok) {
        mask = shng_gpt_integrity_check(
            buf, buf + 4096u, 4u * 4096u,
            buf + 5u * 4096u, buf + 6u * 4096u,
            gTransport.lastLba(), &gTail, gShngRootHdrSha256, kernelSha256);
    }
    IOFreeData(buf, 7u * 4096u);
    return mask;
}

int xring_ufs_data_store_open(uint64_t blocks, uint64_t *first_lba, const char **why)
{
    unsigned mode = xring_ufs_data_store_mode();
    if (mode == 0u) {
        if (why) *why = "xring-ufs-data disabled";
        return 0;
    }
    if (!__atomic_load_n(&xring_ufs_root_ready, __ATOMIC_ACQUIRE) || !gTransport.isOnline()) {
        if (why) *why = "XringUfsRoot not ready";
        return 0;
    }
    if (!gBackupGptVerified) {
        if (why) *why = "Backup GPT not verified";
        return 0;
    }
    unsigned gptMask = xring_ufs_data_store_gpt_check();
    if (gptMask != 0u) {
        if (why) *why = "Pre-open GPT/SHNGROOT integrity check failed";
        kprintf("[XRING_UFS_DATA] REFUSED open: gpt_check=0x%x\n", gptMask);
        return 0;
    }

    ShngDataWindow win = {};
    ShngStatus st = shng_data_open(&gTail, &gManifest, blocks, mode == 1u, &win);
    if (st != SHNG_OK) {
        if (why) *why = "shng_data_open bounds/guardrail failed";
        kprintf("[XRING_UFS_DATA] REFUSED open: shng_data_open rc=%d req_blocks=%llu\n",
                static_cast<int>(st), static_cast<unsigned long long>(blocks));
        return 0;
    }
    if (mode == 2u) {
        if (!gTransport.armWriteFence(win.guard)) {
            if (why) *why = "armWriteFence failed";
            kprintf("[XRING_UFS_DATA] REFUSED open: armWriteFence failed\n");
            return 0;
        }
    }

    gDataWin = win;
    xring_ufs_data_mode_active = mode;
    xring_ufs_data_first_lba = win.first_lba;
    xring_ufs_data_blocks = win.blocks;
    __atomic_store_n(&xring_ufs_data_open_ok, 1u, __ATOMIC_RELEASE);

    if (first_lba) *first_lba = win.first_lba;
    if (why) *why = "";
    kprintf("[XRING_UFS_DATA] OPEN PASS mode=%u (%s) first_lba=%llu last_lba=%llu blocks=%llu (%llu MiB) fence=[%llu..%llu] ud_last=%llu\n",
            mode, mode == 2u ? "RW-FENCED" : "RO-PROBE",
            static_cast<unsigned long long>(win.first_lba),
            static_cast<unsigned long long>(win.last_lba),
            static_cast<unsigned long long>(win.blocks),
            static_cast<unsigned long long>(win.blocks >> 8),
            static_cast<unsigned long long>(win.guard.write_min_lba),
            static_cast<unsigned long long>(win.guard.write_max_lba),
            static_cast<unsigned long long>(win.guard.userdata_last_lba));
    return 1;
}

int xring_ufs_data_store_read(uint64_t block, uint32_t count, void *dst)
{
    if (!__atomic_load_n(&xring_ufs_data_open_ok, __ATOMIC_ACQUIRE) || !dst) return 0;
    uint64_t ufsLba = 0ULL;
    if (shng_data_translate(&gDataWin, block, count, false, &ufsLba) != SHNG_OK) {
        __atomic_fetch_add(&xring_ufs_data_errors, 1ULL, __ATOMIC_RELAXED);
        return 0;
    }
    if (!gTransport.readBlocks(ufsLba, count, dst)) {
        __atomic_fetch_add(&xring_ufs_data_errors, 1ULL, __ATOMIC_RELAXED);
        return 0;
    }
    __atomic_fetch_add(&xring_ufs_data_reads, count, __ATOMIC_RELAXED);
    return 1;
}

static int xring_ufs_data_store_write_impl(uint64_t block, uint32_t count, const void *src, bool fua)
{
    if (!__atomic_load_n(&xring_ufs_data_open_ok, __ATOMIC_ACQUIRE) || !src) return 0;
    uint64_t ufsLba = 0ULL;
    ShngStatus st = shng_data_translate(&gDataWin, block, count, true, &ufsLba);
    if (st != SHNG_OK) {
        __atomic_fetch_add(&xring_ufs_data_write_rejects, 1ULL, __ATOMIC_RELAXED);
        kprintf("[XRING_UFS_DATA] REJECT write rel=%llu cnt=%u fua=%u rc=%d\n",
                static_cast<unsigned long long>(block), count, fua ? 1u : 0u, static_cast<int>(st));
        return 0;
    }
    if (!gTransport.writeBlocks(ufsLba, count, src, fua)) {
        __atomic_fetch_add(&xring_ufs_data_errors, 1ULL, __ATOMIC_RELAXED);
        return 0;
    }
    if (fua) {
        __atomic_fetch_add(&xring_ufs_data_writes_fua, count, __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_add(&xring_ufs_data_writes_cached, count, __ATOMIC_RELAXED);
    }
    return 1;
}

int xring_ufs_data_store_write(uint64_t block, uint32_t count, const void *src)
{
    return xring_ufs_data_store_write_impl(block, count, src, true);
}

int xring_ufs_data_store_write_cached(uint64_t block, uint32_t count, const void *src)
{
    return xring_ufs_data_store_write_impl(block, count, src, false);
}

int xring_ufs_data_store_sync(void)
{
    if (!__atomic_load_n(&xring_ufs_data_open_ok, __ATOMIC_ACQUIRE)) return 0;
    if (!gTransport.syncCache()) {
        __atomic_fetch_add(&xring_ufs_data_errors, 1ULL, __ATOMIC_RELAXED);
        return 0;
    }
    __atomic_fetch_add(&xring_ufs_data_syncs, 1ULL, __ATOMIC_RELAXED);
    return 1;
}

} // extern "C"
