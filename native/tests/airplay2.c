// SPDX-License-Identifier: GPL-3.0-only
// Unit tests for native AirPlay 2 (HAP/TLV8/SRP-6a/X25519/Ed25519/ChaCha20-Poly1305/
// AES-256-GCM credential store/PTPv2+NTP/RTSP+DMAP+bplist/PCM+ALAC packetizer).
#include "airplay2.h"
#include "firefox.h"
#include "output.h"
#include <arpa/inet.h>
#include <assert.h>
#include <math.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct app app;

pid_t firefox_pid(struct firefox *unused) {
    (void)unused;
    return 0;
}

extern int __real_execv(const char *, char *const[]);
__attribute__((used, externally_visible)) int __wrap_execv(const char *path, char *const argv[]) {
    if (!strcmp(path, "/usr/bin/avahi-browse")) {
        assert(!strcmp(argv[1], "-rpt") && !strcmp(argv[2], "_airplay._tcp") && !argv[3]);
        dprintf(1,
                "+;wlan0;IPv4;HomePod;_airplay._tcp;local\n"
                "=;wlan0;IPv4;Living\\032Room\\032HomePod;_airplay._tcp;local;homepod.local;"
                "192.168.1.44;7000;\"deviceid=AA:BB:CC:DD:EE:FF\" \"features=0x5A7FFFF7,0x1E\" "
                "\"flags=0x44\" \"model=AudioAccessory5,1\" \"pk=0123456789abcdef\" "
                "\"srcvers=700.8.1\" \"pw=false\"\n"
                "=;wlan0;IPv4;PublicSpeaker;_airplay._tcp;local;pub.local;8.8.4.4;7000;\n"
                "=;wlan0;IPv4;Apple\\032TV;_airplay._tcp;local;atv.local;10.0.0.15;7000;"
                "\"deviceid=11:22:33:44:55:66\" \"features=0x5A7FFFF7,0x1E\" \"flags=0x204\" "
                "\"model=AppleTV11,1\" \"pw=true\"\n");
        _exit(0);
    }
    _exit(127);
}

static void test_discovery_and_txt(void) {
    struct sockaddr_in sa;
    assert(airplay2_endpoint("192.168.1.50", &sa) && ntohs(sa.sin_port) == 7000);
    assert(airplay2_endpoint("10.0.0.8:7100", &sa) && ntohs(sa.sin_port) == 7100);
    assert(airplay2_endpoint("172.16.0.2:7000", &sa));
    assert(!airplay2_endpoint("127.0.0.1", &sa));
    assert(!airplay2_endpoint("8.8.8.8:7000", &sa));
    assert(!airplay2_endpoint("192.168.1.5:80", &sa));
    assert(!airplay2_endpoint("", &sa));

    char line[512] =
        "=;eth0;IPv4;Studio\\032Pod;_airplay._tcp;local;pod.local;192.168.2.10;7000;"
        "\"deviceid=DE:AD:BE:EF:00:01\" \"features=0x5A7FFFF7,0x1001E\" \"flags=0x204\" "
        "\"model=AudioAccessory6,1\" \"pk=aabbccdd\" \"srcvers=750.1\" \"pw=true\"";
    struct ap2_device dev;
    assert(airplay2_parse_service(line, &dev));
    assert(!strcmp(dev.name, "Studio Pod"));
    assert(!strcmp(dev.address, "192.168.2.10:7000"));
    assert(!strcmp(dev.model, "AudioAccessory6,1"));
    assert(!strcmp(dev.device_id, "DE:AD:BE:EF:00:01"));
    assert(!strcmp(dev.pk_hex, "aabbccdd"));
    assert(dev.features == ((0x1001EULL << 32) | 0x5A7FFFF7ULL));
    assert(dev.flags == 0x204u);
    assert(dev.supports_ap2);
    assert(dev.requires_pin);
    assert(dev.has_password);

    // Non-_airplay._tcp line must be rejected.
    char wrong[256] = "=;eth0;IPv4;Cast;_googlecast._tcp;local;c.local;192.168.1.5;8009;";
    assert(!airplay2_parse_service(wrong, &dev));

    // Exercise async io_uring scan worker in tag range 16000..16199.
    assert(airplay2_scan(&app));
    while (airplay2_busy(&app)) {
        uint64_t tag;
        int res;
        bool more;
        assert(ring_next(app.ring, &tag, &res, &more, true) == 1);
        assert(tag >= AIRPLAY2_START && tag <= AIRPLAY2_END);
        airplay2_event(&app, tag, res, more);
    }
    assert(airplay2_count(&app) == 2);
    const struct ap2_device *d0 = airplay2_device(&app, 0);
    const struct ap2_device *d1 = airplay2_device(&app, 1);
    assert(d0 && !strcmp(d0->name, "Living Room HomePod") && !strcmp(d0->model, "AudioAccessory5,1"));
    assert(d1 && !strcmp(d1->name, "Apple TV") && d1->requires_pin && d1->has_password);
}

