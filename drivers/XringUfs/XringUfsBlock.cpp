// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringUfsBlock — Strictly Read-Only IOBlockStorageDevice for XRING O1 UFSHCI 4.0 LUN 2.
 *
 * Security & Safety Invariants:
 *   - Strictly READ-ONLY: reportWriteProtection() ALWAYS returns true.
 *   - doAsyncReadWrite() IMMEDIATELY rejects any non-kIODirectionIn request with
 *     kIOReturnNotWritable before touching DMA or hardware registers.
 *   - Zero write/erase/unmap/format UPIU or SCSI CDB opcodes exist in this TU.
 *     Only NOP OUT (0x00), INQUIRY (0x12), READ CAPACITY (16) (0x9E/0x10), and
 *     READ (10) (0x28) are permitted.
 *   - NEVER accesses TrustZone-firewalled offset 0x0CC (UFS_SECURITY).
 *   - Adopts EDK2-XRING's active Legacy Single Doorbell UFSHCI 4.0 controller,
 *     serializes all transfers under an IOLock, uses 4 KiB-aligned WriteCombine
 *     physically contiguous DMA buffers + dc civac, and restores firmware UTRL
 *     on stop/error.
 */

#include "XringUfsBlock.h"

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
#include <libkern/libkern.h>

extern "C" void kprintf(const char *fmt, ...);

static_assert(sizeof(IOBlockStorageDevice) == 0x90, "24A446 IOBlockStorageDevice ABI size mismatch");

extern "C" {
volatile uint32_t xring_ufs_block_ready = 0;
volatile uint32_t xring_ufs_block_blksize = 0;
volatile uint64_t xring_ufs_block_last_lba = 0;
volatile uint64_t xring_ufs_block_reads = 0;
volatile uint64_t xring_ufs_block_read_blocks = 0;
volatile uint64_t xring_ufs_block_write_rejects = 0;
volatile uint64_t xring_ufs_block_errors = 0;
}

