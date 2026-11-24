// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringUfs — Strictly Read-Only XRING O1 UFSHCI 4.0 (dwc_ufs@E1A40000) Driver
 *
 * Stage-6B bring-up driver for Xiaomi Pad 7S Pro (violin / O81A / XRING O1):
 *   - Adopts EDK2-XRING's already-active Legacy Single Doorbell UFSHCI 4.0
 *     controller (HCE=1, HCS=0x10F, CONFIG.QT=0, AS64=1, HCLKDIV=400 MHz).
 *   - NEVER touches TrustZone-firewalled offset 0x0CC (UFS_SECURITY; live
 *     Stage-6A probe proved ESR=0x96000010 on 0xE1A400CC).
 *   - Strictly READ-ONLY: zero write/erase/unmap/format opcodes exist anywhere
 *     in this translation unit; UTRD Data Direction is restricted to
 *     NO_DATA_TRANSFER or DEVICE_TO_HOST; SCSI CDBs are allow-listed to
 *     INQUIRY (0x12), READ CAPACITY (16) (0x9E/0x10), and READ (10) (0x28).
 *   - Uses 4 KiB-aligned WriteCombine physically contiguous DMA buffers plus
 *     explicit dc civac maintenance (no SMMU, non-coherent direct 64-bit DMA).
 *   - Restores firmware UTRLBA/UTRLBAU/UTRLRSR cleanly on every exit path.
 */

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSharedPtr.h>
#include <libkern/crypto/sha2.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>

extern "C" void kprintf(const char *fmt, ...);

extern "C" {
volatile uint32_t xring_ufs_ro_status = 0;
volatile uint32_t xring_ufs_ro_lun2_blksize = 0;
volatile uint64_t xring_ufs_ro_lun2_last_lba = 0;
uint8_t xring_ufs_ro_lba1_sha256[32] = {};
void xring_ufs_ro_selftest(void);
}

namespace {

/* UFSHCI 4.0 (JESD223E) controller register offsets (0x0CC is FORBIDDEN). */
constexpr uint32_t kRegCap       = 0x000u;
constexpr uint32_t kRegVer       = 0x008u;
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
constexpr uint32_t kRegUiccmd    = 0x090u;
constexpr uint32_t kRegUicarg1   = 0x094u;
constexpr uint32_t kRegUicarg2   = 0x098u;
constexpr uint32_t kRegUicarg3   = 0x09Cu;
constexpr uint32_t kRegHclkdiv   = 0x0F8u;
constexpr uint32_t kRegConfig    = 0x300u;

constexpr uint32_t kSctrlHcStat  = 0x018u;

/* UFSHCI bits & constants (read-only subset). */
constexpr uint32_t kCapAs64          = 1u << 24;
constexpr uint32_t kIsUtrcs          = 1u << 0;
constexpr uint32_t kIsUccs           = 1u << 10;
constexpr uint32_t kHcsReadyMask     = 0x0Fu; /* DP | UTRLRDY | UTMRLRDY | UCRDY */
constexpr uint32_t kHcsUtrlrdy       = 1u << 1;
constexpr uint32_t kHcsUcrdy         = 1u << 3;
constexpr uint32_t kUicDmeGet        = 0x01u;

/* UTRD control bits: strictly NO_DATA or DEVICE_TO_HOST (never HOST_TO_DEVICE). */
constexpr uint32_t kUtrdCmdTypeUfs   = 1u << 28;
constexpr uint32_t kUtrdNoData       = 0u << 25;
constexpr uint32_t kUtrdDevToHost    = 2u << 25; /* 0x04000000: READ ONLY */
constexpr uint32_t kUtrdInterrupt    = 1u << 24;
constexpr uint32_t kOcsSuccess       = 0x00u;
constexpr uint32_t kOcsInvalid       = 0x0Fu;

/* UPIU transaction codes & flags (strictly READ-ONLY). */
constexpr uint8_t kUpiuNopOut        = 0x00u;
constexpr uint8_t kUpiuCommand       = 0x01u;
constexpr uint8_t kUpiuNopIn         = 0x20u;
constexpr uint8_t kUpiuResponse      = 0x21u;
constexpr uint8_t kUpiuFlagRead      = 0x40u; /* bit 6 = R; bit 5 (W) is NEVER set */

/* Read-only SCSI CDB opcodes allow-list. */
constexpr uint8_t kScsiInquiry       = 0x12u;
constexpr uint8_t kScsiRead10        = 0x28u;
constexpr uint8_t kScsiServiceAction = 0x9Eu;
constexpr uint8_t kSaReadCapacity16  = 0x10u;

/* UCD layout inside one 4 KiB page (128-byte aligned). */
constexpr uint32_t kUcdReqOffset     = 0x000u;
constexpr uint32_t kUcdRspOffset     = 0x200u;
constexpr uint32_t kUcdRspBytes      = 0x200u;
constexpr uint32_t kUcdPrdtOffset    = 0x400u;
constexpr size_t   kDataBufBytes     = 16384u;

/* Expected Android LUN 2 (/dev/block/sdc) ground-truth constants. */
constexpr uint8_t  kPrimaryLun       = 2u;
constexpr uint64_t kExpectedUserFirst = 3138056ULL;
constexpr uint64_t kExpectedUserLast  = 129089527ULL;
constexpr uint8_t  kExpectedLba1Sha256[32] = {
    0xb2, 0x3e, 0xed, 0x7e, 0x8c, 0x34, 0xe5, 0x2a,
    0xa6, 0xa4, 0xa0, 0x37, 0xb2, 0x49, 0x54, 0xa3,
    0x66, 0xb2, 0xdc, 0x95, 0x1d, 0x64, 0x51, 0x93,
    0x91, 0x60, 0x59, 0x1e, 0x7f, 0x16, 0xa7, 0x45,
};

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

inline uint32_t readLe32(const uint8_t *p)
{
    uint32_t v = 0;
    memcpy(&v, p, sizeof(v));
    return v;
}

inline uint64_t readLe64(const uint8_t *p)
{
    uint64_t v = 0;
    memcpy(&v, p, sizeof(v));
    return v;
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

inline void decodeUtf16LeAscii(char *dst, size_t dstCap, const uint8_t *src, size_t byteLen)
{
    size_t out = 0;
    for (size_t i = 0; i + 1 < byteLen && out + 1 < dstCap; i += 2) {
        uint16_t ch = static_cast<uint16_t>(src[i] | (static_cast<uint16_t>(src[i + 1]) << 8));
        if (ch == 0) {
            break;
        }
        dst[out++] = (ch >= 0x20u && ch <= 0x7Eu) ? static_cast<char>(ch) : '?';
    }
    dst[out] = '\0';
}

inline bool isZeroBytes(const uint8_t *p, size_t len)
{
    uint8_t acc = 0;
    for (size_t i = 0; i < len; i++) {
        acc |= p[i];
    }
    return acc == 0;
}

inline void formatHex(const uint8_t *bytes, size_t len, char *out)
{
    static const char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[i * 2]     = kHex[(bytes[i] >> 4) & 0xFu];
        out[i * 2 + 1] = kHex[bytes[i] & 0xFu];
    }
    out[len * 2] = '\0';
}

class XringUfsRoController {
  public:
    uintptr_t ctrlBase = 0;
    uintptr_t sctrlBase = 0;
    uint8_t *utrlVa = nullptr;
    uint8_t *ucdVa = nullptr;
    uint8_t *dataVa = nullptr;
    uint64_t utrlPa = 0;
    uint64_t ucdPa = 0;
    uint64_t dataPa = 0;
    uint32_t origUtrlba = 0;
    uint32_t origUtrlbau = 0;
    uint32_t origUtrlrsr = 0;
    bool utrlAdopted = false;
    uint8_t nextTag = 1u;

