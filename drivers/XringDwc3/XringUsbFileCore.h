// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringUsbFileCore.h — Pure C11 USB CDC-ACM File Upload & IPA Trigger Core
 *
 * Host-testable (ASan/UBSan) helper for:
 *   - Safe destination path validation (/private/var/tmp/ and /private/var/mobile/Documents/)
 *   - Strict command parsing: file.put <size> <crc32_hex> <path>, app.install <path>
 *   - Standard IEEE 802.3 CRC-32 (exact match to Python zlib.crc32)
 *   - Lock-free single-producer single-consumer (SPSC) 256 KiB ring math
 */
#ifndef XRING_USB_FILE_CORE_H
#define XRING_USB_FILE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XR_USB_FILE_MAX_BYTES   (128ULL * 1024ULL * 1024ULL)
#define XR_USB_FILE_PATH_MAX    160u
#define XR_USB_FILE_RING_BYTES  (256u * 1024u) /* Must be power of 2 */
#define XR_USB_FILE_RING_MASK   (XR_USB_FILE_RING_BYTES - 1u)

static inline uint32_t xr_usb_file_crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
    static const uint32_t kNibTbl[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
        0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
        0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
    };
    if (data == NULL) {
        return crc;
    }
    for (size_t i = 0u; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        crc = (crc >> 4u) ^ kNibTbl[crc & 0x0Fu];
        crc = (crc >> 4u) ^ kNibTbl[crc & 0x0Fu];
    }
    return crc;
}

static inline uint32_t xr_usb_file_crc32_finalize(uint32_t crc)
{
    return crc ^ 0xFFFFFFFFu;
}

static inline bool xr_usb_file_is_safe_char(char c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
        return true;
    }
    return (c == '/' || c == '.' || c == '_' || c == '-' || c == '+' || c == '@');
}

static inline bool xr_usb_file_path_is_safe(const char *path)
{
    static const char kPfxTmp[] = "/private/var/tmp/";
    static const char kPfxDoc[] = "/private/var/mobile/Documents/";
    if (path == NULL) {
        return false;
    }
    size_t len = strlen(path);
    if (len == 0u || len >= XR_USB_FILE_PATH_MAX) {
        return false;
    }
    size_t pfx_len = 0u;
    if (strncmp(path, kPfxTmp, sizeof(kPfxTmp) - 1u) == 0) {
        pfx_len = sizeof(kPfxTmp) - 1u;
    } else if (strncmp(path, kPfxDoc, sizeof(kPfxDoc) - 1u) == 0) {
        pfx_len = sizeof(kPfxDoc) - 1u;
    } else {
        return false;
    }
    if (len <= pfx_len || path[len - 1u] == '/') {
        return false;
    }
    for (size_t i = 0u; i < len; ++i) {
        if (!xr_usb_file_is_safe_char(path[i])) {
            return false;
        }
        if (i + 1u < len && path[i] == '.' && path[i + 1u] == '.') {
            return false;
        }
        if (i + 1u < len && path[i] == '/' && path[i + 1u] == '/') {
            return false;
        }
    }
    /* Restrict to flat file directly under the allowed directory (no deep nested subdir creation needed) */
    for (size_t i = pfx_len; i < len; ++i) {
        if (path[i] == '/') {
            return false;
        }
    }
    return true;
}

static inline bool xr_usb_file_parse_u64_dec(const char *s, size_t n, uint64_t *out)
{
    if (s == NULL || n == 0u || n > 12u || out == NULL) {
        return false;
    }
    uint64_t v = 0ULL;
    for (size_t i = 0u; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10ULL + (uint64_t)(s[i] - '0');
    }
    *out = v;
    return true;
}

static inline bool xr_usb_file_parse_u32_hex(const char *s, size_t n, uint32_t *out)
{
    if (s == NULL || n == 0u || out == NULL) {
        return false;
    }
    if (n >= 2u && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2u;
        n -= 2u;
    }
    if (n == 0u || n > 8u) {
        return false;
    }
    uint32_t v = 0u;
    for (size_t i = 0u; i < n; ++i) {
        uint32_t d = 0u;
        if (s[i] >= '0' && s[i] <= '9') {
            d = (uint32_t)(s[i] - '0');
        } else if (s[i] >= 'a' && s[i] <= 'f') {
            d = 10u + (uint32_t)(s[i] - 'a');
        } else if (s[i] >= 'A' && s[i] <= 'F') {
            d = 10u + (uint32_t)(s[i] - 'A');
        } else {
            return false;
        }
        v = (v << 4u) | d;
    }
    *out = v;
    return true;
}