namespace {

constexpr uint32_t kRegCap       = 0x000u;
constexpr uint32_t kRegIs        = 0x020u;
constexpr uint32_t kRegHcs       = 0x030u;
constexpr uint32_t kRegHce       = 0x034u;
constexpr uint32_t kRegUecpa     = 0x038u;
constexpr uint32_t kRegUecdl     = 0x03Cu;
constexpr uint32_t kRegUecn      = 0x040u;
constexpr uint32_t kRegUect      = 0x044u;
constexpr uint32_t kRegUecdme    = 0x048u;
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
constexpr uint32_t kUtrdDevToHost    = 2u << 25; /* READ ONLY */
constexpr uint32_t kUtrdInterrupt    = 1u << 24;
constexpr uint32_t kOcsSuccess       = 0x00u;
constexpr uint32_t kOcsInvalid       = 0x0Fu;

constexpr uint8_t kUpiuNopOut        = 0x00u;
constexpr uint8_t kUpiuCommand       = 0x01u;
constexpr uint8_t kUpiuNopIn         = 0x20u;
constexpr uint8_t kUpiuResponse      = 0x21u;
constexpr uint8_t kUpiuFlagRead      = 0x40u; /* bit 6 = R; write bit 5 NEVER set */

constexpr uint8_t kScsiInquiry       = 0x12u;
constexpr uint8_t kScsiRead10        = 0x28u;
constexpr uint8_t kScsiServiceAction = 0x9Eu;
constexpr uint8_t kSaReadCapacity16  = 0x10u;

constexpr uint32_t kUcdReqOffset     = 0x000u;
constexpr uint32_t kUcdRspOffset     = 0x200u;
constexpr uint32_t kUcdRspBytes      = 0x200u;
constexpr uint32_t kUcdPrdtOffset    = 0x400u;

constexpr uint8_t  kPrimaryLun       = 2u;
constexpr uint32_t kMaxChunkBlocks   = 16u;
constexpr size_t   kDataBufBytes     = kMaxChunkBlocks * 4096u; /* 64 KiB */

struct UtrdSlot {
    uint32_t dw[8];
};
static_assert(sizeof(UtrdSlot) == 32, "UFSHCI UTRD must be 32 bytes");

struct PrdtEntry {
    uint32_t baseLo;
    uint32_t baseHi;
    uint32_t reserved;
    uint32_t byteCountMinus1;
};
static_assert(sizeof(PrdtEntry) == 16, "UFSHCI PRDT entry must be 16 bytes");

inline void cleanToMemory(const void *start, size_t length)
{
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uintptr_t line = static_cast<uintptr_t>(4u) << ((ctr >> 16) & 15u);
    if (line < 16u) {
        line = 64u;
    }
    uintptr_t addr = reinterpret_cast<uintptr_t>(start) & ~(line - 1u);
    uintptr_t end = reinterpret_cast<uintptr_t>(start) + length;
    for (; addr < end; addr += line) {
        __asm__ volatile("dc civac, %0" :: "r"(addr) : "memory");
    }
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}

inline uint16_t readBe16(const uint8_t *p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t readBe32(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
            static_cast<uint32_t>(p[3]);
}

inline uint64_t readBe64(const uint8_t *p)
{
    return (static_cast<uint64_t>(readBe32(p)) << 32) | readBe32(p + 4);
}

inline void writeBe32(uint8_t *p, uint32_t v)
{
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

inline void trimCopyAscii(char *dst, size_t dstCap, const uint8_t *src, size_t srcLen)
{
    size_t len = srcLen;
    while (len > 0 && (src[len - 1] == ' ' || src[len - 1] == '\0')) {
        len--;
    }
    size_t out = 0;
    for (size_t i = 0; i < len && out + 1 < dstCap; i++) {
        uint8_t c = src[i];
        dst[out++] = (c >= 0x20u && c <= 0x7Eu) ? static_cast<char>(c) : '?';
    }
    dst[out] = '\0';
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
        if (copyLen > sizeof(regions)) {
            copyLen = sizeof(regions);
        }
        memcpy(regions, reg->getBytesNoCopy(), copyLen);
    }
    soc->release();
    ufs->release();
    if (!valid) {
        return false;
    }

    uint64_t off = regions[0];
    uint64_t sz = regions[1];
    if (off < bus[0] || (off - bus[0]) > bus[2] || sz < 0x400u || sz > bus[2] - (off - bus[0])) {
        return false;
    }
    *ctrlPa = bus[1] + (off - bus[0]);
    *ctrlSz = sz;
    return true;
}

} // namespace

class XringUfsBlock final : public IOBlockStorageDevice {
    OSDeclareDefaultStructors(XringUfsBlock)

    IOLock *ioLock_ = nullptr;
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
    bool utrlAdopted_ = false;
    bool online_ = false;
    uint8_t nextTag_ = 1u;

    uint32_t blockSize_ = 0;
    uint64_t lastLba_ = 0;
    char vendor_[16] = "XRING";
    char product_[24] = "UFS-RO-LUN2";
    char rev_[8] = "1.0";
    char info_[64] = "XRING O1 UFSHCI 4.0 LUN2 strictly read-only";

    uint32_t read32(uint32_t off) const
    {
        if (off == 0x0CCu) {
            return 0xDEAD00CCu;
        }
        uint32_t v = *reinterpret_cast<volatile uint32_t *>(ctrlBase_ + off);
        __asm__ volatile("dsb ld" ::: "memory");
        return v;
    }

    void write32(uint32_t off, uint32_t val) const
    {
        if (off == 0x0CCu) {
            return;
        }
        __asm__ volatile("dsb st" ::: "memory");
        *reinterpret_cast<volatile uint32_t *>(ctrlBase_ + off) = val;
        __asm__ volatile("dsb sy" ::: "memory");
    }

    bool pollMask(uint32_t off, uint32_t mask, uint32_t expected, uint32_t timeoutMs, uint32_t stepUs) const
    {
        uint64_t deadline = 0;
        clock_interval_to_deadline(timeoutMs, kMillisecondScale, &deadline);
        while (true) {
            if ((read32(off) & mask) == expected) {
                return true;
            }
            if (mach_absolute_time() >= deadline) {
                return false;
            }
            IODelay(stepUs);
        }
    }