    uint32_t read32(uint32_t off) const
    {
        /* Guardrail: offset 0x0CC (UFS_SECURITY) triggers TrustZone abort on XRING O1. */
        if (off == 0x0CCu) {
            return 0xDEAD00CCu;
        }
        uint32_t v = *reinterpret_cast<volatile uint32_t *>(ctrlBase + off);
        __asm__ volatile("dsb ld" ::: "memory");
        return v;
    }

    void write32(uint32_t off, uint32_t val) const
    {
        if (off == 0x0CCu) {
            return;
        }
        __asm__ volatile("dsb st" ::: "memory");
        *reinterpret_cast<volatile uint32_t *>(ctrlBase + off) = val;
        __asm__ volatile("dsb sy" ::: "memory");
    }

    uint32_t readSctrl32(uint32_t off) const
    {
        if (!sctrlBase) {
            return 0;
        }
        uint32_t v = *reinterpret_cast<volatile uint32_t *>(sctrlBase + off);
        __asm__ volatile("dsb ld" ::: "memory");
        return v;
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

    bool dmeGet(uint16_t attrId, uint16_t selector, uint32_t *outVal, uint32_t *outRc) const
    {
        /* Honor UFSHCD_QUIRK_DELAY_BEFORE_DME_CMDS from XRING O1 vendor driver. */
        IODelay(1000);
        if (!pollMask(kRegHcs, kHcsUcrdy, kHcsUcrdy, 50, 10)) {
            if (outRc) *outRc = 0xFEu;
            return false;
        }
        write32(kRegIs, kIsUccs);
        write32(kRegUicarg1, (static_cast<uint32_t>(attrId) << 16) | selector);
        write32(kRegUicarg2, 0u);
        write32(kRegUicarg3, 0u);
        write32(kRegUiccmd, kUicDmeGet);
        if (!pollMask(kRegIs, kIsUccs, kIsUccs, 50, 10)) {
            if (outRc) *outRc = 0xFDu;
            return false;
        }
        write32(kRegIs, kIsUccs);
        uint32_t rc = read32(kRegUicarg2) & 0xFFu;
        uint32_t val = read32(kRegUicarg3);
        if (outRc) *outRc = rc;
        if (outVal) *outVal = val;
        return rc == 0u;
    }

    bool adoptUtrl()
    {
        origUtrlba = read32(kRegUtrlba);
        origUtrlbau = read32(kRegUtrlbau);
        origUtrlrsr = read32(kRegUtrlrsr);

        if (origUtrlrsr & 1u) {
            write32(kRegUtrlrsr, 0u);
            if (!pollMask(kRegUtrlrsr, 1u, 0u, 50, 10)) {
                kprintf("[XRING_UFS_RO] FAIL: UTRLRSR did not stop (rsr=0x%x)\n", read32(kRegUtrlrsr));
                return false;
            }
        }
        write32(kRegUtrlcnr, 0xFFFFFFFFu);
        uint32_t is = read32(kRegIs);
        if (is != 0u) {
            write32(kRegIs, is);
        }
        write32(kRegUtrlba, static_cast<uint32_t>(utrlPa & 0xFFFFFFFFULL));
        write32(kRegUtrlbau, static_cast<uint32_t>(utrlPa >> 32));
        write32(kRegUtrlrsr, 1u);
        if (!pollMask(kRegUtrlrsr, 1u, 1u, 50, 10) || !pollMask(kRegHcs, kHcsUtrlrdy, kHcsUtrlrdy, 50, 10)) {
            kprintf("[XRING_UFS_RO] FAIL: UTRL failed to start (rsr=0x%x hcs=0x%x)\n",
                    read32(kRegUtrlrsr), read32(kRegHcs));
            restoreUtrl();
            return false;
        }
        utrlAdopted = true;
        return true;
    }

    void restoreUtrl()
    {
        if (!ctrlBase) {
            return;
        }
        write32(kRegUtrlrsr, 0u);
        (void)pollMask(kRegUtrlrsr, 1u, 0u, 50, 10);
        write32(kRegUtrlcnr, 0xFFFFFFFFu);
        uint32_t is = read32(kRegIs);
        if (is != 0u) {
            write32(kRegIs, is);
        }
        write32(kRegUtrlba, origUtrlba);
        write32(kRegUtrlbau, origUtrlbau);
        if (origUtrlrsr & 1u) {
            write32(kRegUtrlrsr, 1u);
            (void)pollMask(kRegUtrlrsr, 1u, 1u, 50, 10);
        }
        utrlAdopted = false;
    }

    uint8_t allocTag()
    {
        uint8_t t = nextTag++;
        if (nextTag == 0u) {
            nextTag = 1u;
        }
        return t;
    }

    bool submitSlot0AndWait(uint32_t dataLen, uint8_t *outOcs)
    {
        cleanToMemory(utrlVa, 64u);
        cleanToMemory(ucdVa, 2048u);
        if (dataLen > 0u) {
            cleanToMemory(dataVa, dataLen);
        }

        write32(kRegIs, kIsUtrcs);
        write32(kRegUtrlcnr, 1u);
        write32(kRegUtrldbr, 1u);

        bool done = pollMask(kRegUtrldbr, 1u, 0u, 250, 10);
        if (!done) {
            kprintf("[XRING_UFS_RO] TIMEOUT slot0: dbr=0x%x cnr=0x%x is=0x%x hcs=0x%x uec=0x%x/0x%x/0x%x/0x%x/0x%x\n",
                    read32(kRegUtrldbr), read32(kRegUtrlcnr), read32(kRegIs), read32(kRegHcs),
                    read32(kRegUecpa), read32(kRegUecdl), read32(kRegUecn), read32(kRegUect), read32(kRegUecdme));
            write32(kRegUtrlclr, ~1u);
            (void)pollMask(kRegUtrldbr, 1u, 0u, 50, 10);
            if (outOcs) *outOcs = 0xFFu;
            return false;
        }

        write32(kRegUtrlcnr, 1u);
        write32(kRegIs, kIsUtrcs);

        cleanToMemory(utrlVa, 64u);
        cleanToMemory(ucdVa, 2048u);
        if (dataLen > 0u) {
            cleanToMemory(dataVa, dataLen);
        }

        const auto *utrd = reinterpret_cast<const UtrdSlot *>(utrlVa);
        uint8_t ocs = static_cast<uint8_t>(utrd->dw[2] & 0xFFu);
        if (outOcs) *outOcs = ocs;
        return ocs == kOcsSuccess;
    }

    bool execNopOut(uint8_t *outOcs, uint8_t *outRspTxn, uint8_t *outRspCode, uint8_t *outTag)
    {
        bzero(utrlVa, sizeof(UtrdSlot));
        bzero(ucdVa, 2048u);

        uint8_t tag = allocTag();
        auto *utrd = reinterpret_cast<UtrdSlot *>(utrlVa);
        utrd->dw[0] = kUtrdCmdTypeUfs | kUtrdNoData | kUtrdInterrupt;
        utrd->dw[2] = kOcsInvalid;
        utrd->dw[4] = static_cast<uint32_t>(ucdPa & 0xFFFFFFFFULL);
        utrd->dw[5] = static_cast<uint32_t>(ucdPa >> 32);
        utrd->dw[6] = ((kUcdRspOffset / 4u) << 16) | (kUcdRspBytes / 4u);
        utrd->dw[7] = ((kUcdPrdtOffset / 4u) << 16) | 0u;

        uint8_t *req = ucdVa + kUcdReqOffset;
        req[0] = kUpiuNopOut;
        req[3] = tag;

        uint8_t ocs = 0xFFu;
        bool ok = submitSlot0AndWait(0u, &ocs);
        const uint8_t *rsp = ucdVa + kUcdRspOffset;
        uint8_t rspTxn = rsp[0] & 0x3Fu;
        uint8_t rspCode = rsp[6];
        if (outOcs) *outOcs = ocs;
        if (outRspTxn) *outRspTxn = rspTxn;
        if (outRspCode) *outRspCode = rspCode;
        if (outTag) *outTag = rsp[3];
        return ok && rspTxn == kUpiuNopIn && rspCode == 0u;
    }

    bool execScsiRead(uint8_t lun, const uint8_t *cdb, size_t cdbLen, uint32_t dataLen,
                      uint8_t *outOcs, uint8_t *outScsiStatus, uint8_t *outSenseKey)
    {
        /* Defense-in-depth read-only CDB allow-list. */
        if (!cdb || cdbLen == 0 || cdbLen > 16u || dataLen == 0u || dataLen > kDataBufBytes || (dataLen & 3u) != 0u) {
            return false;
        }
        bool allowed = (cdb[0] == kScsiInquiry) ||
                       (cdb[0] == kScsiRead10) ||
                       (cdb[0] == kScsiServiceAction && cdbLen >= 2u && (cdb[1] & 0x1Fu) == kSaReadCapacity16);
        if (!allowed) {
            kprintf("[XRING_UFS_RO] BLOCKED non-read CDB opcode 0x%02x\n", cdb[0]);
            return false;
        }

        for (unsigned attempt = 0; attempt < 3u; attempt++) {
            bzero(utrlVa, sizeof(UtrdSlot));
            bzero(ucdVa, 2048u);
            bzero(dataVa, dataLen);

            uint8_t tag = allocTag();
            auto *utrd = reinterpret_cast<UtrdSlot *>(utrlVa);
            utrd->dw[0] = kUtrdCmdTypeUfs | kUtrdDevToHost | kUtrdInterrupt;
            utrd->dw[2] = kOcsInvalid;
            utrd->dw[4] = static_cast<uint32_t>(ucdPa & 0xFFFFFFFFULL);
            utrd->dw[5] = static_cast<uint32_t>(ucdPa >> 32);
            utrd->dw[6] = ((kUcdRspOffset / 4u) << 16) | (kUcdRspBytes / 4u);
            utrd->dw[7] = ((kUcdPrdtOffset / 4u) << 16) | 1u;

            uint8_t *req = ucdVa + kUcdReqOffset;
            req[0] = kUpiuCommand;
            req[1] = kUpiuFlagRead;
            req[2] = lun;
            req[3] = tag;
            writeBe32(req + 12, dataLen);
            memcpy(req + 16, cdb, cdbLen);

            auto *prdt = reinterpret_cast<PrdtEntry *>(ucdVa + kUcdPrdtOffset);
            prdt->baseLo = static_cast<uint32_t>(dataPa & 0xFFFFFFFFULL);
            prdt->baseHi = static_cast<uint32_t>(dataPa >> 32);
            prdt->reserved = 0u;
            prdt->byteCountMinus1 = (dataLen - 1u) & 0x3FFFFu;

            uint8_t ocs = 0xFFu;
            bool ok = submitSlot0AndWait(dataLen, &ocs);
            const uint8_t *rsp = ucdVa + kUcdRspOffset;
            uint8_t rspTxn = rsp[0] & 0x3Fu;
            uint8_t rspCode = rsp[6];
            uint8_t scsiStatus = rsp[7];
            uint8_t senseKey = 0u;
            if (scsiStatus == 0x02u) {
                uint16_t senseLen = readBe16(rsp + 32);
                if (senseLen >= 14u) {
                    senseKey = rsp[34 + 2] & 0x0Fu;
                }
            }
            if (outOcs) *outOcs = ocs;
            if (outScsiStatus) *outScsiStatus = scsiStatus;
            if (outSenseKey) *outSenseKey = senseKey;

            if (ok && rspTxn == kUpiuResponse && rspCode == 0u && scsiStatus == 0x00u) {
                return true;
            }
            if (ok && rspTxn == kUpiuResponse && rspCode == 0u && scsiStatus == 0x02u && senseKey == 0x06u && attempt < 2u) {
                kprintf("[XRING_UFS_RO] lun%u cdb=0x%02x UNIT_ATTENTION (sk=0x%x asc=0x%02x/0x%02x), retrying\n",
                        lun, cdb[0], senseKey, rsp[34 + 12], rsp[34 + 13]);
                continue;
            }
            return false;
        }
        return false;
    }

    bool scsiInquiry(uint8_t lun, char *vendor, size_t vCap, char *product, size_t pCap, char *rev, size_t rCap,
                     uint8_t *outOcs, uint8_t *outStatus)
    {
        uint8_t cdb[16] = {};
        cdb[0] = kScsiInquiry;
        cdb[4] = 96u;
        uint8_t sk = 0;
        if (!execScsiRead(lun, cdb, 6u, 96u, outOcs, outStatus, &sk)) {
            return false;
        }
        trimCopyAscii(vendor, vCap, dataVa + 8, 8);
        trimCopyAscii(product, pCap, dataVa + 16, 16);
        trimCopyAscii(rev, rCap, dataVa + 32, 4);
        return true;
    }

    bool scsiReadCapacity16(uint8_t lun, uint64_t *outLastLba, uint32_t *outBlkSize,
                            uint8_t *outOcs, uint8_t *outStatus)
    {
        uint8_t cdb[16] = {};
        cdb[0] = kScsiServiceAction;
        cdb[1] = kSaReadCapacity16;
        writeBe32(cdb + 10, 32u);
        uint8_t sk = 0;
        if (!execScsiRead(lun, cdb, 16u, 32u, outOcs, outStatus, &sk)) {
            return false;
        }
        if (outLastLba) *outLastLba = readBe64(dataVa);
        if (outBlkSize) *outBlkSize = readBe32(dataVa + 8);
        return true;
    }

    bool scsiRead10(uint8_t lun, uint32_t lba, uint16_t blocks, uint32_t blkSize,
                    uint8_t *outOcs, uint8_t *outStatus)
    {
        uint32_t bytes = static_cast<uint32_t>(blocks) * blkSize;
        uint8_t cdb[16] = {};
        cdb[0] = kScsiRead10;
        writeBe32(cdb + 2, lba);
        cdb[7] = static_cast<uint8_t>((blocks >> 8) & 0xFFu);
        cdb[8] = static_cast<uint8_t>(blocks & 0xFFu);
        uint8_t sk = 0;
        return execScsiRead(lun, cdb, 10u, bytes, outOcs, outStatus, &sk);
    }
};

struct UtrlRestoreGuard {
    XringUfsRoController *ctrl;
    ~UtrlRestoreGuard()
    {
        if (ctrl && ctrl->utrlAdopted) {
            ctrl->restoreUtrl();
        }
    }
};

bool lookupUfshcRegions(uint64_t *ctrlPa, uint64_t *ctrlSz, uint64_t *sctrlPa, uint64_t *sctrlSz)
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
    uint64_t regions[8] = {};
    bool valid = (ranges != nullptr) && (ranges->getLength() == sizeof(bus)) &&
                 (reg != nullptr) && (reg->getLength() >= 6u * sizeof(uint64_t)) &&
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
        kprintf("[XRING_UFS_RO] FAIL: invalid /arm-io/ufshc properties\n");
        return false;
    }