static void test_tlv8(void) {
    uint8_t buf[1024];
    uint8_t big[400];
    for (size_t i = 0; i < sizeof big; ++i) big[i] = (uint8_t)(i * 7 + 3);
    size_t n = 0;
    n = airplay2_tlv_append_u8(buf, sizeof buf, n, AP2_TLV_STATE, 3);
    n = airplay2_tlv_append(buf, sizeof buf, n, AP2_TLV_PUBLIC_KEY, big, sizeof big);
    n = airplay2_tlv_append_u8(buf, sizeof buf, n, AP2_TLV_ERROR, AP2_HAP_ERR_AUTH);
    assert(n == 3 + (2 + 255) + (2 + 145) + 3);

    uint8_t state = 0, err = 0, out[512];
    size_t slen = 0, elen = 0, olen = 0;
    assert(airplay2_tlv_find(buf, n, AP2_TLV_STATE, &state, 1, &slen) && slen == 1 && state == 3);
    assert(airplay2_tlv_find(buf, n, AP2_TLV_PUBLIC_KEY, out, sizeof out, &olen) &&
           olen == sizeof big && !memcmp(out, big, sizeof big));
    assert(airplay2_tlv_find(buf, n, AP2_TLV_ERROR, &err, 1, &elen) && elen == 1 &&
           err == AP2_HAP_ERR_AUTH);
    assert(strstr(airplay2_hap_error_str(AP2_HAP_ERR_AUTH), "authentication"));
    // Truncated TLV rejected.
    assert(!airplay2_tlv_find(buf, n - 1, AP2_TLV_ERROR, &err, 1, &elen));
}

static void test_crypto_and_channel(void) {
    uint8_t sk_a[32], pk_a[32], sk_b[32], pk_b[32], sh_a[32], sh_b[32];
    assert(airplay2_x25519_keygen(sk_a, pk_a));
    assert(airplay2_x25519_keygen(sk_b, pk_b));
    assert(airplay2_x25519_shared(sk_a, pk_b, sh_a));
    assert(airplay2_x25519_shared(sk_b, pk_a, sh_b));
    assert(!memcmp(sh_a, sh_b, 32));

    uint8_t esk[32], epk[32], epk2[32], sig[64];
    assert(airplay2_ed25519_keygen(esk, epk));
    assert(airplay2_ed25519_pubkey(esk, epk2) && !memcmp(epk, epk2, 32));
    const uint8_t msg[] = "Pair-Verify test message";
    assert(airplay2_ed25519_sign(esk, msg, sizeof msg - 1, sig));
    assert(airplay2_ed25519_verify(epk, msg, sizeof msg - 1, sig));
    sig[0] ^= 0x01;
    assert(!airplay2_ed25519_verify(epk, msg, sizeof msg - 1, sig));

    uint8_t okm1[32], okm2[32];
    assert(airplay2_hkdf_sha512(sh_a, 32, (const uint8_t *)"Control-Salt", 12,
                                (const uint8_t *)"Control-Write-Encryption-Key", 28, okm1, 32));
    assert(airplay2_hkdf_sha512(sh_b, 32, (const uint8_t *)"Control-Salt", 12,
                                (const uint8_t *)"Control-Read-Encryption-Key", 27, okm2, 32));
    assert(memcmp(okm1, okm2, 32) != 0);

    // ChaCha20-Poly1305 AEAD seal/open + tamper rejection
    uint8_t nonce[12], ct[64], pt[64], tag[16];
    airplay2_hap_nonce_tag(nonce, "PV-Msg02");
    const uint8_t aad[] = {0x10, 0x00};
    assert(airplay2_chacha20_seal(okm1, nonce, aad, sizeof aad, msg, sizeof msg - 1, ct, tag));
    assert(airplay2_chacha20_open(okm1, nonce, aad, sizeof aad, ct, sizeof msg - 1, tag, pt));
    assert(!memcmp(pt, msg, sizeof msg - 1));
    tag[15] ^= 0x80;
    assert(!airplay2_chacha20_open(okm1, nonce, aad, sizeof aad, ct, sizeof msg - 1, tag, pt));

    // HAP encrypted RTSP channel multi-block (> 1024 bytes) round-trip
    struct ap2_hap_channel sender_ch, peer_ch;
    assert(airplay2_channel_init(&sender_ch, sh_a));
    assert(airplay2_channel_init(&peer_ch, sh_b));
    // Swap read/write keys on peer side (sender's write == peer's read).
    memcpy(peer_ch.read_key, sender_ch.write_key, 32);
    memcpy(peer_ch.write_key, sender_ch.read_key, 32);
    uint8_t large_pt[1500], wire[1600], dec[1600];
    for (size_t i = 0; i < sizeof large_pt; ++i) large_pt[i] = (uint8_t)(i & 0xff);
    size_t wlen = airplay2_channel_encrypt(&sender_ch, large_pt, sizeof large_pt, wire, sizeof wire);
    assert(wlen == sizeof large_pt + 2 * 18); // 2 blocks: 1024 + 476
    size_t dlen = 0;
    assert(airplay2_channel_decrypt(&peer_ch, wire, wlen, dec, sizeof dec, &dlen));
    assert(dlen == sizeof large_pt && !memcmp(dec, large_pt, sizeof large_pt));
    assert(sender_ch.write_nonce == 2 && peer_ch.read_nonce == 2);
}