    uint8_t allocTag()
    {
        uint8_t t = nextTag_++;
        if (nextTag_ == 0u) {
            nextTag_ = 1u;
        }
        return t;
    }

    bool adoptUtrlLocked()
    {
        origUtrlba_ = read32(kRegUtrlba);
        origUtrlbau_ = read32(kRegUtrlbau);
        origUtrlrsr_ = read32(kRegUtrlrsr);

        if (origUtrlrsr_ & 1u) {
            write32(kRegUtrlrsr, 0u);
            if (!pollMask(kRegUtrlrsr, 1u, 0u, 50, 10)) {
                return false;
            }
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
            restoreUtrlLocked();
            return false;
        }
        utrlAdopted_ = true;
        return true;
    }

    void restoreUtrlLocked()
    {
        if (!ctrlBase_) {
            return;
        }
        write32(kRegUtrlrsr, 0u);
        (void)pollMask(kRegUtrlrsr, 1u, 0u, 50, 10);
        write32(kRegUtrlcnr, 0xFFFFFFFFu);
        uint32_t is = read32(kRegIs);
        if (is != 0u) {
            write32(kRegIs, is);
        }
        write32(kRegUtrlba, origUtrlba_);
        write32(kRegUtrlbau, origUtrlbau_);
        if (origUtrlrsr_ & 1u) {
            write32(kRegUtrlrsr, 1u);
            (void)pollMask(kRegUtrlrsr, 1u, 1u, 50, 10);
        }
        utrlAdopted_ = false;
    }

    bool submitSlot0Locked(uint32_t dataLen, uint8_t *outOcs)
    {
        cleanToMemory(utrlVa_, 64u);
        cleanToMemory(ucdVa_, 2048u);
        if (dataLen > 0u) {
            cleanToMemory(dataVa_, dataLen);
        }

        write32(kRegIs, kIsUtrcs);
        write32(kRegUtrlcnr, 1u);
        write32(kRegUtrldbr, 1u);

        if (!pollMask(kRegUtrldbr, 1u, 0u, 500, 10)) {
            kprintf("[XRING_UFS_BLK] TIMEOUT slot0: dbr=0x%x is=0x%x hcs=0x%x uec=0x%x/0x%x/0x%x/0x%x/0x%x\n",
                    read32(kRegUtrldbr), read32(kRegIs), read32(kRegHcs),
                    read32(kRegUecpa), read32(kRegUecdl), read32(kRegUecn), read32(kRegUect), read32(kRegUecdme));
            write32(kRegUtrlclr, ~1u);
            (void)pollMask(kRegUtrldbr, 1u, 0u, 50, 10);
            if (outOcs) *outOcs = 0xFFu;
            return false;
        }

        write32(kRegUtrlcnr, 1u);
        write32(kRegIs, kIsUtrcs);

        cleanToMemory(utrlVa_, 64u);
        cleanToMemory(ucdVa_, 2048u);
        if (dataLen > 0u) {
            cleanToMemory(dataVa_, dataLen);
        }

        const auto *utrd = reinterpret_cast<const UtrdSlot *>(utrlVa_);
        uint8_t ocs = static_cast<uint8_t>(utrd->dw[2] & 0xFFu);
        if (outOcs) *outOcs = ocs;
        return ocs == kOcsSuccess;
    }