    auto translate = [&](uint64_t off, uint64_t sz, uint64_t *outPa, uint64_t *outSz) -> bool {
        if (off < bus[0] || (off - bus[0]) > bus[2] || sz == 0 || sz > bus[2] - (off - bus[0])) {
            return false;
        }
        *outPa = bus[1] + (off - bus[0]);
        *outSz = sz;
        return true;
    };

    /* reg[0..1] = ufs_ctrl_mem, reg[2..3] = mcq, reg[4..5] = ufs_sctrl_mem */
    if (!translate(regions[0], regions[1], ctrlPa, ctrlSz) ||
        !translate(regions[4], regions[5], sctrlPa, sctrlSz)) {
        kprintf("[XRING_UFS_RO] FAIL: /arm-io/ufshc reg outside /arm-io ranges\n");
        return false;
    }
    return (*ctrlSz >= 0x400u) && (*sctrlSz >= 0x100u);
}

} // namespace

extern "C" void xring_ufs_ro_selftest(void)
{
    unsigned int enabled = 0;
    if (!PE_parse_boot_argn("xring-ufs-ro", &enabled, sizeof(enabled)) || enabled == 0u) {
        return;
    }

    uint64_t ctrlPa = 0, ctrlSz = 0, sctrlPa = 0, sctrlSz = 0;
    if (!lookupUfshcRegions(&ctrlPa, &ctrlSz, &sctrlPa, &sctrlSz)) {
        kprintf("[XRING_UFS_RO] skipped (no /arm-io/ufshc in ADT)\n");
        xring_ufs_ro_status = 1u;
        return;
    }

    OSSharedPtr<IOMemoryDescriptor> ctrlDesc(
        IOMemoryDescriptor::withPhysicalAddress(ctrlPa, ctrlSz, kIODirectionInOut), OSNoRetain);
    OSSharedPtr<IOMemoryDescriptor> sctrlDesc(
        IOMemoryDescriptor::withPhysicalAddress(sctrlPa, sctrlSz, kIODirectionInOut), OSNoRetain);
    if (!ctrlDesc || !sctrlDesc) {
        kprintf("[XRING_UFS_RO] FAIL: MMIO descriptor alloc failed\n");
        xring_ufs_ro_status = 2u;
        return;
    }

    OSSharedPtr<IOMemoryMap> ctrlMap(ctrlDesc->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
    OSSharedPtr<IOMemoryMap> sctrlMap(sctrlDesc->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
    if (!ctrlMap || !sctrlMap) {
        kprintf("[XRING_UFS_RO] FAIL: MMIO map failed\n");
        xring_ufs_ro_status = 3u;
        return;
    }

    XringUfsRoController ufs;
    ufs.ctrlBase = static_cast<uintptr_t>(ctrlMap->getVirtualAddress());
    ufs.sctrlBase = static_cast<uintptr_t>(sctrlMap->getVirtualAddress());

    uint32_t cap = ufs.read32(kRegCap);
    uint32_t ver = ufs.read32(kRegVer);
    uint32_t hce = ufs.read32(kRegHce);
    uint32_t hcs = ufs.read32(kRegHcs);
    uint32_t cfg = ufs.read32(kRegConfig);
    uint32_t dbr = ufs.read32(kRegUtrldbr);
    uint32_t rsr = ufs.read32(kRegUtrlrsr);
    uint32_t hclkdiv = ufs.read32(kRegHclkdiv);
    uint32_t sctrlStat = ufs.readSctrl32(kSctrlHcStat);

    kprintf("[XRING_UFS_RO] ctrl pa=0x%llx cap=0x%08x ver=0x%08x hce=0x%x hcs=0x%x cfg=0x%x dbr=0x%x rsr=0x%x hclkdiv=%u sctrl_stat=0x%x\n",
            static_cast<unsigned long long>(ctrlPa), cap, ver, hce, hcs, cfg, dbr, rsr, hclkdiv, sctrlStat);

    if ((cap & kCapAs64) == 0u || (hce & 1u) == 0u || (hcs & kHcsReadyMask) != kHcsReadyMask ||
        (cfg & 1u) != 0u || dbr != 0u) {
        kprintf("[XRING_UFS_RO] FAIL: unexpected handoff state (require AS64=1 HCE=1 HCS&0xF=0xF QT=0 DBR=0)\n");
        xring_ufs_ro_status = 4u;
        return;
    }

    /* 1. Read-only UniPro DME_GET link telemetry. */
    uint32_t txLanes = 0, rxLanes = 0, txGear = 0, rxGear = 0, hsSeries = 0, pwrMode = 0, maxRxGear = 0;
    uint32_t rc0 = 0, rc1 = 0, rc2 = 0, rc3 = 0, rc4 = 0, rc5 = 0, rc6 = 0;
    bool dmeOk = ufs.dmeGet(0x1560u, 0u, &txLanes, &rc0) &&
                 ufs.dmeGet(0x1580u, 0u, &rxLanes, &rc1) &&
                 ufs.dmeGet(0x1568u, 0u, &txGear, &rc2) &&
                 ufs.dmeGet(0x1583u, 0u, &rxGear, &rc3) &&
                 ufs.dmeGet(0x156Au, 0u, &hsSeries, &rc4) &&
                 ufs.dmeGet(0x1571u, 0u, &pwrMode, &rc5) &&
                 ufs.dmeGet(0x1587u, 0u, &maxRxGear, &rc6);
    kprintf("[XRING_UFS_RO] link ok=%u tx_lanes=%u rx_lanes=%u tx_gear=G%u rx_gear=G%u series=%u pwr=0x%02x max_rx_gear=G%u rc=%u/%u/%u/%u/%u/%u/%u\n",
            dmeOk ? 1u : 0u, txLanes, rxLanes, txGear, rxGear, hsSeries, pwrMode, maxRxGear,
            rc0, rc1, rc2, rc3, rc4, rc5, rc6);

    /* 2. Allocate 4 KiB-aligned WriteCombine physically contiguous DMA buffers. */
    constexpr IOOptionBits kDmaOpts = static_cast<IOOptionBits>(kIODirectionInOut) |
                                      static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                                      static_cast<IOOptionBits>(kIOMapWriteCombineCache);
    OSSharedPtr<IOBufferMemoryDescriptor> utrlBuf(
        IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kDmaOpts, 4096u, 4096u), OSNoRetain);
    OSSharedPtr<IOBufferMemoryDescriptor> ucdBuf(
        IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kDmaOpts, 4096u, 4096u), OSNoRetain);
    OSSharedPtr<IOBufferMemoryDescriptor> dataBuf(
        IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kDmaOpts, kDataBufBytes, 4096u), OSNoRetain);
    if (!utrlBuf || !ucdBuf || !dataBuf) {
        kprintf("[XRING_UFS_RO] FAIL: DMA buffer allocation failed\n");
        xring_ufs_ro_status = 5u;
        return;
    }

    IOByteCount utrlSeg = 0, ucdSeg = 0, dataSeg = 0;
    ufs.utrlPa = utrlBuf->getPhysicalSegment(0, &utrlSeg);
    ufs.ucdPa  = ucdBuf->getPhysicalSegment(0, &ucdSeg);
    ufs.dataPa = dataBuf->getPhysicalSegment(0, &dataSeg);
    ufs.utrlVa = static_cast<uint8_t *>(utrlBuf->getBytesNoCopy());
    ufs.ucdVa  = static_cast<uint8_t *>(ucdBuf->getBytesNoCopy());
    ufs.dataVa = static_cast<uint8_t *>(dataBuf->getBytesNoCopy());

    if (!ufs.utrlPa || !ufs.ucdPa || !ufs.dataPa ||
        utrlSeg < 4096u || ucdSeg < 4096u || dataSeg < kDataBufBytes ||
        (ufs.utrlPa & 0xFFFu) != 0u || (ufs.ucdPa & 0xFFFu) != 0u || (ufs.dataPa & 0xFFFu) != 0u) {
        kprintf("[XRING_UFS_RO] FAIL: DMA segment invalid utrl=0x%llx(%llu) ucd=0x%llx(%llu) data=0x%llx(%llu)\n",
                static_cast<unsigned long long>(ufs.utrlPa), static_cast<unsigned long long>(utrlSeg),
                static_cast<unsigned long long>(ufs.ucdPa), static_cast<unsigned long long>(ucdSeg),
                static_cast<unsigned long long>(ufs.dataPa), static_cast<unsigned long long>(dataSeg));
        xring_ufs_ro_status = 6u;
        return;
    }
    bzero(ufs.utrlVa, 4096u);
    bzero(ufs.ucdVa, 4096u);
    bzero(ufs.dataVa, kDataBufBytes);
    cleanToMemory(ufs.utrlVa, 4096u);
    cleanToMemory(ufs.ucdVa, 4096u);
    cleanToMemory(ufs.dataVa, kDataBufBytes);
    kprintf("[XRING_UFS_RO] dma utrl_pa=0x%llx ucd_pa=0x%llx data_pa=0x%llx\n",
            static_cast<unsigned long long>(ufs.utrlPa),
            static_cast<unsigned long long>(ufs.ucdPa),
            static_cast<unsigned long long>(ufs.dataPa));

    /* 3. Adopt UTRL with guaranteed RAII restoration to EDK2-XRING state. */
    if (!ufs.adoptUtrl()) {
        xring_ufs_ro_status = 7u;
        return;
    }
    UtrlRestoreGuard restoreGuard{&ufs};

    /* 4. NOP OUT -> NOP IN round-trip. */
    uint8_t ocs = 0xFFu, rspTxn = 0, rspCode = 0xFFu, rspTag = 0;
    if (!ufs.execNopOut(&ocs, &rspTxn, &rspCode, &rspTag)) {
        kprintf("[XRING_UFS_RO] FAIL: NOP OUT ocs=0x%02x txn=0x%02x rsp=0x%02x tag=0x%02x\n",
                ocs, rspTxn, rspCode, rspTag);
        xring_ufs_ro_status = 8u;
        return;
    }
    kprintf("[XRING_UFS_RO] nop ocs=0x%02x txn=0x%02x rsp=0x%02x tag=0x%02x\n", ocs, rspTxn, rspCode, rspTag);

    /* 5. Read-only INQUIRY + READ CAPACITY (16) inventory across LUN 0..3. */
    char lun2Vendor[16] = {}, lun2Product[24] = {}, lun2Rev[8] = {};
    uint64_t lun2LastLba = 0;
    uint32_t lun2BlkSize = 0;
    bool lun2Ready = false;

    for (uint8_t lun = 0u; lun < 4u; lun++) {
        char v[16] = {}, p[24] = {}, r[8] = {};
        uint8_t status = 0xFFu;
        if (!ufs.scsiInquiry(lun, v, sizeof(v), p, sizeof(p), r, sizeof(r), &ocs, &status)) {
            kprintf("[XRING_UFS_RO] lun%u inquiry failed (ocs=0x%02x status=0x%02x)\n", lun, ocs, status);
            continue;
        }
        uint64_t lastLba = 0;
        uint32_t blkSize = 0;
        if (!ufs.scsiReadCapacity16(lun, &lastLba, &blkSize, &ocs, &status)) {
            kprintf("[XRING_UFS_RO] lun%u inquiry='%s %s %s' readcap16 failed (ocs=0x%02x status=0x%02x)\n",
                    lun, v, p, r, ocs, status);
            continue;
        }
        kprintf("[XRING_UFS_RO] lun%u inquiry='%s %s %s' blksize=%u last_lba=0x%llx (%llu blocks)\n",
                lun, v, p, r, blkSize, static_cast<unsigned long long>(lastLba),
                static_cast<unsigned long long>(lastLba + 1ULL));
        if (lun == kPrimaryLun) {
            memcpy(lun2Vendor, v, sizeof(lun2Vendor));
            memcpy(lun2Product, p, sizeof(lun2Product));
            memcpy(lun2Rev, r, sizeof(lun2Rev));
            lun2LastLba = lastLba;
            lun2BlkSize = blkSize;
            lun2Ready = true;
        }
    }

    if (!lun2Ready || lun2BlkSize != 4096u || lun2LastLba < 8ULL) {
        kprintf("[XRING_UFS_RO] FAIL: LUN 2 invalid (ready=%u blk=%u last_lba=0x%llx)\n",
                lun2Ready ? 1u : 0u, lun2BlkSize, static_cast<unsigned long long>(lun2LastLba));
        xring_ufs_ro_status = 9u;
        return;
    }
    xring_ufs_ro_lun2_blksize = lun2BlkSize;
    xring_ufs_ro_lun2_last_lba = lun2LastLba;

    /* 6. Read-only READ (10) of LUN 2 LBA 0 (Protective MBR). */
    uint8_t scsiStatus = 0xFFu;
    if (!ufs.scsiRead10(kPrimaryLun, 0u, 1u, lun2BlkSize, &ocs, &scsiStatus)) {
        kprintf("[XRING_UFS_RO] FAIL: READ(10) LBA 0 ocs=0x%02x status=0x%02x\n", ocs, scsiStatus);
        xring_ufs_ro_status = 10u;
        return;
    }
    uint8_t pmbrType = ufs.dataVa[450];
    uint8_t sig0 = ufs.dataVa[510];
    uint8_t sig1 = ufs.dataVa[511];
    kprintf("[XRING_UFS_RO] lun2 lba0 pmbr_sig=0x%02x%02x part0_type=0x%02x\n", sig0, sig1, pmbrType);
    if (sig0 != 0x55u || sig1 != 0xAAu || pmbrType != 0xEEu) {
        kprintf("[XRING_UFS_RO] FAIL: invalid Protective MBR on LUN 2 LBA 0\n");
        xring_ufs_ro_status = 11u;
        return;
    }

    /* 7. Read-only READ (10) of LUN 2 LBA 1 (GPT header) + full 4 KiB SHA-256. */
    if (!ufs.scsiRead10(kPrimaryLun, 1u, 1u, lun2BlkSize, &ocs, &scsiStatus)) {
        kprintf("[XRING_UFS_RO] FAIL: READ(10) LBA 1 ocs=0x%02x status=0x%02x\n", ocs, scsiStatus);
        xring_ufs_ro_status = 12u;
        return;
    }
    bool gptSigOk = (memcmp(ufs.dataVa, "EFI PART", 8u) == 0);
    uint32_t hdrSize = readLe32(ufs.dataVa + 12);
    uint32_t hdrCrc  = readLe32(ufs.dataVa + 16);
    uint64_t myLba   = readLe64(ufs.dataVa + 24);
    uint64_t altLba  = readLe64(ufs.dataVa + 32);
    uint64_t firstUsable = readLe64(ufs.dataVa + 40);
    uint64_t lastUsable  = readLe64(ufs.dataVa + 48);
    uint64_t entryLba    = readLe64(ufs.dataVa + 72);
    uint32_t numEntries  = readLe32(ufs.dataVa + 80);
    uint32_t entrySize   = readLe32(ufs.dataVa + 84);
    uint32_t entriesCrc  = readLe32(ufs.dataVa + 88);

    SHA256_CTX sha;
    SHA256_Init(&sha);
    SHA256_Update(&sha, ufs.dataVa, lun2BlkSize);
    SHA256_Final(xring_ufs_ro_lba1_sha256, &sha);
    char shaHex[65] = {};
    formatHex(xring_ufs_ro_lba1_sha256, 32u, shaHex);
    bool shaExact = (memcmp(xring_ufs_ro_lba1_sha256, kExpectedLba1Sha256, 32u) == 0);

    kprintf("[XRING_UFS_RO] lun2 lba1 gpt=%u hdr_sz=%u crc=0x%08x my=%llu alt=0x%llx usable=%llu..%llu entries=%u@lba%llu(sz=%u,crc=0x%08x)\n",
            gptSigOk ? 1u : 0u, hdrSize, hdrCrc,
            static_cast<unsigned long long>(myLba), static_cast<unsigned long long>(altLba),
            static_cast<unsigned long long>(firstUsable), static_cast<unsigned long long>(lastUsable),
            numEntries, static_cast<unsigned long long>(entryLba), entrySize, entriesCrc);
    kprintf("[XRING_UFS_RO] lun2 lba1 sha256=%s match_android=%u\n", shaHex, shaExact ? 1u : 0u);

    if (!gptSigOk || hdrSize != 92u || myLba != 1ULL || altLba != lun2LastLba || entrySize != 128u || !shaExact) {
        kprintf("[XRING_UFS_RO] FAIL: GPT header or SHA-256 mismatch\n");
        xring_ufs_ro_status = 13u;
        return;
    }

    /* 8. Multi-block READ (10) of GPT partition entries (3 blocks = 12 KiB = up to 96 entries). */
    uint32_t entryBlocks = ((numEntries * entrySize) + lun2BlkSize - 1u) / lun2BlkSize;
    if (entryBlocks == 0u || entryBlocks > 4u || entryLba > 0xFFFFFFFFULL) {
        kprintf("[XRING_UFS_RO] FAIL: unsupported GPT entry span (%u blocks @ %llu)\n",
                entryBlocks, static_cast<unsigned long long>(entryLba));
        xring_ufs_ro_status = 14u;
        return;
    }
    if (!ufs.scsiRead10(kPrimaryLun, static_cast<uint32_t>(entryLba), static_cast<uint16_t>(entryBlocks),
                        lun2BlkSize, &ocs, &scsiStatus)) {
        kprintf("[XRING_UFS_RO] FAIL: READ(10) GPT entries ocs=0x%02x status=0x%02x\n", ocs, scsiStatus);
        xring_ufs_ro_status = 15u;
        return;
    }

    uint32_t activeParts = 0;
    uint64_t userFirst = 0, userLast = 0;
    uint64_t bootAFirst = 0, bootALast = 0;
    uint64_t bootBFirst = 0, bootBLast = 0;
    for (uint32_t i = 0; i < numEntries; i++) {
        const uint8_t *e = ufs.dataVa + static_cast<size_t>(i) * entrySize;
        if (isZeroBytes(e, 16u)) {
            continue;
        }
        activeParts++;
        uint64_t pFirst = readLe64(e + 32);
        uint64_t pLast  = readLe64(e + 40);
        char name[40] = {};
        decodeUtf16LeAscii(name, sizeof(name), e + 56, 72u);
        if (strcmp(name, "userdata") == 0) {
            userFirst = pFirst;
            userLast = pLast;
        } else if (strcmp(name, "boot_a") == 0) {
            bootAFirst = pFirst;
            bootALast = pLast;
        } else if (strcmp(name, "boot_b") == 0) {
            bootBFirst = pFirst;
            bootBLast = pLast;
        }
    }
    kprintf("[XRING_UFS_RO] gpt active=%u userdata=%llu..%llu boot_a=%llu..%llu boot_b=%llu..%llu\n",
            activeParts,
            static_cast<unsigned long long>(userFirst), static_cast<unsigned long long>(userLast),
            static_cast<unsigned long long>(bootAFirst), static_cast<unsigned long long>(bootALast),
            static_cast<unsigned long long>(bootBFirst), static_cast<unsigned long long>(bootBLast));

    if (userFirst != kExpectedUserFirst || userLast != kExpectedUserLast || bootAFirst == 0ULL || bootAFirst > 0xFFFFFFFFULL) {
        kprintf("[XRING_UFS_RO] FAIL: GPT userdata or boot_a bounds mismatch\n");
        xring_ufs_ro_status = 16u;
        return;
    }

    /* 9. Read-only READ (10) of boot_a header block to confirm live flash payload integrity. */
    if (!ufs.scsiRead10(kPrimaryLun, static_cast<uint32_t>(bootAFirst), 1u, lun2BlkSize, &ocs, &scsiStatus)) {
        kprintf("[XRING_UFS_RO] FAIL: READ(10) boot_a@%llu ocs=0x%02x status=0x%02x\n",
                static_cast<unsigned long long>(bootAFirst), ocs, scsiStatus);
        xring_ufs_ro_status = 17u;
        return;
    }
    bool androidMagicOk = (memcmp(ufs.dataVa, "ANDROID!", 8u) == 0);
    uint32_t bootKernelSz = readLe32(ufs.dataVa + 8);
    uint32_t bootRamdiskSz = readLe32(ufs.dataVa + 12);
    uint32_t bootHdrVer = readLe32(ufs.dataVa + 40);
    kprintf("[XRING_UFS_RO] boot_a@lba=%llu magic_ok=%u hdr_ver=%u kernel_sz=%u ramdisk_sz=%u\n",
            static_cast<unsigned long long>(bootAFirst), androidMagicOk ? 1u : 0u,
            bootHdrVer, bootKernelSz, bootRamdiskSz);

    if (!androidMagicOk || bootHdrVer != 4u || bootKernelSz == 0u) {
        kprintf("[XRING_UFS_RO] FAIL: boot_a ANDROID! v4 header mismatch\n");
        xring_ufs_ro_status = 18u;
        return;
    }

    xring_ufs_ro_status = 100u;
    kprintf("[XRING_UFS_RO] PASS: lun2='%s %s %s' blk=%u last_lba=0x%llx gear=G%u/G%u(%ux%u) lba1_sha256=%.16s... userdata=%llu..%llu boot_a=ANDROID!(v%u,%u)\n",
            lun2Vendor, lun2Product, lun2Rev, lun2BlkSize, static_cast<unsigned long long>(lun2LastLba),
            txGear, rxGear, txLanes, rxLanes, shaHex,
            static_cast<unsigned long long>(userFirst), static_cast<unsigned long long>(userLast),
            bootHdrVer, bootKernelSz);
}
