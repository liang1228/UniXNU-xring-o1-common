#include "XringMt6639Crypto.h"

#include <assert.h>
#include <stdio.h>

static void hex_to_bytes(const char *hex, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        unsigned v = 0;
        sscanf(hex + i * 2, "%2x", &v);
        out[i] = (uint8_t)v;
    }
}

static void test_rfc6070_pbkdf2(void)
{
    /* RFC 6070 test vector 3: P="password", S="salt", c=4096, dkLen=20 */
    uint8_t dk[20], want[20];
    mt6639_pbkdf2_sha1((const uint8_t *)"password", 8u, (const uint8_t *)"salt", 4u, 4096u, dk, 20u);
    hex_to_bytes("4b007901b765489abead49d926f721d065a429c1", want, 20u);
    assert(memcmp(dk, want, 20u) == 0);

    /* IEEE 802.11i WPA2-PSK test vector: pass="password", ssid="IEEE" */
    uint8_t pmk[32], want_pmk[32];
    assert(mt6639_derive_wpa2_pmk((const uint8_t *)"IEEE", 4u, "password", 8u, pmk));
    hex_to_bytes("f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", want_pmk, 32u);
    assert(memcmp(pmk, want_pmk, 32u) == 0);

    /* Direct 64-hex PMK path (from iPadOS wifid cipher 6) */
    uint8_t pmk2[32];
    assert(mt6639_derive_wpa2_pmk((const uint8_t *)"ZTE", 3u,
        "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", 64u, pmk2));
    assert(memcmp(pmk2, want_pmk, 32u) == 0);
}

static void test_rfc3394_aes_unwrap(void)
{
    /* RFC 3394 Section 4.1: 128-bit KEK, 128-bit Key Data */
    uint8_t kek[16], wrapped[24], want[16], out[32];
    size_t out_len = 0u;
    hex_to_bytes("000102030405060708090A0B0C0D0E0F", kek, 16u);
    hex_to_bytes("1FA68B0A8112B447AEF34BD8FB5A7B829D3E862371D2CFE5", wrapped, 24u);
    hex_to_bytes("00112233445566778899AABBCCDDEEFF", want, 16u);
    assert(mt6639_aes_key_unwrap(kek, wrapped, 24u, out, sizeof(out), &out_len));
    assert(out_len == 16u);
    assert(memcmp(out, want, 16u) == 0);

    /* Corrupt 1 byte -> must fail IV check */
    wrapped[10] ^= 0x01u;
    assert(!mt6639_aes_key_unwrap(kek, wrapped, 24u, out, sizeof(out), &out_len));
}

static void test_eapol_4way_and_gtk(void)
{
    uint8_t pmk[32], aa[6] = {0x88,0x9e,0x96,0x2f,0x31,0xb7}, spa[6] = {0xf2,0x82,0x26,0x84,0x12,0xd9};
    uint8_t anonce[32], snonce[32], ptk[48];
    for (int i = 0; i < 32; ++i) { pmk[i] = (uint8_t)(i + 1); anonce[i] = (uint8_t)(0xA0 + i); snonce[i] = (uint8_t)(0x50 + i); }
    mt6639_derive_ptk_384(pmk, aa, spa, anonce, snonce, ptk);

    uint8_t replay[8] = {0,0,0,0,0,0,0,1};
    uint8_t m2[256];
    size_t m2_len = mt6639_eapol_build_m2(m2, sizeof(m2), ptk, replay, snonce, kMt6639Wpa2RsnIe, sizeof(kMt6639Wpa2RsnIe));
    assert(m2_len == 99u + 22u);
    assert(mt6639_eapol_verify_mic(ptk, m2, m2_len));

    Mt6639EapolKeyParsed parsed;
    assert(mt6639_eapol_parse(m2, m2_len, &parsed));
    assert(parsed.data_len == 22u);

    uint8_t m4[128];
    size_t m4_len = mt6639_eapol_build_m4(m4, sizeof(m4), ptk, replay);
    assert(m4_len == 99u);
    assert(mt6639_eapol_verify_mic(ptk, m4, m4_len));

    /* GTK KDE extraction */
    uint8_t kde[24] = {
        0xDD, 0x16, 0x00, 0x0F, 0xAC, 0x01, 0x01, 0x00,
        0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1A,0x1B,0x1C,0x1D,0x1E,0x1F
    };
    uint8_t gtk[32], gtk_len = 0, key_id = 0;
    assert(mt6639_eapol_extract_gtk(kde, sizeof(kde), gtk, &gtk_len, &key_id));
    assert(key_id == 1u && gtk_len == 16u && gtk[0] == 0x10u && gtk[15] == 0x1Fu);

    /* IGTK KDE extraction (0xDD, len=28, 00:0F:AC:09, kid=4, ipn[6], igtk[16]) */
    uint8_t ikde[30] = {
        0xDD, 0x1C, 0x00, 0x0F, 0xAC, 0x09, 0x04, 0x00,
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
        0xA0,0xA1,0xA2,0xA3,0xA4,0xA5,0xA6,0xA7,0xA8,0xA9,0xAA,0xAB,0xAC,0xAD,0xAE,0xAF
    };
    uint8_t igtk[16], ipn[6], ikid = 0u;
    assert(mt6639_eapol_extract_igtk(ikde, sizeof(ikde), igtk, ipn, &ikid));
    assert(ikid == 4u && ipn[0] == 1u && ipn[5] == 6u && igtk[0] == 0xA0u && igtk[15] == 0xAFu);
}