// Simulated HAP accessory responder for full SRP-6a Pair-Setup M1-M6 + Pair-Verify M1-M4.
static const char TEST_SRP_N_HEX[] =
    "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E08"
    "8A67CC74020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B"
    "302B0A6DF25F14374FE1356D6D51C245E485B576625E7EC6F44C42E9"
    "A637ED6B0BFF5CB6F406B7EDEE386BFB5A899FA5AE9F24117C4B1FE6"
    "49286651ECE45B3DC2007CB8A163BF0598DA48361C55D39A69163FA8"
    "FD24CF5F83655D23DCA3AD961C62F356208552BB9ED529077096966D"
    "670C354E4ABC9804F1746C08CA18217C32905E462E36CE3BE39E772C"
    "180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF695581718"
    "3995497CEA956AE515D2261898FA051015728E5A8AAAC42DAD33170D"
    "04507A33A85521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7D"
    "B3970F85A6E1E4C7ABF5AE8CDB0933D71E8C94E04A25619DCEE3D226"
    "1AD2EE6BF12FFA06D98A0864D87602733EC86A64521F2B18177B200C"
    "BBE117577A615D6C770988C0BAD946E208E24FA074E5AB3143DB5BFC"
    "E0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF";

static void sha512_1(const uint8_t *d, size_t n, uint8_t out[64]) {
    unsigned int l = 0;
    assert(EVP_Digest(d, n, out, &l, EVP_sha512(), NULL) == 1 && l == 64);
}
static void sha512_2(const uint8_t *a, size_t al, const uint8_t *b, size_t bl, uint8_t out[64]) {
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    unsigned int l = 0;
    assert(c && EVP_DigestInit_ex(c, EVP_sha512(), NULL) == 1 &&
           EVP_DigestUpdate(c, a, al) == 1 && EVP_DigestUpdate(c, b, bl) == 1 &&
           EVP_DigestFinal_ex(c, out, &l) == 1 && l == 64);
    EVP_MD_CTX_free(c);
}