    bool execNopOutLocked()
    {
        bzero(utrlVa_, sizeof(UtrdSlot));
        bzero(ucdVa_, 2048u);

        auto *utrd = reinterpret_cast<UtrdSlot *>(utrlVa_);
        utrd->dw[0] = kUtrdCmdTypeUfs | kUtrdNoData | kUtrdInterrupt;
        utrd->dw[2] = kOcsInvalid;
        utrd->dw[4] = static_cast<uint32_t>(ucdPa_ & 0xFFFFFFFFULL);
        utrd->dw[5] = static_cast<uint32_t>(ucdPa_ >> 32);
        utrd->dw[6] = ((kUcdRspOffset / 4u) << 16) | (kUcdRspBytes / 4u);
        utrd->dw[7] = ((kUcdPrdtOffset / 4u) << 16) | 0u;

        uint8_t *req = ucdVa_ + kUcdReqOffset;
        req[0] = kUpiuNopOut;
        req[3] = allocTag();

        uint8_t ocs = 0xFFu;
        bool ok = submitSlot0Locked(0u, &ocs);
        const uint8_t *rsp = ucdVa_ + kUcdRspOffset;
        return ok && (rsp[0] & 0x3Fu) == kUpiuNopIn && rsp[6] == 0u;
    }

    bool execScsiReadLocked(uint8_t lun, const uint8_t *cdb, size_t cdbLen, uint32_t dataLen)
    {
        if (!cdb || cdbLen == 0u || cdbLen > 16u || dataLen == 0u || dataLen > kDataBufBytes || (dataLen & 3u) != 0u) {
            return false;
        }
        bool allowed = (cdb[0] == kScsiInquiry) ||
                       (cdb[0] == kScsiRead10) ||
                       (cdb[0] == kScsiServiceAction && cdbLen >= 2u && (cdb[1] & 0x1Fu) == kSaReadCapacity16);
        if (!allowed) {
            kprintf("[XRING_UFS_BLK] BLOCKED non-read CDB 0x%02x\n", cdb[0]);
            return false;
        }

        for (unsigned attempt = 0; attempt < 3u; attempt++) {
            bzero(utrlVa_, sizeof(UtrdSlot));
            bzero(ucdVa_, 2048u);
            bzero(dataVa_, dataLen);

            auto *utrd = reinterpret_cast<UtrdSlot *>(utrlVa_);
            utrd->dw[0] = kUtrdCmdTypeUfs | kUtrdDevToHost | kUtrdInterrupt;
            utrd->dw[2] = kOcsInvalid;
            utrd->dw[4] = static_cast<uint32_t>(ucdPa_ & 0xFFFFFFFFULL);
            utrd->dw[5] = static_cast<uint32_t>(ucdPa_ >> 32);
            utrd->dw[6] = ((kUcdRspOffset / 4u) << 16) | (kUcdRspBytes / 4u);
            utrd->dw[7] = ((kUcdPrdtOffset / 4u) << 16) | 1u;

            uint8_t *req = ucdVa_ + kUcdReqOffset;
            req[0] = kUpiuCommand;
            req[1] = kUpiuFlagRead;
            req[2] = lun;
            req[3] = allocTag();
            writeBe32(req + 12, dataLen);
            memcpy(req + 16, cdb, cdbLen);

            auto *prdt = reinterpret_cast<PrdtEntry *>(ucdVa_ + kUcdPrdtOffset);
            prdt->baseLo = static_cast<uint32_t>(dataPa_ & 0xFFFFFFFFULL);
            prdt->baseHi = static_cast<uint32_t>(dataPa_ >> 32);
            prdt->reserved = 0u;
            prdt->byteCountMinus1 = (dataLen - 1u) & 0x3FFFFu;

            uint8_t ocs = 0xFFu;
            bool ok = submitSlot0Locked(dataLen, &ocs);
            const uint8_t *rsp = ucdVa_ + kUcdRspOffset;
            uint8_t rspTxn = rsp[0] & 0x3Fu;
            uint8_t rspCode = rsp[6];
            uint8_t scsiStatus = rsp[7];
            uint8_t senseKey = 0u;
            if (scsiStatus == 0x02u && readBe16(rsp + 32) >= 14u) {
                senseKey = rsp[34 + 2] & 0x0Fu;
            }
            if (ok && rspTxn == kUpiuResponse && rspCode == 0u && scsiStatus == 0x00u) {
                return true;
            }
            if (ok && rspTxn == kUpiuResponse && rspCode == 0u && scsiStatus == 0x02u && senseKey == 0x06u && attempt < 2u) {
                continue;
            }
            return false;
        }
        return false;
    }