static inline bool xr_usb_file_parse_put(const char *line, uint64_t *out_size,
                                         uint32_t *out_crc, char *out_path, size_t path_cap)
{
    static const char kCmd[] = "file.put ";
    if (line == NULL || out_size == NULL || out_crc == NULL || out_path == NULL || path_cap < 2u) {
        return false;
    }
    if (strncmp(line, kCmd, sizeof(kCmd) - 1u) != 0) {
        return false;
    }
    const char *p = line + (sizeof(kCmd) - 1u);
    while (*p == ' ') {
        ++p;
    }
    const char *sp1 = strchr(p, ' ');
    if (sp1 == NULL) {
        return false;
    }
    uint64_t sz = 0ULL;
    if (!xr_usb_file_parse_u64_dec(p, (size_t)(sp1 - p), &sz) ||
        sz == 0ULL || sz > XR_USB_FILE_MAX_BYTES) {
        return false;
    }
    const char *p2 = sp1 + 1;
    while (*p2 == ' ') {
        ++p2;
    }
    const char *sp2 = strchr(p2, ' ');
    if (sp2 == NULL) {
        return false;
    }
    uint32_t crc = 0u;
    if (!xr_usb_file_parse_u32_hex(p2, (size_t)(sp2 - p2), &crc)) {
        return false;
    }
    const char *p3 = sp2 + 1;
    while (*p3 == ' ') {
        ++p3;
    }
    if (!xr_usb_file_path_is_safe(p3)) {
        return false;
    }
    size_t plen = strlen(p3);
    if (plen + 1u > path_cap) {
        return false;
    }
    memcpy(out_path, p3, plen + 1u);
    *out_size = sz;
    *out_crc = crc;
    return true;
}

static inline bool xr_usb_file_parse_install(const char *line, char *out_path, size_t path_cap)
{
    static const char kCmd[] = "app.install ";
    if (line == NULL || out_path == NULL || path_cap < 2u) {
        return false;
    }
    if (strncmp(line, kCmd, sizeof(kCmd) - 1u) != 0) {
        return false;
    }
    const char *p = line + (sizeof(kCmd) - 1u);
    while (*p == ' ') {
        ++p;
    }
    if (!xr_usb_file_path_is_safe(p)) {
        return false;
    }
    size_t plen = strlen(p);
    if (plen < 5u || strcmp(p + plen - 4u, ".ipa") != 0 || plen + 1u > path_cap) {
        return false;
    }
    memcpy(out_path, p, plen + 1u);
    return true;
}

static inline uint32_t xr_usb_ring_used(uint32_t wr, uint32_t rd)
{
    return wr - rd;
}

static inline uint32_t xr_usb_ring_free(uint32_t wr, uint32_t rd)
{
    uint32_t used = wr - rd;
    return (used >= XR_USB_FILE_RING_BYTES) ? 0u : (XR_USB_FILE_RING_BYTES - used);
}

static inline uint32_t xr_usb_ring_push(uint8_t *ring, uint32_t wr, uint32_t rd,
                                        const uint8_t *src, uint32_t len, uint32_t *out_wr)
{
    uint32_t avail = xr_usb_ring_free(wr, rd);
    uint32_t n = (len > avail) ? avail : len;
    if (n == 0u || ring == NULL || src == NULL) {
        if (out_wr != NULL) *out_wr = wr;
        return 0u;
    }
    uint32_t pos = wr & XR_USB_FILE_RING_MASK;
    uint32_t first = XR_USB_FILE_RING_BYTES - pos;
    if (first > n) first = n;
    memcpy(ring + pos, src, first);
    if (n > first) {
        memcpy(ring, src + first, n - first);
    }
    if (out_wr != NULL) *out_wr = wr + n;
    return n;
}

static inline uint32_t xr_usb_ring_pop(const uint8_t *ring, uint32_t wr, uint32_t rd,
                                       uint8_t *dst, uint32_t max_len, uint32_t *out_rd)
{
    uint32_t avail = xr_usb_ring_used(wr, rd);
    uint32_t n = (max_len > avail) ? avail : max_len;
    if (n == 0u || ring == NULL || dst == NULL) {
        if (out_rd != NULL) *out_rd = rd;
        return 0u;
    }
    uint32_t pos = rd & XR_USB_FILE_RING_MASK;
    uint32_t first = XR_USB_FILE_RING_BYTES - pos;
    if (first > n) first = n;
    memcpy(dst, ring + pos, first);
    if (n > first) {
        memcpy(dst + first, ring, n - first);
    }
    if (out_rd != NULL) *out_rd = rd + n;
    return n;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_USB_FILE_CORE_H */