static void test_pair_setup_and_verify_handshake(void) {
    const char *pin = "3939";
    const char *acc_id = "AA:BB:CC:DD:EE:FF";
    uint8_t acc_sk[32], acc_pk[32];
    assert(airplay2_ed25519_keygen(acc_sk, acc_pk));

    // --- 1. Pair-Setup M1..M6 ---
    struct ap2_pair_setup ps;
    uint8_t m1[128], m2[1024], m3[1024], m4[256], m5[512], m6[512];
    size_t m1_len = airplay2_ps_m1(&ps, "pear-controller-1", NULL, false, m1, sizeof m1);
    assert(m1_len > 0);

    // Accessory constructs SRP-6a verifier v = g^x mod N and B = k*v + g^b mod N.
    BN_CTX *ctx = BN_CTX_new();
    BIGNUM *N = NULL, *g = BN_new(), *v = BN_new(), *b = BN_new(), *gb = BN_new();
    BIGNUM *kv = BN_new(), *B = BN_new();
    assert(ctx && BN_hex2bn(&N, TEST_SRP_N_HEX) > 0 && BN_set_word(g, 5));
    uint8_t salt[16], b_rand[32], up[64], xh[64], n_pad[384], g_pad[384], kh[64];
    assert(RAND_bytes(salt, 16) == 1 && RAND_bytes(b_rand, 32) == 1);
    char cl[64];
    int cln = snprintf(cl, sizeof cl, "Pair-Setup:%s", pin);
    sha512_1((const uint8_t *)cl, (size_t)cln, up);
    sha512_2(salt, 16, up, 64, xh);
    BIGNUM *x = BN_bin2bn(xh, 64, NULL);
    assert(BN_mod_exp(v, g, x, N, ctx) == 1);
    assert(BN_bn2binpad(N, n_pad, 384) == 384 && BN_bn2binpad(g, g_pad, 384) == 384);
    sha512_2(n_pad, 384, g_pad, 384, kh);
    BIGNUM *k = BN_bin2bn(kh, 64, NULL);
    assert(BN_bin2bn(b_rand, 32, b) && BN_mod_exp(gb, g, b, N, ctx) == 1 &&
           BN_mod_mul(kv, k, v, N, ctx) == 1 && BN_mod_add(B, kv, gb, N, ctx) == 1);
    uint8_t B_bytes[384];
    int B_len = BN_bn2bin(B, B_bytes);
    assert(B_len > 0);

    size_t m2_len = 0;
    m2_len = airplay2_tlv_append_u8(m2, sizeof m2, m2_len, AP2_TLV_STATE, 2);
    m2_len = airplay2_tlv_append(m2, sizeof m2, m2_len, AP2_TLV_SALT, salt, 16);
    m2_len = airplay2_tlv_append(m2, sizeof m2, m2_len, AP2_TLV_PUBLIC_KEY, B_bytes, (size_t)B_len);

    // Controller M2 -> M3
    uint8_t herr = 0;
    size_t m3_len = airplay2_ps_m2_to_m3(&ps, m2, m2_len, pin, m3, sizeof m3, &herr);
    assert(m3_len > 0 && herr == 0);

    // Accessory verifies M3 and computes S = (A * v^u)^b mod N, K = H(S), M2 proof.
    uint8_t A_bytes[384], client_m1[64];
    size_t A_len = 0, cm1_len = 0;
    assert(airplay2_tlv_find(m3, m3_len, AP2_TLV_PUBLIC_KEY, A_bytes, sizeof A_bytes, &A_len));
    assert(airplay2_tlv_find(m3, m3_len, AP2_TLV_PROOF, client_m1, 64, &cm1_len) && cm1_len == 64);
    BIGNUM *A = BN_bin2bn(A_bytes, (int)A_len, NULL);
    uint8_t a_pad[384], b_pad[384], uh[64], s_bytes[384], srv_K[64];
    assert(BN_bn2binpad(A, a_pad, 384) == 384 && BN_bn2binpad(B, b_pad, 384) == 384);
    sha512_2(a_pad, 384, b_pad, 384, uh);
    BIGNUM *u = BN_bin2bn(uh, 64, NULL);
    BIGNUM *vu = BN_new(), *Avu = BN_new(), *S = BN_new();
    assert(BN_mod_exp(vu, v, u, N, ctx) == 1 && BN_mod_mul(Avu, A, vu, N, ctx) == 1 &&
           BN_mod_exp(S, Avu, b, N, ctx) == 1);
    int sl = BN_bn2bin(S, s_bytes);
    sha512_1(s_bytes, (size_t)sl, srv_K);
    assert(!memcmp(srv_K, ps.srp_key, 64));

    // Server M2 = H(A || M1 || K)
    uint8_t srv_m2[64];
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    unsigned int m2l = 0;
    assert(md && EVP_DigestInit_ex(md, EVP_sha512(), NULL) == 1 &&
           EVP_DigestUpdate(md, A_bytes, A_len) == 1 &&
           EVP_DigestUpdate(md, client_m1, 64) == 1 &&
           EVP_DigestUpdate(md, srv_K, 64) == 1 &&
           EVP_DigestFinal_ex(md, srv_m2, &m2l) == 1 && m2l == 64);
    EVP_MD_CTX_free(md);

    size_t m4_len = 0;
    m4_len = airplay2_tlv_append_u8(m4, sizeof m4, m4_len, AP2_TLV_STATE, 4);
    m4_len = airplay2_tlv_append(m4, sizeof m4, m4_len, AP2_TLV_PROOF, srv_m2, 64);

    // Controller M4 -> M5
    size_t m5_len = airplay2_ps_m4_to_m5(&ps, m4, m4_len, m5, sizeof m5, &herr);
    assert(m5_len > 0 && herr == 0);

    // Accessory verifies M5 and builds M6
    uint8_t enc_key[32], acc_x[32], nonce[12];
    assert(airplay2_hkdf_sha512(srv_K, 64, (const uint8_t *)"Pair-Setup-Encrypt-Salt", 23,
                                (const uint8_t *)"Pair-Setup-Encrypt-Info", 23, enc_key, 32));
    assert(airplay2_hkdf_sha512(srv_K, 64, (const uint8_t *)"Pair-Setup-Accessory-Sign-Salt", 30,
                                (const uint8_t *)"Pair-Setup-Accessory-Sign-Info", 30, acc_x, 32));
    uint8_t acc_info[32 + 64 + 32], acc_sig[64];
    size_t aid_len = strlen(acc_id);
    memcpy(acc_info, acc_x, 32);
    memcpy(acc_info + 32, acc_id, aid_len);
    memcpy(acc_info + 32 + aid_len, acc_pk, 32);
    assert(airplay2_ed25519_sign(acc_sk, acc_info, 32 + aid_len + 32, acc_sig));
    uint8_t m6_sub[256], m6_enc[256 + 16];
    size_t sn = 0;
    sn = airplay2_tlv_append(m6_sub, sizeof m6_sub, sn, AP2_TLV_IDENTIFIER, (const uint8_t *)acc_id,
                             aid_len);
    sn = airplay2_tlv_append(m6_sub, sizeof m6_sub, sn, AP2_TLV_PUBLIC_KEY, acc_pk, 32);
    sn = airplay2_tlv_append(m6_sub, sizeof m6_sub, sn, AP2_TLV_SIGNATURE, acc_sig, 64);
    airplay2_hap_nonce_tag(nonce, "PS-Msg06");
    assert(airplay2_chacha20_seal(enc_key, nonce, NULL, 0, m6_sub, sn, m6_enc, m6_enc + sn));
    size_t m6_len = 0;
    m6_len = airplay2_tlv_append_u8(m6, sizeof m6, m6_len, AP2_TLV_STATE, 6);
    m6_len = airplay2_tlv_append(m6, sizeof m6, m6_len, AP2_TLV_ENCRYPTED_DATA, m6_enc, sn + 16);

    // Controller M6 finish -> paired credential!
    struct ap2_credential cred;
    assert(airplay2_ps_m6_finish(&ps, m6, m6_len, &cred, &herr));
    assert(!strcmp(cred.device_id, acc_id) && !memcmp(cred.accessory_pk, acc_pk, 32));

    BN_free(S); BN_free(Avu); BN_free(vu); BN_free(u); BN_free(A);
    BN_free(k); BN_free(x); BN_free(B); BN_free(kv); BN_free(gb); BN_free(b);
    BN_free(v); BN_free(g); BN_free(N); BN_CTX_free(ctx);

    // --- 2. Pair-Verify M1..M4 using paired credential ---
    struct ap2_pair_verify pv;
    uint8_t pv1[128], pv2[512], pv3[512], pv4[32];
    size_t pv1_len = airplay2_pv_m1(&pv, &cred, pv1, sizeof pv1);
    assert(pv1_len > 0);
    uint8_t ctrl_eph[32];
    size_t cep_len = 0;
    assert(airplay2_tlv_find(pv1, pv1_len, AP2_TLV_PUBLIC_KEY, ctrl_eph, 32, &cep_len) && cep_len == 32);

    // Accessory generates ephemeral X25519 keypair, signs AccessoryInfo, encrypts M2.
    uint8_t acc_eph_sk[32], acc_eph_pk[32], pv_shared[32], pv_key[32];
    assert(airplay2_x25519_keygen(acc_eph_sk, acc_eph_pk));
    assert(airplay2_x25519_shared(acc_eph_sk, ctrl_eph, pv_shared));
    assert(airplay2_hkdf_sha512(pv_shared, 32, (const uint8_t *)"Pair-Verify-Encrypt-Salt", 24,
                                (const uint8_t *)"Pair-Verify-Encrypt-Info", 24, pv_key, 32));
    uint8_t pva_info[32 + 64 + 32], pva_sig[64];
    memcpy(pva_info, acc_eph_pk, 32);
    memcpy(pva_info + 32, acc_id, aid_len);
    memcpy(pva_info + 32 + aid_len, ctrl_eph, 32);
    assert(airplay2_ed25519_sign(acc_sk, pva_info, 32 + aid_len + 32, pva_sig));
    uint8_t pv2_sub[256], pv2_enc[256 + 16];
    size_t p2s = 0;
    p2s = airplay2_tlv_append(pv2_sub, sizeof pv2_sub, p2s, AP2_TLV_IDENTIFIER, (const uint8_t *)acc_id,
                              aid_len);
    p2s = airplay2_tlv_append(pv2_sub, sizeof pv2_sub, p2s, AP2_TLV_SIGNATURE, pva_sig, 64);
    airplay2_hap_nonce_tag(nonce, "PV-Msg02");
    assert(airplay2_chacha20_seal(pv_key, nonce, NULL, 0, pv2_sub, p2s, pv2_enc, pv2_enc + p2s));
    size_t pv2_len = 0;
    pv2_len = airplay2_tlv_append_u8(pv2, sizeof pv2, pv2_len, AP2_TLV_STATE, 2);
    pv2_len = airplay2_tlv_append(pv2, sizeof pv2, pv2_len, AP2_TLV_PUBLIC_KEY, acc_eph_pk, 32);
    pv2_len = airplay2_tlv_append(pv2, sizeof pv2, pv2_len, AP2_TLV_ENCRYPTED_DATA, pv2_enc, p2s + 16);

    size_t pv3_len = airplay2_pv_m2_to_m3(&pv, pv2, pv2_len, pv3, sizeof pv3, &herr);
    assert(pv3_len > 0 && herr == 0);

    size_t pv4_len = airplay2_tlv_append_u8(pv4, sizeof pv4, 0, AP2_TLV_STATE, 4);
    struct ap2_hap_channel ch;
    assert(airplay2_pv_m4_finish(&pv, pv4, pv4_len, &ch, &herr));
    assert(pv.verified && ch.active);
}