    bool scsiRead10Locked(uint32_t lba, uint16_t blocks)
    {
        uint32_t bytes = static_cast<uint32_t>(blocks) * blockSize_;
        uint8_t cdb[16] = {};
        cdb[0] = kScsiRead10;
        writeBe32(cdb + 2, lba);
        cdb[7] = static_cast<uint8_t>((blocks >> 8) & 0xFFu);
        cdb[8] = static_cast<uint8_t>(blocks & 0xFFu);
        return execScsiReadLocked(kPrimaryLun, cdb, 10u, bytes);
    }

    void releaseResources()
    {
        if (ioLock_) {
            IOLockLock(ioLock_);
            online_ = false;
            if (utrlAdopted_) {
                restoreUtrlLocked();
            }
            IOLockUnlock(ioLock_);
        }
        if (dataBuf_) { dataBuf_->release(); dataBuf_ = nullptr; }
        if (ucdBuf_) { ucdBuf_->release(); ucdBuf_ = nullptr; }
        if (utrlBuf_) { utrlBuf_->release(); utrlBuf_ = nullptr; }
        if (ctrlMap_) { ctrlMap_->release(); ctrlMap_ = nullptr; }
        if (ctrlDesc_) { ctrlDesc_->release(); ctrlDesc_ = nullptr; }
        ctrlBase_ = 0;
        utrlVa_ = ucdVa_ = dataVa_ = nullptr;
        utrlPa_ = ucdPa_ = dataPa_ = 0;
        if (ioLock_) { IOLockFree(ioLock_); ioLock_ = nullptr; }
    }

  public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

    IOReturn doEjectMedia(void) override { return kIOReturnUnsupported; }
    IOReturn doFormatMedia(UInt64) override { return kIOReturnNotWritable; }
    UInt32 doGetFormatCapacities(UInt64 *, UInt32) const override { return 0; }

    char *getVendorString(void) override { return vendor_; }
    char *getProductString(void) override { return product_; }
    char *getRevisionString(void) override { return rev_; }
    char *getAdditionalDeviceInfoString(void) override { return info_; }

    IOReturn reportBlockSize(UInt64 *blockSize) override
    {
        if (!blockSize) return kIOReturnBadArgument;
        *blockSize = blockSize_;
        return kIOReturnSuccess;
    }

    IOReturn reportEjectability(bool *isEjectable) override
    {
        if (!isEjectable) return kIOReturnBadArgument;
        *isEjectable = false;
        return kIOReturnSuccess;
    }

    IOReturn reportMaxValidBlock(UInt64 *maxBlock) override
    {
        if (!maxBlock) return kIOReturnBadArgument;
        *maxBlock = lastLba_;
        return kIOReturnSuccess;
    }

    IOReturn reportMediaState(bool *mediaPresent, bool *changedState) override
    {
        if (!mediaPresent) return kIOReturnBadArgument;
        *mediaPresent = online_;
        if (changedState) *changedState = false;
        return kIOReturnSuccess;
    }

    IOReturn reportRemovability(bool *isRemovable) override
    {
        if (!isRemovable) return kIOReturnBadArgument;
        *isRemovable = false;
        return kIOReturnSuccess;
    }

    IOReturn reportWriteProtection(bool *isWriteProtected) override
    {
        if (!isWriteProtected) return kIOReturnBadArgument;
        *isWriteProtected = true; /* STRICTLY READ-ONLY */
        return kIOReturnSuccess;
    }

    IOReturn getWriteCacheState(bool *enabled) override
    {
        if (!enabled) return kIOReturnBadArgument;
        *enabled = false;
        return kIOReturnSuccess;
    }

    IOReturn setWriteCacheState(bool) override { return kIOReturnNotWritable; }
    IOReturn doSynchronizeCache(void) override { return kIOReturnSuccess; }
    IOReturn doSynchronize(UInt64, UInt64, IOStorageSynchronizeOptions) override { return kIOReturnSuccess; }
    IOReturn doUnmap(IOBlockStorageDeviceExtent *, UInt32, IOStorageUnmapOptions) override { return kIOReturnNotWritable; }

    IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer,
                              UInt64 block,
                              UInt64 nblks,
                              IOStorageAttributes *attributes,
                              IOStorageCompletion *completion) override;
};

OSDefineMetaClassAndStructors(XringUfsBlock, IOBlockStorageDevice)

bool XringUfsBlock::start(IOService *provider)
{
    if (!IOBlockStorageDevice::start(provider)) {
        return false;
    }

    uint64_t ctrlPa = 0, ctrlSz = 0;
    if (!lookupUfshcCtrlRegion(&ctrlPa, &ctrlSz)) {
        kprintf("[XRING_UFS_BLK] FAIL: /arm-io/ufshc missing or invalid\n");
        return false;
    }

    ioLock_ = IOLockAlloc();
    ctrlDesc_ = IOMemoryDescriptor::withPhysicalAddress(ctrlPa, ctrlSz, kIODirectionInOut);
    if (!ioLock_ || !ctrlDesc_) {
        releaseResources();
        return false;
    }
    ctrlMap_ = ctrlDesc_->map(kIOMapAnywhere | kIOMapInhibitCache);
    if (!ctrlMap_) {
        releaseResources();
        return false;
    }
    ctrlBase_ = static_cast<uintptr_t>(ctrlMap_->getVirtualAddress());

    uint32_t cap = read32(kRegCap);
    uint32_t hce = read32(kRegHce);
    uint32_t hcs = read32(kRegHcs);
    uint32_t cfg = read32(kRegConfig);
    uint32_t dbr = read32(kRegUtrldbr);
    if ((cap & kCapAs64) == 0u || (hce & 1u) == 0u || (hcs & kHcsReadyMask) != kHcsReadyMask ||
        (cfg & 1u) != 0u || dbr != 0u) {
        kprintf("[XRING_UFS_BLK] FAIL: unexpected handoff cap=0x%x hce=0x%x hcs=0x%x cfg=0x%x dbr=0x%x\n",
                cap, hce, hcs, cfg, dbr);
        releaseResources();
        return false;
    }

    constexpr IOOptionBits kDmaOpts = static_cast<IOOptionBits>(kIODirectionInOut) |
                                      static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                                      static_cast<IOOptionBits>(kIOMapWriteCombineCache);
    utrlBuf_ = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kDmaOpts, 4096u, 4096u);
    ucdBuf_ = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kDmaOpts, 4096u, 4096u);
    dataBuf_ = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kDmaOpts, kDataBufBytes, 4096u);
    if (!utrlBuf_ || !ucdBuf_ || !dataBuf_) {
        kprintf("[XRING_UFS_BLK] FAIL: DMA alloc failed\n");
        releaseResources();
        return false;
    }

    IOByteCount utrlSeg = 0, ucdSeg = 0, dataSeg = 0;
    utrlPa_ = utrlBuf_->getPhysicalSegment(0, &utrlSeg);
    ucdPa_ = ucdBuf_->getPhysicalSegment(0, &ucdSeg);
    dataPa_ = dataBuf_->getPhysicalSegment(0, &dataSeg);
    utrlVa_ = static_cast<uint8_t *>(utrlBuf_->getBytesNoCopy());
    ucdVa_ = static_cast<uint8_t *>(ucdBuf_->getBytesNoCopy());
    dataVa_ = static_cast<uint8_t *>(dataBuf_->getBytesNoCopy());
    if (!utrlPa_ || !ucdPa_ || !dataPa_ ||
        utrlSeg < 4096u || ucdSeg < 4096u || dataSeg < kDataBufBytes ||
        (utrlPa_ & 0xFFFu) != 0u || (ucdPa_ & 0xFFFu) != 0u || (dataPa_ & 0xFFFu) != 0u) {
        kprintf("[XRING_UFS_BLK] FAIL: DMA alignment/segment invalid\n");
        releaseResources();
        return false;
    }
    bzero(utrlVa_, 4096u);
    bzero(ucdVa_, 4096u);
    bzero(dataVa_, kDataBufBytes);
    cleanToMemory(utrlVa_, 4096u);
    cleanToMemory(ucdVa_, 4096u);
    cleanToMemory(dataVa_, kDataBufBytes);

    IOLockLock(ioLock_);
    bool ok = adoptUtrlLocked() && execNopOutLocked();
    if (ok) {
        uint8_t inq[16] = {};
        inq[0] = kScsiInquiry;
        inq[4] = 96u;
        ok = execScsiReadLocked(kPrimaryLun, inq, 6u, 96u);
        if (ok) {
            trimCopyAscii(vendor_, sizeof(vendor_), dataVa_ + 8, 8);
            trimCopyAscii(product_, sizeof(product_), dataVa_ + 16, 16);
            trimCopyAscii(rev_, sizeof(rev_), dataVa_ + 32, 4);
        }
    }
    if (ok) {
        uint8_t rc16[16] = {};
        rc16[0] = kScsiServiceAction;
        rc16[1] = kSaReadCapacity16;
        writeBe32(rc16 + 10, 32u);
        ok = execScsiReadLocked(kPrimaryLun, rc16, 16u, 32u);
        if (ok) {
            lastLba_ = readBe64(dataVa_);
            blockSize_ = readBe32(dataVa_ + 8);
        }
    }
    if (!ok || blockSize_ != 4096u || lastLba_ < 8ULL || lastLba_ > 0xFFFFFFFFULL) {
        kprintf("[XRING_UFS_BLK] FAIL: LUN2 probe ok=%u blk=%u last_lba=0x%llx\n",
                ok ? 1u : 0u, blockSize_, static_cast<unsigned long long>(lastLba_));
        IOLockUnlock(ioLock_);
        releaseResources();
        return false;
    }
    online_ = true;
    IOLockUnlock(ioLock_);

    setName("XringUfsBlockRO");

    OSDictionary *devChars = OSDictionary::withCapacity(1);
    OSString *ssd = OSString::withCString(kIOPropertyMediumTypeSolidStateKey);
    if (devChars && ssd && devChars->setObject(kIOPropertyMediumTypeKey, ssd)) {
        setProperty(kIOPropertyDeviceCharacteristicsKey, devChars);
    }
    OSSafeReleaseNULL(ssd);
    OSSafeReleaseNULL(devChars);

    OSDictionary *protoChars = OSDictionary::withCapacity(2);
    OSString *interconnect = OSString::withCString("UFS");
    OSString *location = OSString::withCString(kIOPropertyInternalKey);
    if (protoChars && interconnect && location) {
        protoChars->setObject(kIOPropertyPhysicalInterconnectTypeKey, interconnect);
        protoChars->setObject(kIOPropertyPhysicalInterconnectLocationKey, location);
        setProperty(kIOPropertyProtocolCharacteristicsKey, protoChars);
    }
    OSSafeReleaseNULL(location);
    OSSafeReleaseNULL(interconnect);
    OSSafeReleaseNULL(protoChars);

    xring_ufs_block_blksize = blockSize_;
    xring_ufs_block_last_lba = lastLba_;
    __atomic_store_n(&xring_ufs_block_ready, 1u, __ATOMIC_RELEASE);

    kprintf("[XRING_UFS_BLK] started lun2='%s %s %s' blk=%u last_lba=0x%llx ro=1\n",
            vendor_, product_, rev_, blockSize_, static_cast<unsigned long long>(lastLba_));

    registerService();
    return true;
}

