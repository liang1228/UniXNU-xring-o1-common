#include "XringUsbFileCore.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static void test_crc32(void)
{
    const char *vec = "123456789";
    uint32_t c = xr_usb_file_crc32_finalize(
        xr_usb_file_crc32_update(0xFFFFFFFFu, (const uint8_t *)vec, 9u));
    assert(c == 0xCBF43926u);

    /* Split update */
    uint32_t c2 = 0xFFFFFFFFu;
    c2 = xr_usb_file_crc32_update(c2, (const uint8_t *)vec, 4u);
    c2 = xr_usb_file_crc32_update(c2, (const uint8_t *)(vec + 4), 5u);
    assert(xr_usb_file_crc32_finalize(c2) == 0xCBF43926u);
}

static void test_path_and_parse(void)
{
    uint64_t sz = 0;
    uint32_t crc = 0;
    char path[XR_USB_FILE_PATH_MAX] = {0};

    assert(xr_usb_file_parse_put(
        "file.put 30376353 0xdeadbeef /private/var/tmp/Kazumi.ipa",
        &sz, &crc, path, sizeof(path)));
    assert(sz == 30376353ULL);
    assert(crc == 0xDEADBEEFu);
    assert(strcmp(path, "/private/var/tmp/Kazumi.ipa") == 0);

    assert(xr_usb_file_parse_put(
        "file.put 34876642 0123abcd /private/var/mobile/Documents/LiLite-1.0.55.ipa",
        &sz, &crc, path, sizeof(path)));
    assert(sz == 34876642ULL);
    assert(crc == 0x0123ABCDu);

    /* Reject unsafe paths, traversal, nested dirs, oversized, zero size */
    assert(!xr_usb_file_parse_put("file.put 0 0 /private/var/tmp/a.ipa", &sz, &crc, path, sizeof(path)));
    assert(!xr_usb_file_parse_put("file.put 999999999 0 /private/var/tmp/a.ipa", &sz, &crc, path, sizeof(path)));
    assert(!xr_usb_file_parse_put("file.put 10 0 /etc/passwd", &sz, &crc, path, sizeof(path)));
    assert(!xr_usb_file_parse_put("file.put 10 0 /private/var/tmp/../etc/x", &sz, &crc, path, sizeof(path)));
    assert(!xr_usb_file_parse_put("file.put 10 0 /private/var/tmp/sub/a.ipa", &sz, &crc, path, sizeof(path)));
    assert(!xr_usb_file_parse_put("file.put 10 0 /private/var/tmp/", &sz, &crc, path, sizeof(path)));

    assert(xr_usb_file_parse_install("app.install /private/var/tmp/Kazumi.ipa", path, sizeof(path)));
    assert(strcmp(path, "/private/var/tmp/Kazumi.ipa") == 0);
    assert(!xr_usb_file_parse_install("app.install /private/var/tmp/not_ipa.txt", path, sizeof(path)));
    assert(!xr_usb_file_parse_install("app.install /System/Library/foo.ipa", path, sizeof(path)));
}

static void test_ring_wrap(void)
{
    uint8_t *ring = (uint8_t *)calloc(1u, XR_USB_FILE_RING_BYTES);
    assert(ring != NULL);

    uint32_t wr = 0xFFFFFF00u;
    uint32_t rd = 0xFFFFFF00u;
    uint8_t src[4096];
    uint8_t dst[4096];
    for (uint32_t i = 0u; i < sizeof(src); ++i) {
        src[i] = (uint8_t)((i * 37u) ^ 0xA5u);
    }

    /* Push across uint32_t wrap and ring boundary */
    for (int round = 0; round < 100; ++round) {
        uint32_t n = xr_usb_ring_push(ring, wr, rd, src, sizeof(src), &wr);
        assert(n == sizeof(src));
        assert(xr_usb_ring_used(wr, rd) == sizeof(src));
        uint32_t m = xr_usb_ring_pop(ring, wr, rd, dst, sizeof(dst), &rd);
        assert(m == sizeof(dst));
        assert(memcmp(src, dst, sizeof(src)) == 0);
        assert(xr_usb_ring_used(wr, rd) == 0u);
    }

    /* Fill to exact capacity and verify backpressure returns 0 */
    uint32_t total = 0u;
    while (total < XR_USB_FILE_RING_BYTES) {
        uint32_t n = xr_usb_ring_push(ring, wr, rd, src, sizeof(src), &wr);
        assert(n == sizeof(src));
        total += n;
    }
    assert(xr_usb_ring_free(wr, rd) == 0u);
    assert(xr_usb_ring_push(ring, wr, rd, src, 64u, &wr) == 0u);

    free(ring);
}

int main(void)
{
    test_crc32();
    test_path_and_parse();
    test_ring_wrap();
    printf("test_xring_usb_file_core: ALL PASS\n");
    return 0;
}