static void test_encrypted_cred_store(void) {
    char dir[] = "/tmp/pear-ap2-XXXXXX";
    assert(mkdtemp(dir));
    char kpath[256], cpath[256];
    snprintf(kpath, sizeof kpath, "%s/airplay2.key", dir);
    snprintf(cpath, sizeof cpath, "%s/airplay2-creds.enc", dir);

    uint8_t key1[32], key2[32];
    assert(airplay2_cred_load_or_init_key(kpath, key1));
    assert(airplay2_cred_load_or_init_key(kpath, key2));
    assert(!memcmp(key1, key2, 32));
    struct stat st;
    assert(stat(kpath, &st) == 0 && (st.st_mode & 0777) == 0600);

    struct ap2_credential in[2] = {0};
    strcpy(in[0].device_id, "AA:BB:CC:DD:EE:FF");
    strcpy(in[0].controller_id, "pear-ctrl-1");
    strcpy(in[0].name, "Living Room HomePod");
    strcpy(in[0].model, "AudioAccessory5,1");
    strcpy(in[0].address, "192.168.1.44:7000");
    assert(airplay2_ed25519_keygen(in[0].controller_sk, in[0].controller_pk));
    assert(RAND_bytes(in[0].accessory_pk, 32) == 1);

    strcpy(in[1].device_id, "11:22:33:44:55:66");
    strcpy(in[1].controller_id, "pear-ctrl-1");
    strcpy(in[1].name, "Apple TV");
    assert(airplay2_ed25519_keygen(in[1].controller_sk, in[1].controller_pk));
    assert(RAND_bytes(in[1].accessory_pk, 32) == 1);

    assert(airplay2_cred_save(cpath, key1, in, 2));
    assert(stat(cpath, &st) == 0 && (st.st_mode & 0777) == 0600);

    struct ap2_credential out[4] = {0};
    size_t count = 0;
    assert(airplay2_cred_load(cpath, key1, out, 4, &count) && count == 2);
    assert(!strcmp(out[0].device_id, in[0].device_id));
    assert(!memcmp(out[0].controller_sk, in[0].controller_sk, 32));
    assert(!memcmp(out[0].accessory_pk, in[0].accessory_pk, 32));
    assert(!strcmp(out[1].name, "Apple TV"));

    // Wrong key must fail authentication.
    key2[0] ^= 0xff;
    assert(!airplay2_cred_load(cpath, key2, out, 4, &count));

    // Tampered ciphertext must fail GCM tag verification.
    FILE *fp = fopen(cpath, "r+b");
    assert(fp && fseek(fp, -1, SEEK_END) == 0);
    int ch = fgetc(fp);
    assert(ch >= 0 && fseek(fp, -1, SEEK_END) == 0);
    fputc(ch ^ 0x01, fp);
    fclose(fp);
    assert(!airplay2_cred_load(cpath, key1, out, 4, &count));

    unlink(cpath);
    unlink(kpath);
    rmdir(dir);
}