static void test_sha256_cmac_p256_sae(void)
{
    /* 1. FIPS 180-4 SHA-256 ("abc") */
    Mt6639Sha256Ctx sc;
    uint8_t d[32], want[32];
    mt6639_sha256_init(&sc);
    mt6639_sha256_update(&sc, (const uint8_t *)"abc", 3u);
    mt6639_sha256_final(&sc, d);
    hex_to_bytes("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", want, 32u);
    assert(memcmp(d, want, 32u) == 0);

    /* 2. RFC 4231 Test Case 2: HMAC-SHA256("Jefe", "what do ya want for nothing?") */
    mt6639_hmac_sha256((const uint8_t *)"Jefe", 4u,
                       (const uint8_t *)"what do ya want for nothing?", 28u, d);
    hex_to_bytes("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", want, 32u);
    assert(memcmp(d, want, 32u) == 0);

    /* 3. RFC 4493 Section 4: AES-128-CMAC (0B, 16B, 40B, 64B) */
    uint8_t k[16], msg[64], mac[16], emac[16];
    hex_to_bytes("2b7e151628aed2a6abf7158809cf4f3c", k, 16u);
    hex_to_bytes("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
                 "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710", msg, 64u);
    mt6639_aes128_cmac(k, msg, 0u, mac);
    hex_to_bytes("bb1d6929e95937287fa37d129b756746", emac, 16u); assert(memcmp(mac, emac, 16u) == 0);
    mt6639_aes128_cmac(k, msg, 16u, mac);
    hex_to_bytes("070a16b46b4d4144f79bdd9dd04a287c", emac, 16u); assert(memcmp(mac, emac, 16u) == 0);
    mt6639_aes128_cmac(k, msg, 40u, mac);
    hex_to_bytes("dfa66747de9ae63030ca32611497c827", emac, 16u); assert(memcmp(mac, emac, 16u) == 0);
    mt6639_aes128_cmac(k, msg, 64u, mac);
    hex_to_bytes("51f0bebf7e3b9d92fc49741779363cfe", emac, 16u); assert(memcmp(mac, emac, 16u) == 0);

    /* 4. P-256 Solinas multiplication edge cases: (p-1)*(p-1) == 1 (mod p), inv(x)*x == 1 */
    Mt6639U256 one, pm1, prod, inv;
    mt6639_u256_set_u32(&one, 1u);
    (void)mt6639_u256_sub_raw(&pm1, &kMt6639P256P, &one);
    mt6639_p256_mul(&prod, &pm1, &pm1);
    assert(mt6639_u256_cmp(&prod, &one) == 0);
    mt6639_p256_inv(&inv, &kMt6639P256B);
    mt6639_p256_mul(&prod, &inv, &kMt6639P256B);
    assert(mt6639_u256_cmp(&prod, &one) == 0);

    /* 5. Full 2-party WPA3-SAE (Group 19 P-256) H2E + H&P Commit/Confirm + WPA3 EAPOL CMAC */
    const uint8_t mac_sta[6] = { 0xAAu, 0x56u, 0xD4u, 0x35u, 0xC9u, 0xA7u };
    const uint8_t mac_ap[6]  = { 0x88u, 0x9Eu, 0x96u, 0x37u, 0x31u, 0xB7u };
    for (int h2e = 0; h2e <= 1; ++h2e) {
        Mt6639SaeCtx sta, ap;
        uint8_t s1[32], s2[32], c_sta[32], c_ap[32];
        memset(s1, 0x37, sizeof(s1));
        memset(s2, 0xC4, sizeof(s2));
        assert(mt6639_sae_prepare_commit(&sta, h2e != 0, (const uint8_t *)"ZTE_2F31B7_5G", 13u,
                                         "loeng20020209@", 14u, mac_sta, mac_ap, s1));
        assert(mt6639_sae_prepare_commit(&ap, h2e != 0, (const uint8_t *)"ZTE_2F31B7_5G", 13u,
                                         "loeng20020209@", 14u, mac_ap, mac_sta, s2));
        assert(mt6639_sae_process_peer_commit(&sta, ap.own_scalar_be, ap.own_element_be));
        assert(mt6639_sae_process_peer_commit(&ap, sta.own_scalar_be, sta.own_element_be));
        /* Reject reflection attack */
        assert(!mt6639_sae_process_peer_commit(&sta, sta.own_scalar_be, sta.own_element_be));
        assert(memcmp(sta.pmk, ap.pmk, 32u) == 0);
        assert(memcmp(sta.kck, ap.kck, 32u) == 0);
        assert(memcmp(sta.pmkid, ap.pmkid, 16u) == 0);
        mt6639_sae_compute_confirm(&sta, 1u, false, c_sta);
        mt6639_sae_compute_confirm(&ap, 1u, false, c_ap);
        assert(mt6639_sae_verify_peer_confirm(&sta, 1u, c_ap));
        assert(mt6639_sae_verify_peer_confirm(&ap, 1u, c_sta));
        c_ap[0] ^= 1u;
        assert(!mt6639_sae_verify_peer_confirm(&sta, 1u, c_ap));

        /* WPA3 PTK-384 (KDF-SHA256) + DescVer=0 AES-128-CMAC EAPOL M2/M4 */
        uint8_t anonce[32], snonce[32], ptk[48], m2[256], m4[128], replay[8] = {0,0,0,0,0,0,0,1};
        memset(anonce, 0xA5, 32u); memset(snonce, 0x5A, 32u);
        mt6639_derive_ptk_sha256_384(sta.pmk, mac_ap, mac_sta, anonce, snonce, ptk);
        size_t m2_len = mt6639_eapol_build_m2_ex(m2, sizeof(m2), ptk, replay, snonce,
                                                 kMt6639Wpa2RsnIe, sizeof(kMt6639Wpa2RsnIe), 0u, true);
        assert(m2_len == 99u + 22u);
        assert(mt6639_eapol_verify_mic_ex(ptk, m2, m2_len, true));
        assert(!mt6639_eapol_verify_mic_ex(ptk, m2, m2_len, false)); /* HMAC-SHA1 must fail on CMAC */
        size_t m4_len = mt6639_eapol_build_m4_ex(m4, sizeof(m4), ptk, replay, 0u, true);
        assert(m4_len == 99u && mt6639_eapol_verify_mic_ex(ptk, m4, m4_len, true));
    }
}

int main(void)
{
    test_rfc6070_pbkdf2();
    test_rfc3394_aes_unwrap();
    test_eapol_4way_and_gtk();
    test_sha256_cmac_p256_sae();
    printf("test_xring_mt6639_crypto: ALL PASS (RFC 6070 + RFC 3394 + SHA-256 + RFC 4493 CMAC + P-256 SAE H2E/H&P + WPA3 EAPOL/IGTK)\n");
    return 0;
}