void XringUfsBlock::stop(IOService *provider)
{
    __atomic_store_n(&xring_ufs_block_ready, 0u, __ATOMIC_RELEASE);
    if (ioLock_) {
        IOLockLock(ioLock_);
        online_ = false;
        if (utrlAdopted_) {
            restoreUtrlLocked();
        }
        IOLockUnlock(ioLock_);
    }
    IOBlockStorageDevice::stop(provider);
}

void XringUfsBlock::free()
{
    releaseResources();
    IOBlockStorageDevice::free();
}

IOReturn XringUfsBlock::doAsyncReadWrite(IOMemoryDescriptor *buffer,
                                         UInt64 block,
                                         UInt64 nblks,
                                         IOStorageAttributes *,
                                         IOStorageCompletion *completion)
{
    if (!buffer || !completion || !completion->action) {
        return kIOReturnBadArgument;
    }

    /* HARD READ-ONLY GATE: reject every write or non-read direction immediately. */
    if (buffer->getDirection() != kIODirectionIn) {
        uint64_t rej = __atomic_add_fetch(&xring_ufs_block_write_rejects, 1ULL, __ATOMIC_RELAXED);
        if (rej <= 4ULL) {
            kprintf("[XRING_UFS_BLK] write_reject #%llu dir=%u lba=%llu nblks=%llu rc=0x%x\n",
                    static_cast<unsigned long long>(rej),
                    static_cast<unsigned>(buffer->getDirection()),
                    static_cast<unsigned long long>(block),
                    static_cast<unsigned long long>(nblks),
                    static_cast<unsigned>(kIOReturnNotWritable));
        }
        return kIOReturnNotWritable;
    }

    if (nblks == 0ULL || block > lastLba_ || nblks > (lastLba_ - block + 1ULL)) {
        return kIOReturnBadArgument;
    }
    const uint64_t totalBytes = nblks * static_cast<uint64_t>(blockSize_);
    if (buffer->getLength() < totalBytes) {
        return kIOReturnBadArgument;
    }
    if (!ioLock_) {
        return kIOReturnNotReady;
    }

    IOLockLock(ioLock_);
    if (!online_ || !utrlAdopted_) {
        IOLockUnlock(ioLock_);
        return kIOReturnNotReady;
    }

    uint64_t doneBytes = 0;
    IOReturn status = kIOReturnSuccess;
    uint64_t curLba = block;
    uint64_t remBlocks = nblks;

    while (remBlocks > 0ULL) {
        uint16_t chunkBlocks = static_cast<uint16_t>(remBlocks > kMaxChunkBlocks ? kMaxChunkBlocks : remBlocks);
        if (curLba > 0xFFFFFFFFULL) {
            status = kIOReturnBadArgument;
            break;
        }
        if (!scsiRead10Locked(static_cast<uint32_t>(curLba), chunkBlocks)) {
            status = kIOReturnIOError;
            __atomic_fetch_add(&xring_ufs_block_errors, 1ULL, __ATOMIC_RELAXED);
            break;
        }
        uint64_t chunkBytes = static_cast<uint64_t>(chunkBlocks) * static_cast<uint64_t>(blockSize_);
        IOByteCount written = buffer->writeBytes(doneBytes, dataVa_, chunkBytes);
        if (written != chunkBytes) {
            status = kIOReturnUnderrun;
            __atomic_fetch_add(&xring_ufs_block_errors, 1ULL, __ATOMIC_RELAXED);
            break;
        }
        doneBytes += chunkBytes;
        curLba += chunkBlocks;
        remBlocks -= chunkBlocks;
    }

    if (status == kIOReturnSuccess) {
        __atomic_fetch_add(&xring_ufs_block_reads, 1ULL, __ATOMIC_RELAXED);
        __atomic_fetch_add(&xring_ufs_block_read_blocks, nblks, __ATOMIC_RELAXED);
    }
    IOLockUnlock(ioLock_);

    completion->action(completion->target, completion->parameter, status, doneBytes);
    return kIOReturnSuccess;
}

extern "C" IOService *xring_ufs_block_allocate(void)
{
    return new XringUfsBlock;
}

namespace {
void dummyCompletion(void *, void *, IOReturn, UInt64) {}
}

extern "C" int xring_ufs_block_test_write_reject(IOService *dev)
{
    auto *blk = OSDynamicCast(XringUfsBlock, dev);
    if (!blk) {
        return -1;
    }
    auto *buf = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionOut, 4096u, 4096u);
    if (!buf) {
        return -2;
    }
    IOStorageCompletion comp{nullptr, dummyCompletion, nullptr};
    IOReturn rc = blk->doAsyncReadWrite(buf, 0ULL, 1ULL, nullptr, &comp);
    buf->release();
    return static_cast<int>(rc);
}