static void test_ptp_and_ntp_clock(void) {
    struct ap2_ptp_packet p = {.msg_type = AP2_PTP_DELAY_RESP,
                               .version = 2,
                               .domain = 0,
                               .flags = 0x0200,
                               .correction_ns = 12345,
                               .sequence_id = 42,
                               .control_field = 3,
                               .log_msg_interval = -3,
                               .ts_sec = 1700000000ULL,
                               .ts_nsec = 500000000u};
    memcpy(p.source_port_id, "0123456789", 10);
    memcpy(p.req_port_id, "abcdefghij", 10);
    uint8_t wire[64];
    size_t n = airplay2_ptp_encode(&p, wire, sizeof wire);
    assert(n == 54);
    struct ap2_ptp_packet dec;
    assert(airplay2_ptp_decode(wire, n, &dec));
    assert(dec.msg_type == AP2_PTP_DELAY_RESP && dec.sequence_id == 42 &&
           dec.ts_sec == 1700000000ULL && dec.ts_nsec == 500000000u &&
           dec.correction_ns == 12345 && !memcmp(dec.req_port_id, "abcdefghij", 10));

    // PTP offset calculation: true offset = +5,000,000 ns (slave 5ms ahead), path delay = 2,000,000 ns.
    struct ap2_clock_sync cs;
    airplay2_clock_init(&cs, AP2_TIMING_AUTO, true);
    int64_t t1 = 1000000000LL;
    int64_t t2 = t1 + 5000000LL + 2000000LL; // master tx + offset + delay
    int64_t t3 = 1010000000LL + 5000000LL;
    int64_t t4 = 1010000000LL + 2000000LL;   // slave tx - offset + delay
    assert(airplay2_clock_ptp_sample(&cs, t1, t2, t3, t4, 1000000000LL));
    assert(cs.offset_ns == 5000000LL && cs.mean_delay_ns == 2000000LL && !cs.locked);
    assert(airplay2_clock_ptp_sample(&cs, t1 + 500000000LL, t2 + 500000000LL,
                                     t3 + 500000000LL, t4 + 500000000LL, 1500000000LL));
    struct ap2_timing_info info;
    airplay2_clock_info(&cs, &info);
    assert(info.locked && info.active_mode == AP2_TIMING_PTP && !info.ptp_fallback_ntp);
    assert(fabs(info.rtt_ms - 4.0) < 0.01);

    // Timeout triggers automatic NTP fallback in AP2_TIMING_AUTO mode.
    airplay2_clock_ptp_timeout(&cs);
    airplay2_clock_ptp_timeout(&cs);
    airplay2_clock_ptp_timeout(&cs);
    airplay2_clock_info(&cs, &info);
    assert(!info.locked && info.active_mode == AP2_TIMING_NTP && info.ptp_fallback_ntp);

    // NTP sample conversion & lock recovery
    uint64_t nt1 = airplay2_ns_to_ntp(1700000000000000000LL);
    uint64_t nt2 = airplay2_ns_to_ntp(1700000000004000000LL);
    uint64_t nt3 = airplay2_ns_to_ntp(1700000000005000000LL);
    uint64_t nt4 = airplay2_ns_to_ntp(1700000000007000000LL);
    assert(airplay2_clock_ntp_sample(&cs, nt1, nt2, nt3, nt4, 2000000000LL));
    airplay2_clock_info(&cs, &info);
    assert(info.active_mode == AP2_TIMING_NTP && info.samples == 3);
}

static void test_rtsp_dmap_bplist_and_packetizer(void) {
    // Volume dB clamping & formatting
    assert(airplay2_volume_linear_to_db(0.0) <= -143.0f);
    assert(fabsf(airplay2_volume_linear_to_db(1.0)) < 0.001f);
    assert(airplay2_volume_linear_to_db(0.5) < -5.5f && airplay2_volume_linear_to_db(0.5) > -6.5f);

    char req[2048];
    size_t rlen = airplay2_format_volume_request(req, sizeof req, "rtsp://192.168.1.44/1", 7, -12.5f);
    assert(rlen > 0 && strstr(req, "SET_PARAMETER rtsp://192.168.1.44/1 RTSP/1.0") &&
           strstr(req, "CSeq: 7") && strstr(req, "volume: -12.500000"));

    // DMAP & bplist00 now-playing
    struct ap2_now_playing np = {.duration_secs = 215.5, .elapsed_secs = 42.0, .playing = true};
    strcpy(np.title, "Starlight");
    strcpy(np.artist, "Muse");
    strcpy(np.album, "Black Holes and Revelations");
    uint8_t dmap[512];
    size_t dlen = airplay2_dmap_now_playing(&np, dmap, sizeof dmap);
    assert(dlen > 32 && !memcmp(dmap, "mlit", 4) && strstr((const char *)dmap + 8, "minm"));

    rlen = airplay2_format_dmap_request(req, sizeof req, "rtsp://192.168.1.44/1", 8, 44100, &np);
    assert(rlen > 0 && strstr(req, "application/x-dmap-tagged") && strstr(req, "rtptime=44100"));

    const uint8_t fake_jpg[] = {0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0xff, 0xd9};
    rlen = airplay2_format_artwork_request(req, sizeof req, "rtsp://192.168.1.44/1", 9, 44100,
                                           fake_jpg, sizeof fake_jpg);
    assert(rlen > 0 && strstr(req, "Content-Type: image/jpeg") && strstr(req, "Content-Length: 8"));

    uint8_t bp[1024], shk[32];
    assert(RAND_bytes(shk, sizeof shk) == 1);
    size_t blen = airplay2_bplist_now_playing(&np, bp, sizeof bp);
    assert(blen > 40 && !memcmp(bp, "bplist00", 8));
    blen = airplay2_bplist_setup(AP2_TIMING_PTP, AP2_CODEC_ALAC_UNCOMPRESSED, shk, 123456ULL,
                                 bp, sizeof bp);
    assert(blen > 64 && !memcmp(bp, "bplist00", 8));

    // RTSP response parser
    const char *raw_resp =
        "RTSP/1.0 200 OK\r\nCSeq: 8\r\nContent-Type: application/octet-stream\r\nContent-Length: 4\r\n\r\nABCD";
    struct ap2_rtsp_response parsed;
    assert(airplay2_rtsp_parse_response((const uint8_t *)raw_resp, strlen(raw_resp), &parsed));
    assert(parsed.status == 200 && parsed.cseq == 8 && parsed.content_len == 4 &&
           !strcmp(parsed.content_type, "application/octet-stream"));

    // Encrypted ALAC-uncompressed RTP packetizer + AEAD verification + underrun/flush stats
    struct ap2_packetizer pk;
    assert(airplay2_packetizer_init(&pk, AP2_CODEC_ALAC_UNCOMPRESSED, 500, 120, 40, 0x11223344u,
                                    shk));
    uint8_t rtp[2048];
    // Reading empty buffer increments underrun count.
    assert(airplay2_packetizer_next_rtp(&pk, rtp, sizeof rtp) == 0 && pk.stats.underruns == 1);

    int16_t pcm[AP2_SAMPLES_PER_PACKET * 2 * 2];
    for (size_t i = 0; i < LEN(pcm); ++i) pcm[i] = (int16_t)(i * 13);
    assert(airplay2_packetizer_write_pcm(&pk, pcm, AP2_SAMPLES_PER_PACKET * 2) ==
           AP2_SAMPLES_PER_PACKET * 2);
    size_t p1 = airplay2_packetizer_next_rtp(&pk, rtp, sizeof rtp);
    size_t expected = 12 + 3 + AP2_SAMPLES_PER_PACKET * 4 + 24;
    assert(p1 == expected);
    assert(rtp[0] == 0x80 && rtp[1] == (0x60 | 0x80)); // Marker bit set on first packet
    // Decrypt audio payload using AAD = RTP bytes 4..11 and trailing 8-byte nonce + 16-byte tag!
    uint8_t nonce[12] = {0}, dec_audio[3 + AP2_SAMPLES_PER_PACKET * 4];
    size_t plain_len = 3 + AP2_SAMPLES_PER_PACKET * 4;
    memcpy(nonce + 4, rtp + 12 + plain_len + 16, 8);
    assert(airplay2_chacha20_open(shk, nonce, rtp + 4, 8, rtp + 12, plain_len,
                                  rtp + 12 + plain_len, dec_audio));
    assert(dec_audio[0] == 0x20 && dec_audio[1] == 0x00 && dec_audio[2] == 0x12);

    // Second packet clears marker bit and increments seq & timestamp.
    size_t p2 = airplay2_packetizer_next_rtp(&pk, rtp, sizeof rtp);
    assert(p2 == expected && rtp[1] == 0x60 && pk.stats.packets_sent == 2 &&
           pk.stats.frames_sent == AP2_SAMPLES_PER_PACKET * 2);

    airplay2_packetizer_flush(&pk);
    assert(pk.stats.flushes == 1 && pk.stats.buffer_frames == 0 && pk.first_packet);
    airplay2_packetizer_free(&pk);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    alarm(20);
    app.storage = area_new(2 * MIB, false);
    app.ring = ring_open(false);
    assert(app.ring);
    test_discovery_and_txt();
    test_tlv8();
    test_crypto_and_channel();
    test_pair_setup_and_verify_handshake();
    test_encrypted_cred_store();
    test_ptp_and_ntp_clock();
    test_rtsp_dmap_bplist_and_packetizer();
    airplay2_close(&app);
    output_close(&app);
    ring_close(app.ring);
    area_free(&app.storage);
    puts("AirPlay 2 mDNS TXT, TLV8, HAP SRP-6a/Pair-Verify, AES-256-GCM creds, PTPv2/NTP, RTSP/DMAP/bplist and RTP packetizer passed.");
    return 0;
}
