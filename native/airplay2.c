// SPDX-License-Identifier: GPL-3.0-only
// Native AirPlay 2 (HAP / PTPv2 / RTSP) sender for Pear Music.
#include "airplay2.h"
#include "firefox.h"
#include "output.h"
#include "sys.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <math.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

enum {
    AP2_MAX_DEVICES = 32,
    AP2_MAX_CREDS = 32,
    AP2_DEFAULT_PORT = 7000
};

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static uint16_t rd_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static uint32_t rd_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static uint64_t rd_be64(const uint8_t *p) {
    return ((uint64_t)rd_be32(p) << 32) | rd_be32(p + 4);
}
static void wr_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xff);
}
static void wr_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xff);
    p[2] = (uint8_t)((v >> 8) & 0xff);
    p[3] = (uint8_t)(v & 0xff);
}
static void wr_be64(uint8_t *p, uint64_t v) {
    wr_be32(p, (uint32_t)(v >> 32));
    wr_be32(p + 4, (uint32_t)(v & 0xffffffffu));
}
static void wr_le64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; ++i)
        p[i] = (uint8_t)((v >> (8 * i)) & 0xffu);
}

static bool hex_encode(const uint8_t *in, size_t n, char *out, size_t cap) {
    if (cap < n * 2 + 1) return false;
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < n; ++i) {
        out[2 * i] = hx[in[i] >> 4];
        out[2 * i + 1] = hx[in[i] & 0x0f];
    }
    out[2 * n] = 0;
    return true;
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool hex_decode(const char *s, uint8_t *out, size_t expected_len) {
    if (!s || strlen(s) != expected_len * 2) return false;
    for (size_t i = 0; i < expected_len; ++i) {
        int hi = hex_nibble(s[2 * i]), lo = hex_nibble(s[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

const char *airplay2_hap_error_str(uint8_t code) {
    switch (code) {
    case AP2_HAP_ERR_NONE: return "none";
    case AP2_HAP_ERR_UNKNOWN: return "unknown HAP refusal";
    case AP2_HAP_ERR_AUTH: return "authentication failed (bad PIN or signature)";
    case AP2_HAP_ERR_BACKOFF: return "too many attempts, wait before retrying";
    case AP2_HAP_ERR_MAX_PEERS: return "accessory has no free pairing slots";
    case AP2_HAP_ERR_MAX_TRIES: return "maximum failed setup attempts reached";
    case AP2_HAP_ERR_UNAVAILABLE: return "pairing unavailable on accessory";
    case AP2_HAP_ERR_BUSY: return "accessory busy with another pairing";
    default: return "unrecognized HAP error";
    }
}

const char *airplay2_timing_name(enum ap2_timing_mode mode) {
    switch (mode) {
    case AP2_TIMING_AUTO: return "Auto (PTP/NTP)";
    case AP2_TIMING_PTP: return "PTP";
    case AP2_TIMING_NTP: return "NTP";
    case AP2_TIMING_PTP_FOLLOW: return "PTP Follow";
    default: return "Auto";
    }
}

// --- Discovery & endpoint parsing ---

bool airplay2_endpoint(const char *s, struct sockaddr_in *out) {
    if (!s || !*s || strlen(s) > 21) return false;
    char ip[32];
    COPY(ip, s);
    char *port_s = strchr(ip, ':');
    int port = AP2_DEFAULT_PORT;
    if (port_s) {
        *port_s++ = 0;
        if (!*port_s || strlen(port_s) > 5 || port_s[strspn(port_s, "0123456789")]) return false;
        port = atoi(port_s);
        if (port <= 1024 || port > 65535) return false;
    }
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1) return false;
    uint32_t x = ntohl(sa.sin_addr.s_addr);
    bool priv = (x >> 24) == 10 || (x >> 20) == 0xac1 || (x >> 16) == 0xc0a8;
    if (!priv) return false;
    if (out) *out = sa;
    return true;
}

static bool sanitize_avahi_label(const char *s, char *out, size_t cap) {
    unsigned char raw[512] = {0};
    size_t n = 0;
    while (*s && *s != '"' && n < sizeof raw - 4) {
        unsigned v = (unsigned char)*s++;
        if (v == '\\' && strspn(s, "0123456789") >= 3) {
            v = (unsigned)((s[0] - '0') * 100 + (s[1] - '0') * 10 + (s[2] - '0'));
            s += 3;
            if (v > 255) return false;
        }
        if (v) raw[n++] = (unsigned char)v;
    }
    json_t *valid = json_string((char *)raw);
    if (!valid) return false;
    json_decref(valid);
    size_t used = 0;
    bool space = false;
    for (size_t i = 0; i < n && used + 1 < cap;) {
        unsigned char c = raw[i];
        unsigned len = c < 128 ? 1 : c < 224 ? 2 : c < 240 ? 3 : 4;
        if (i + len > n) break;
        if (c <= 32 || c == 127) {
            space = used > 0;
            i += len;
            continue;
        }
        if (used + len + (space ? 1 : 0) >= cap) break;
        if (space) out[used++] = ' ';
        memcpy(out + used, raw + i, len);
        used += len;
        space = false;
        i += len;
    }
    out[used] = 0;
    return used > 0;
}

static uint64_t parse_features(const char *val) {
    if (!val || !*val) return 0;
    char *end = NULL;
    unsigned long long lo = strtoull(val, &end, 0);
    unsigned long long hi = 0;
    if (end && *end == ',') hi = strtoull(end + 1, NULL, 0);
    return ((uint64_t)hi << 32) | (uint64_t)(lo & 0xffffffffu);
}

static void parse_txt_kv(const char *txt, struct ap2_device *dev) {
    if (!txt) return;
    const char *p = txt;
    while (*p) {
        while (*p && (*p == ' ' || *p == '\t')) ++p;
        if (!*p) break;
        char token[256];
        size_t len = 0;
        if (*p == '"') {
            ++p;
            while (*p && *p != '"' && len + 1 < sizeof token) {
                if (*p == '\\' && strspn(p + 1, "0123456789") >= 3) {
                    unsigned v = (unsigned)((p[1] - '0') * 100 + (p[2] - '0') * 10 + (p[3] - '0'));
                    p += 4;
                    if (v > 0 && v < 256) token[len++] = (char)v;
                } else {
                    token[len++] = *p++;
                }
            }
            if (*p == '"') ++p;
        } else {
            while (*p && *p != ' ' && *p != '\t' && len + 1 < sizeof token)
                token[len++] = *p++;
        }
        token[len] = 0;
        char *eq = strchr(token, '=');
        if (!eq) continue;
        *eq++ = 0;
        if (!strcmp(token, "features")) {
            dev->features = parse_features(eq);
        } else if (!strcmp(token, "model")) {
            COPY(dev->model, eq);
        } else if (!strcmp(token, "pk")) {
            COPY(dev->pk_hex, eq);
        } else if (!strcmp(token, "deviceid")) {
            COPY(dev->device_id, eq);
        } else if (!strcmp(token, "srcvers")) {
            COPY(dev->srcvers, eq);
        } else if (!strcmp(token, "pi")) {
            COPY(dev->pi_uuid, eq);
        } else if (!strcmp(token, "flags")) {
            dev->flags = (uint32_t)strtoul(eq, NULL, 0);
        } else if (!strcmp(token, "pw")) {
            dev->has_password = !strcasecmp(eq, "true") || !strcmp(eq, "1");
        }
    }
}

bool airplay2_parse_service(char *avahi_line, struct ap2_device *out) {
    if (!avahi_line || !out) return false;
    char *part[9];
    for (int i = 0; i < 9; ++i) {
        if (!(part[i] = strsep(&avahi_line, ";"))) return false;
    }
    if (strcmp(part[0], "=") || strcmp(part[2], "IPv4") || strcmp(part[4], "_airplay._tcp") ||
        strcmp(part[5], "local") || strpbrk(part[7], ":/") || !*part[8])
        return false;
    *out = (struct ap2_device){0};
    if (snprintf(out->address, sizeof out->address, "%s:%s", part[7], part[8]) >=
        (int)sizeof out->address)
        return false;
    struct sockaddr_in sa;
    if (!airplay2_endpoint(out->address, &sa)) return false;
    COPY(out->host, part[7]);
    out->port = ntohs(sa.sin_port);
    if (!sanitize_avahi_label(part[3], out->name, sizeof out->name)) return false;
    parse_txt_kv(avahi_line, out);
    // AirPlay 2 capability bits: bit 48 (transient pairing), bit 46 (HomeKit),
    // bit 38 (authentication/unified), bit 40 (buffered audio), bit 41 (PTP).
    uint64_t f = out->features;
    out->supports_ap2 = ((f & (1ULL << 48)) != 0) || ((f & (1ULL << 40)) != 0) ||
                        ((f & (1ULL << 41)) != 0) || ((f & (1ULL << 46)) != 0);
    // Flags bit 0x200 (One-Time Pairing) or 0x04 (PIN required) or 0x80 (Password/PIN).
    out->requires_pin = ((out->flags & 0x204u) != 0) || ((f & (1ULL << 48)) == 0 && (f & (1ULL << 46)) != 0);
    return true;
}

// --- HAP TLV8 framing ---

size_t airplay2_tlv_append(uint8_t *buf, size_t cap, size_t offset, uint8_t type,
                           const uint8_t *data, size_t len) {
    if (!buf || offset > cap) return 0;
    if (len == 0) {
        if (cap - offset < 2) return 0;
        buf[offset++] = type;
        buf[offset++] = 0;
        return offset;
    }
    size_t pos = 0;
    while (pos < len) {
        size_t chunk = len - pos;
        if (chunk > 255) chunk = 255;
        if (cap - offset < 2 + chunk) return 0;
        buf[offset++] = type;
        buf[offset++] = (uint8_t)chunk;
        memcpy(buf + offset, data + pos, chunk);
        offset += chunk;
        pos += chunk;
    }
    return offset;
}

size_t airplay2_tlv_append_u8(uint8_t *buf, size_t cap, size_t offset, uint8_t type, uint8_t value) {
    return airplay2_tlv_append(buf, cap, offset, type, &value, 1);
}

bool airplay2_tlv_find(const uint8_t *buf, size_t len, uint8_t type,
                       uint8_t *out, size_t out_cap, size_t *out_len) {
    if (!buf || !out_len) return false;
    size_t pos = 0, copied = 0;
    bool found = false;
    bool collecting = false;
    while (pos < len) {
        if (len - pos < 2) return false;
        uint8_t t = buf[pos];
        uint8_t l = buf[pos + 1];
        pos += 2;
        if (len - pos < l) return false;
        if (t == type) {
            if (!found) {
                found = true;
                collecting = true;
            }
            if (collecting) {
                if (out) {
                    if (copied + l > out_cap) return false;
                    memcpy(out + copied, buf + pos, l);
                }
                copied += l;
            }
        } else if (collecting) {
            // Fragments of the same type must be contiguous in HAP TLV8.
            collecting = false;
        }
        pos += l;
    }
    if (!found) return false;
    *out_len = copied;
    return true;
}

// --- HAP cryptographic primitives (OpenSSL 3/4 EVP) ---

bool airplay2_x25519_keygen(uint8_t sk[32], uint8_t pk[32]) {
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, NULL);
    if (!ctx) return false;
    EVP_PKEY *pkey = NULL;
    size_t sk_len = 32, pk_len = 32;
    bool ok = EVP_PKEY_keygen_init(ctx) == 1 && EVP_PKEY_keygen(ctx, &pkey) == 1 &&
              EVP_PKEY_get_raw_private_key(pkey, sk, &sk_len) == 1 && sk_len == 32 &&
              EVP_PKEY_get_raw_public_key(pkey, pk, &pk_len) == 1 && pk_len == 32;
    EVP_PKEY_free(pkey);
    EVP_PKEY_CTX_free(ctx);
    return ok;
}

bool airplay2_x25519_shared(const uint8_t sk[32], const uint8_t peer_pk[32], uint8_t shared[32]) {
    EVP_PKEY *priv = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, sk, 32);
    EVP_PKEY *pub = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL, peer_pk, 32);
    EVP_PKEY_CTX *ctx = priv ? EVP_PKEY_CTX_new(priv, NULL) : NULL;
    size_t out_len = 32;
    bool ok = priv && pub && ctx && EVP_PKEY_derive_init(ctx) == 1 &&
              EVP_PKEY_derive_set_peer(ctx, pub) == 1 &&
              EVP_PKEY_derive(ctx, shared, &out_len) == 1 && out_len == 32;
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(pub);
    EVP_PKEY_free(priv);
    return ok;
}

bool airplay2_ed25519_keygen(uint8_t sk[32], uint8_t pk[32]) {
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
    if (!ctx) return false;
    EVP_PKEY *pkey = NULL;
    size_t sk_len = 32, pk_len = 32;
    bool ok = EVP_PKEY_keygen_init(ctx) == 1 && EVP_PKEY_keygen(ctx, &pkey) == 1 &&
              EVP_PKEY_get_raw_private_key(pkey, sk, &sk_len) == 1 && sk_len == 32 &&
              EVP_PKEY_get_raw_public_key(pkey, pk, &pk_len) == 1 && pk_len == 32;
    EVP_PKEY_free(pkey);
    EVP_PKEY_CTX_free(ctx);
    return ok;
}

bool airplay2_ed25519_pubkey(const uint8_t sk[32], uint8_t pk[32]) {
    EVP_PKEY *priv = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, sk, 32);
    if (!priv) return false;
    size_t pk_len = 32;
    bool ok = EVP_PKEY_get_raw_public_key(priv, pk, &pk_len) == 1 && pk_len == 32;
    EVP_PKEY_free(priv);
    return ok;
}

bool airplay2_ed25519_sign(const uint8_t sk[32], const uint8_t *msg, size_t msg_len, uint8_t sig[64]) {
    EVP_PKEY *priv = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, sk, 32);
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    size_t sig_len = 64;
    bool ok = priv && md && EVP_DigestSignInit(md, NULL, NULL, NULL, priv) == 1 &&
              EVP_DigestSign(md, sig, &sig_len, msg, msg_len) == 1 && sig_len == 64;
    EVP_MD_CTX_free(md);
    EVP_PKEY_free(priv);
    return ok;
}

bool airplay2_ed25519_verify(const uint8_t pk[32], const uint8_t *msg, size_t msg_len,
                             const uint8_t sig[64]) {
    EVP_PKEY *pub = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pk, 32);
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    bool ok = pub && md && EVP_DigestVerifyInit(md, NULL, NULL, NULL, pub) == 1 &&
              EVP_DigestVerify(md, sig, 64, msg, msg_len) == 1;
    EVP_MD_CTX_free(md);
    EVP_PKEY_free(pub);
    return ok;
}

bool airplay2_hkdf_sha512(const uint8_t *ikm, size_t ikm_len,
                          const uint8_t *salt, size_t salt_len,
                          const uint8_t *info, size_t info_len,
                          uint8_t *okm, size_t okm_len) {
    EVP_KDF *kdf = EVP_KDF_fetch(NULL, "HKDF", NULL);
    if (!kdf) return false;
    EVP_KDF_CTX *kctx = EVP_KDF_CTX_new(kdf);
    EVP_KDF_free(kdf);
    if (!kctx) return false;
    OSSL_PARAM params[5];
    size_t idx = 0;
    params[idx++] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, (char *)"SHA512", 0);
    params[idx++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, (void *)ikm, ikm_len);
    if (salt && salt_len)
        params[idx++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void *)salt, salt_len);
    if (info && info_len)
        params[idx++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, (void *)info, info_len);
    params[idx] = OSSL_PARAM_construct_end();
    bool ok = EVP_KDF_derive(kctx, okm, okm_len, params) == 1;
    EVP_KDF_CTX_free(kctx);
    return ok;
}

void airplay2_hap_nonce_tag(uint8_t nonce12[12], const char tag8[8]) {
    memset(nonce12, 0, 4);
    memcpy(nonce12 + 4, tag8, 8);
}

void airplay2_hap_nonce_u64(uint8_t nonce12[12], uint64_t counter) {
    memset(nonce12, 0, 4);
    wr_le64(nonce12 + 4, counter);
}

bool airplay2_chacha20_seal(const uint8_t key[32], const uint8_t nonce12[12],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *pt, size_t pt_len,
                            uint8_t *ct, uint8_t tag[16]) {
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    int len = 0, total = 0;
    bool ok = EVP_EncryptInit_ex(ctx, EVP_chacha20_poly1305(), NULL, NULL, NULL) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1 &&
              EVP_EncryptInit_ex(ctx, NULL, NULL, key, nonce12) == 1;
    if (ok && aad && aad_len)
        ok = EVP_EncryptUpdate(ctx, NULL, &len, aad, (int)aad_len) == 1;
    if (ok && pt_len > 0) {
        ok = EVP_EncryptUpdate(ctx, ct, &len, pt, (int)pt_len) == 1;
        total += len;
    }
    if (ok) {
        ok = EVP_EncryptFinal_ex(ctx, ct + total, &len) == 1;
        total += len;
    }
    if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 16, tag) == 1;
    EVP_CIPHER_CTX_free(ctx);
    return ok && (size_t)total == pt_len;
}

bool airplay2_chacha20_open(const uint8_t key[32], const uint8_t nonce12[12],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *ct, size_t ct_len,
                            const uint8_t tag[16], uint8_t *pt) {
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    int len = 0, total = 0;
    uint8_t tag_copy[16];
    memcpy(tag_copy, tag, 16);
    bool ok = EVP_DecryptInit_ex(ctx, EVP_chacha20_poly1305(), NULL, NULL, NULL) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1 &&
              EVP_DecryptInit_ex(ctx, NULL, NULL, key, nonce12) == 1;
    if (ok && aad && aad_len)
        ok = EVP_DecryptUpdate(ctx, NULL, &len, aad, (int)aad_len) == 1;
    if (ok && ct_len > 0) {
        ok = EVP_DecryptUpdate(ctx, pt, &len, ct, (int)ct_len) == 1;
        total += len;
    }
    if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, tag_copy) == 1;
    if (ok) {
        ok = EVP_DecryptFinal_ex(ctx, pt + total, &len) == 1;
        total += len;
    }
    EVP_CIPHER_CTX_free(ctx);
    return ok && (size_t)total == ct_len;
}

// --- HAP encrypted RTSP channel ---

bool airplay2_channel_init(struct ap2_hap_channel *ch, const uint8_t shared_secret[32]) {
    if (!ch || !shared_secret) return false;
    memset(ch, 0, sizeof *ch);
    static const uint8_t salt[] = "Control-Salt";
    static const uint8_t winfo[] = "Control-Write-Encryption-Key";
    static const uint8_t rinfo[] = "Control-Read-Encryption-Key";
    if (!airplay2_hkdf_sha512(shared_secret, 32, salt, sizeof salt - 1, winfo, sizeof winfo - 1,
                              ch->write_key, 32) ||
        !airplay2_hkdf_sha512(shared_secret, 32, salt, sizeof salt - 1, rinfo, sizeof rinfo - 1,
                              ch->read_key, 32))
        return false;
    ch->active = true;
    return true;
}

size_t airplay2_channel_encrypt(struct ap2_hap_channel *ch, const uint8_t *pt, size_t pt_len,
                                uint8_t *out, size_t out_cap) {
    if (!ch || !ch->active || !pt || !out) return 0;
    size_t pos = 0, written = 0;
    while (pos < pt_len) {
        size_t block = pt_len - pos;
        if (block > 1024) block = 1024;
        if (out_cap - written < 2 + block + 16) return 0;
        uint8_t aad[2] = {(uint8_t)(block & 0xffu), (uint8_t)((block >> 8) & 0xffu)};
        uint8_t nonce[12];
        airplay2_hap_nonce_u64(nonce, ch->write_nonce++);
        memcpy(out + written, aad, 2);
        if (!airplay2_chacha20_seal(ch->write_key, nonce, aad, 2, pt + pos, block,
                                    out + written + 2, out + written + 2 + block))
            return 0;
        written += 2 + block + 16;
        pos += block;
    }
    return written;
}

bool airplay2_channel_decrypt(struct ap2_hap_channel *ch, const uint8_t *frame, size_t frame_len,
                              uint8_t *pt, size_t pt_cap, size_t *pt_len) {
    if (!ch || !ch->active || !frame || !pt || !pt_len) return false;
    size_t pos = 0, out_pos = 0;
    while (pos < frame_len) {
        if (frame_len - pos < 18) return false;
        uint16_t block = (uint16_t)frame[pos] | ((uint16_t)frame[pos + 1] << 8);
        if (block == 0 || block > 1024 || frame_len - pos < (size_t)2 + block + 16 ||
            pt_cap - out_pos < block)
            return false;
        uint8_t nonce[12];
        airplay2_hap_nonce_u64(nonce, ch->read_nonce++);
        if (!airplay2_chacha20_open(ch->read_key, nonce, frame + pos, 2,
                                    frame + pos + 2, block, frame + pos + 2 + block, pt + out_pos))
            return false;
        pos += 2 + block + 16;
        out_pos += block;
    }
    *pt_len = out_pos;
    return true;
}

// --- HAP Pair-Verify (M1-M4) ---

size_t airplay2_pv_m1(struct ap2_pair_verify *pv, const struct ap2_credential *cred,
                      uint8_t *out, size_t cap) {
    if (!pv || !cred || !out) return 0;
    memset(pv, 0, sizeof *pv);
    pv->cred = *cred;
    if (!airplay2_x25519_keygen(pv->eph_sk, pv->eph_pk)) return 0;
    size_t n = 0;
    n = airplay2_tlv_append_u8(out, cap, n, AP2_TLV_STATE, 1);
    if (!n) return 0;
    n = airplay2_tlv_append(out, cap, n, AP2_TLV_PUBLIC_KEY, pv->eph_pk, 32);
    return n;
}

size_t airplay2_pv_m2_to_m3(struct ap2_pair_verify *pv, const uint8_t *m2, size_t m2_len,
                            uint8_t *m3_out, size_t m3_cap, uint8_t *hap_err) {
    if (hap_err) *hap_err = AP2_HAP_ERR_NONE;
    if (!pv || !m2 || !m3_out) return 0;
    uint8_t err_byte = 0;
    size_t err_len = 0;
    if (airplay2_tlv_find(m2, m2_len, AP2_TLV_ERROR, &err_byte, 1, &err_len) && err_len == 1) {
        if (hap_err) *hap_err = err_byte;
        return 0;
    }
    uint8_t state = 0;
    size_t state_len = 0, pk_len = 0, enc_len = 0;
    uint8_t enc[512];
    if (!airplay2_tlv_find(m2, m2_len, AP2_TLV_STATE, &state, 1, &state_len) || state != 2 ||
        !airplay2_tlv_find(m2, m2_len, AP2_TLV_PUBLIC_KEY, pv->peer_eph_pk, 32, &pk_len) ||
        pk_len != 32 ||
        !airplay2_tlv_find(m2, m2_len, AP2_TLV_ENCRYPTED_DATA, enc, sizeof enc, &enc_len) ||
        enc_len <= 16)
        return 0;
    if (!airplay2_x25519_shared(pv->eph_sk, pv->peer_eph_pk, pv->shared)) return 0;
    static const uint8_t salt[] = "Pair-Verify-Encrypt-Salt";
    static const uint8_t info[] = "Pair-Verify-Encrypt-Info";
    if (!airplay2_hkdf_sha512(pv->shared, 32, salt, sizeof salt - 1, info, sizeof info - 1,
                              pv->session_key, 32))
        return 0;
    uint8_t nonce[12], subtlv[512];
    airplay2_hap_nonce_tag(nonce, "PV-Msg02");
    size_t sub_len = enc_len - 16;
    if (!airplay2_chacha20_open(pv->session_key, nonce, NULL, 0, enc, sub_len, enc + sub_len, subtlv)) {
        if (hap_err) *hap_err = AP2_HAP_ERR_AUTH;
        return 0;
    }
    uint8_t acc_id[128], acc_sig[64];
    size_t acc_id_len = 0, acc_sig_len = 0;
    if (!airplay2_tlv_find(subtlv, sub_len, AP2_TLV_IDENTIFIER, acc_id, sizeof acc_id, &acc_id_len) ||
        !airplay2_tlv_find(subtlv, sub_len, AP2_TLV_SIGNATURE, acc_sig, sizeof acc_sig, &acc_sig_len) ||
        acc_sig_len != 64) {
        if (hap_err) *hap_err = AP2_HAP_ERR_AUTH;
        return 0;
    }
    // AccessoryInfo = AccessoryEphemeralPK || AccessoryID || ControllerEphemeralPK
    uint8_t acc_info[32 + 128 + 32];
    memcpy(acc_info, pv->peer_eph_pk, 32);
    memcpy(acc_info + 32, acc_id, acc_id_len);
    memcpy(acc_info + 32 + acc_id_len, pv->eph_pk, 32);
    if (!airplay2_ed25519_verify(pv->cred.accessory_pk, acc_info, 32 + acc_id_len + 32, acc_sig)) {
        if (hap_err) *hap_err = AP2_HAP_ERR_AUTH;
        return 0;
    }
    // Build ControllerInfo = ControllerEphemeralPK || ControllerID || AccessoryEphemeralPK
    size_t cid_len = strlen(pv->cred.controller_id);
    if (cid_len == 0 || cid_len > 63) return 0;
    uint8_t ctrl_info[32 + 64 + 32], ctrl_sig[64];
    memcpy(ctrl_info, pv->eph_pk, 32);
    memcpy(ctrl_info + 32, pv->cred.controller_id, cid_len);
    memcpy(ctrl_info + 32 + cid_len, pv->peer_eph_pk, 32);
    if (!airplay2_ed25519_sign(pv->cred.controller_sk, ctrl_info, 32 + cid_len + 32, ctrl_sig))
        return 0;
    uint8_t m3_sub[256], m3_enc[256 + 16];
    size_t n = 0;
    n = airplay2_tlv_append(m3_sub, sizeof m3_sub, n, AP2_TLV_IDENTIFIER,
                            (const uint8_t *)pv->cred.controller_id, cid_len);
    n = airplay2_tlv_append(m3_sub, sizeof m3_sub, n, AP2_TLV_SIGNATURE, ctrl_sig, 64);
    if (!n) return 0;
    airplay2_hap_nonce_tag(nonce, "PV-Msg03");
    if (!airplay2_chacha20_seal(pv->session_key, nonce, NULL, 0, m3_sub, n, m3_enc, m3_enc + n))
        return 0;
    size_t out_n = 0;
    out_n = airplay2_tlv_append_u8(m3_out, m3_cap, out_n, AP2_TLV_STATE, 3);
    out_n = airplay2_tlv_append(m3_out, m3_cap, out_n, AP2_TLV_ENCRYPTED_DATA, m3_enc, n + 16);
    return out_n;
}

bool airplay2_pv_m4_finish(struct ap2_pair_verify *pv, const uint8_t *m4, size_t m4_len,
                           struct ap2_hap_channel *channel_out, uint8_t *hap_err) {
    if (hap_err) *hap_err = AP2_HAP_ERR_NONE;
    if (!pv || !m4) return false;
    uint8_t err_byte = 0, state = 0;
    size_t err_len = 0, state_len = 0;
    if (airplay2_tlv_find(m4, m4_len, AP2_TLV_ERROR, &err_byte, 1, &err_len) && err_len == 1) {
        if (hap_err) *hap_err = err_byte;
        return false;
    }
    if (!airplay2_tlv_find(m4, m4_len, AP2_TLV_STATE, &state, 1, &state_len) || state != 4)
        return false;
    pv->verified = true;
    if (channel_out && !airplay2_channel_init(channel_out, pv->shared)) return false;
    return true;
}

// --- HAP Pair-Setup (SRP-6a 3072-bit RFC 5054, SHA-512) ---

static const char SRP_N_HEX[] =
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

static bool sha512_buf(const uint8_t *data, size_t len, uint8_t out[64]) {
    unsigned int out_len = 0;
    return EVP_Digest(data, len, out, &out_len, EVP_sha512(), NULL) == 1 && out_len == 64;
}

static bool sha512_two(const uint8_t *a, size_t a_len, const uint8_t *b, size_t b_len,
                       uint8_t out[64]) {
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    unsigned int out_len = 0;
    bool ok = ctx && EVP_DigestInit_ex(ctx, EVP_sha512(), NULL) == 1 &&
              EVP_DigestUpdate(ctx, a, a_len) == 1 && EVP_DigestUpdate(ctx, b, b_len) == 1 &&
              EVP_DigestFinal_ex(ctx, out, &out_len) == 1 && out_len == 64;
    EVP_MD_CTX_free(ctx);
    return ok;
}

size_t airplay2_ps_m1(struct ap2_pair_setup *ps, const char *controller_id,
                      const uint8_t seed_opt[32], bool transient, uint8_t *out, size_t cap) {
    if (!ps || !controller_id || !*controller_id || !out) return 0;
    memset(ps, 0, sizeof *ps);
    COPY(ps->controller_id, controller_id);
    ps->transient = transient;
    if (seed_opt) {
        memcpy(ps->controller_sk, seed_opt, 32);
        if (!airplay2_ed25519_pubkey(ps->controller_sk, ps->controller_pk)) return 0;
    } else if (!airplay2_ed25519_keygen(ps->controller_sk, ps->controller_pk)) {
        return 0;
    }
    size_t n = 0;
    n = airplay2_tlv_append_u8(out, cap, n, AP2_TLV_METHOD, 0x00); // Pair Setup
    n = airplay2_tlv_append_u8(out, cap, n, AP2_TLV_STATE, 0x01);  // M1
    if (transient) {
        uint8_t flags[4] = {0x10, 0x00, 0x00, 0x00}; // kPairingFlag_Transient
        n = airplay2_tlv_append(out, cap, n, AP2_TLV_FLAGS, flags, sizeof flags);
    }
    return n;
}

size_t airplay2_ps_m2_to_m3(struct ap2_pair_setup *ps, const uint8_t *m2, size_t m2_len,
                            const char *pin, uint8_t *m3_out, size_t m3_cap, uint8_t *hap_err) {
    if (hap_err) *hap_err = AP2_HAP_ERR_NONE;
    if (!ps || !m2 || !pin || !*pin || !m3_out) return 0;
    uint8_t err_byte = 0, state = 0;
    size_t err_len = 0, state_len = 0, salt_len = 0;
    if (airplay2_tlv_find(m2, m2_len, AP2_TLV_ERROR, &err_byte, 1, &err_len) && err_len == 1) {
        if (hap_err) *hap_err = err_byte;
        return 0;
    }
    if (!airplay2_tlv_find(m2, m2_len, AP2_TLV_STATE, &state, 1, &state_len) || state != 2 ||
        !airplay2_tlv_find(m2, m2_len, AP2_TLV_SALT, ps->salt, sizeof ps->salt, &salt_len) ||
        salt_len != 16 ||
        !airplay2_tlv_find(m2, m2_len, AP2_TLV_PUBLIC_KEY, ps->server_pub, sizeof ps->server_pub,
                           &ps->server_pub_len) ||
        ps->server_pub_len == 0 || ps->server_pub_len > 384)
        return 0;

    BN_CTX *bnctx = BN_CTX_new();
    BIGNUM *N = NULL, *g = BN_new(), *B = BN_bin2bn(ps->server_pub, (int)ps->server_pub_len, NULL);
    BIGNUM *a = BN_new(), *A = BN_new(), *k = NULL, *u = NULL, *x = NULL;
    BIGNUM *gx = BN_new(), *kgx = BN_new(), *base = BN_new(), *exp = BN_new(), *S = BN_new();
    BIGNUM *rem = BN_new();
    size_t m3_len = 0;
    bool ok = bnctx && BN_hex2bn(&N, SRP_N_HEX) > 0 && g && BN_set_word(g, 5) && B && a && A &&
              gx && kgx && base && exp && S && rem;
    // Reject B == 0 mod N per RFC 5054 / HAP security requirement.
    if (ok) ok = BN_nnmod(rem, B, N, bnctx) == 1 && !BN_is_zero(rem);

    uint8_t n_pad[384], g_pad[384], a_pad[384], b_pad[384], s_pad[384];
    uint8_t k_hash[64], u_hash[64], up_hash[64], x_hash[64], hn[64], hg[64], h_user[64];
    uint8_t a_rand[32];
    if (ok) ok = RAND_bytes(a_rand, sizeof a_rand) == 1 && BN_bin2bn(a_rand, sizeof a_rand, a) != NULL;
    if (ok) ok = BN_mod_exp(A, g, a, N, bnctx) == 1;
    if (ok) {
        ok = BN_bn2binpad(N, n_pad, 384) == 384 && BN_bn2binpad(g, g_pad, 384) == 384 &&
             BN_bn2binpad(A, a_pad, 384) == 384 && BN_bn2binpad(B, b_pad, 384) == 384;
    }
    if (ok) {
        // k = H(N || PAD(g)), u = H(PAD(A) || PAD(B))
        ok = sha512_two(n_pad, 384, g_pad, 384, k_hash) &&
             sha512_two(a_pad, 384, b_pad, 384, u_hash);
        k = BN_bin2bn(k_hash, 64, NULL);
        u = BN_bin2bn(u_hash, 64, NULL);
        ok = ok && k && u && !BN_is_zero(u);
    }
    if (ok) {
        // x = H(salt || H("Pair-Setup:" || pin))
        char cred_line[128];
        int clen = snprintf(cred_line, sizeof cred_line, "Pair-Setup:%s", pin);
        ok = clen > 0 && (size_t)clen < sizeof cred_line &&
             sha512_buf((const uint8_t *)cred_line, (size_t)clen, up_hash) &&
             sha512_two(ps->salt, 16, up_hash, 64, x_hash);
        x = BN_bin2bn(x_hash, 64, NULL);
        ok = ok && x;
    }
    if (ok) {
        // S = (B - k * g^x mod N)^(a + u * x) mod N
        ok = BN_mod_exp(gx, g, x, N, bnctx) == 1 &&
             BN_mod_mul(kgx, k, gx, N, bnctx) == 1 &&
             BN_mod_sub(base, B, kgx, N, bnctx) == 1 &&
             BN_mul(exp, u, x, bnctx) == 1 &&
             BN_add(exp, exp, a) == 1 &&
             BN_mod_exp(S, base, exp, N, bnctx) == 1;
    }
    if (ok) {
        // K = H(S) (minimal big-endian bytes of S per HAP/SRP)
        int s_bytes = BN_num_bytes(S);
        ok = s_bytes > 0 && s_bytes <= 384 && BN_bn2bin(S, s_pad) == s_bytes &&
             sha512_buf(s_pad, (size_t)s_bytes, ps->srp_key);
    }
    if (ok) {
        // M1 = H(H(N) XOR H(g) || H("Pair-Setup") || salt || A || B || K)
        static const uint8_t g_byte = 5;
        static const uint8_t user[] = "Pair-Setup";
        uint8_t h_xor[64];
        ok = sha512_buf(n_pad, 384, hn) && sha512_buf(&g_byte, 1, hg) &&
             sha512_buf(user, sizeof user - 1, h_user);
        for (int i = 0; i < 64; ++i) h_xor[i] = hn[i] ^ hg[i];
        int a_bytes = BN_num_bytes(A);
        if (ok && a_bytes > 0 && a_bytes <= 384) {
            ps->client_pub_len = (size_t)BN_bn2bin(A, ps->client_pub);
            EVP_MD_CTX *md = EVP_MD_CTX_new();
            unsigned int m1_len = 0;
            ok = md && EVP_DigestInit_ex(md, EVP_sha512(), NULL) == 1 &&
                 EVP_DigestUpdate(md, h_xor, 64) == 1 &&
                 EVP_DigestUpdate(md, h_user, 64) == 1 &&
                 EVP_DigestUpdate(md, ps->salt, 16) == 1 &&
                 EVP_DigestUpdate(md, ps->client_pub, ps->client_pub_len) == 1 &&
                 EVP_DigestUpdate(md, ps->server_pub, ps->server_pub_len) == 1 &&
                 EVP_DigestUpdate(md, ps->srp_key, 64) == 1 &&
                 EVP_DigestFinal_ex(md, ps->client_proof, &m1_len) == 1 && m1_len == 64;
            EVP_MD_CTX_free(md);
        } else {
            ok = false;
        }
    }
    if (ok) {
        static const uint8_t ps_salt[] = "Pair-Setup-Encrypt-Salt";
        static const uint8_t ps_info[] = "Pair-Setup-Encrypt-Info";
        ok = airplay2_hkdf_sha512(ps->srp_key, 64, ps_salt, sizeof ps_salt - 1,
                                  ps_info, sizeof ps_info - 1, ps->encrypt_key, 32);
    }
    if (ok) {
        ps->m2_received = true;
        size_t n = 0;
        n = airplay2_tlv_append_u8(m3_out, m3_cap, n, AP2_TLV_STATE, 3);
        n = airplay2_tlv_append(m3_out, m3_cap, n, AP2_TLV_PUBLIC_KEY,
                                ps->client_pub, ps->client_pub_len);
        n = airplay2_tlv_append(m3_out, m3_cap, n, AP2_TLV_PROOF, ps->client_proof, 64);
        m3_len = n;
    }

    BN_clear_free(rem);
    BN_clear_free(S);
    BN_clear_free(exp);
    BN_clear_free(base);
    BN_clear_free(kgx);
    BN_clear_free(gx);
    BN_clear_free(x);
    BN_clear_free(u);
    BN_clear_free(k);
    BN_clear_free(A);
    BN_clear_free(a);
    BN_clear_free(B);
    BN_clear_free(g);
    BN_clear_free(N);
    BN_CTX_free(bnctx);
    return m3_len;
}

size_t airplay2_ps_m4_to_m5(struct ap2_pair_setup *ps, const uint8_t *m4, size_t m4_len,
                            uint8_t *m5_out, size_t m5_cap, uint8_t *hap_err) {
    if (hap_err) *hap_err = AP2_HAP_ERR_NONE;
    if (!ps || !ps->m2_received || !m4 || !m5_out) return 0;
    uint8_t err_byte = 0, state = 0, srv_proof[64];
    size_t err_len = 0, state_len = 0, proof_len = 0;
    if (airplay2_tlv_find(m4, m4_len, AP2_TLV_ERROR, &err_byte, 1, &err_len) && err_len == 1) {
        if (hap_err) *hap_err = err_byte;
        return 0;
    }
    if (!airplay2_tlv_find(m4, m4_len, AP2_TLV_STATE, &state, 1, &state_len) || state != 4 ||
        !airplay2_tlv_find(m4, m4_len, AP2_TLV_PROOF, srv_proof, 64, &proof_len) || proof_len != 64)
        return 0;

    // Verify expected server proof M2 = H(A || M1 || K).
    uint8_t expected_m2[64];
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    unsigned int m2_out_len = 0;
    bool ok = md && EVP_DigestInit_ex(md, EVP_sha512(), NULL) == 1 &&
              EVP_DigestUpdate(md, ps->client_pub, ps->client_pub_len) == 1 &&
              EVP_DigestUpdate(md, ps->client_proof, 64) == 1 &&
              EVP_DigestUpdate(md, ps->srp_key, 64) == 1 &&
              EVP_DigestFinal_ex(md, expected_m2, &m2_out_len) == 1 && m2_out_len == 64;
    EVP_MD_CTX_free(md);
    if (!ok || CRYPTO_memcmp(expected_m2, srv_proof, 64) != 0) {
        if (hap_err) *hap_err = AP2_HAP_ERR_AUTH;
        return 0;
    }
    ps->m4_verified = true;
    if (ps->transient) return 0; // Transient pairing ends after M4.

    // iOSDeviceX = HKDF-SHA512(srp_key, "Pair-Setup-Controller-Sign-Salt", "Pair-Setup-Controller-Sign-Info")
    static const uint8_t csalt[] = "Pair-Setup-Controller-Sign-Salt";
    static const uint8_t cinfo[] = "Pair-Setup-Controller-Sign-Info";
    uint8_t dev_x[32];
    if (!airplay2_hkdf_sha512(ps->srp_key, 64, csalt, sizeof csalt - 1,
                              cinfo, sizeof cinfo - 1, dev_x, 32))
        return 0;
    size_t cid_len = strlen(ps->controller_id);
    uint8_t dev_info[32 + 64 + 32], sig[64];
    memcpy(dev_info, dev_x, 32);
    memcpy(dev_info + 32, ps->controller_id, cid_len);
    memcpy(dev_info + 32 + cid_len, ps->controller_pk, 32);
    if (!airplay2_ed25519_sign(ps->controller_sk, dev_info, 32 + cid_len + 32, sig)) return 0;

    uint8_t sub[256], enc[256 + 16], nonce[12];
    size_t n = 0;
    n = airplay2_tlv_append(sub, sizeof sub, n, AP2_TLV_IDENTIFIER,
                            (const uint8_t *)ps->controller_id, cid_len);
    n = airplay2_tlv_append(sub, sizeof sub, n, AP2_TLV_PUBLIC_KEY, ps->controller_pk, 32);
    n = airplay2_tlv_append(sub, sizeof sub, n, AP2_TLV_SIGNATURE, sig, 64);
    if (!n) return 0;
    airplay2_hap_nonce_tag(nonce, "PS-Msg05");
    if (!airplay2_chacha20_seal(ps->encrypt_key, nonce, NULL, 0, sub, n, enc, enc + n)) return 0;

    size_t out_n = 0;
    out_n = airplay2_tlv_append_u8(m5_out, m5_cap, out_n, AP2_TLV_STATE, 5);
    out_n = airplay2_tlv_append(m5_out, m5_cap, out_n, AP2_TLV_ENCRYPTED_DATA, enc, n + 16);
    return out_n;
}

bool airplay2_ps_m6_finish(struct ap2_pair_setup *ps, const uint8_t *m6, size_t m6_len,
                           struct ap2_credential *cred_out, uint8_t *hap_err) {
    if (hap_err) *hap_err = AP2_HAP_ERR_NONE;
    if (!ps || !ps->m4_verified || !m6 || !cred_out) return false;
    uint8_t err_byte = 0, state = 0, enc[512];
    size_t err_len = 0, state_len = 0, enc_len = 0;
    if (airplay2_tlv_find(m6, m6_len, AP2_TLV_ERROR, &err_byte, 1, &err_len) && err_len == 1) {
        if (hap_err) *hap_err = err_byte;
        return false;
    }
    if (!airplay2_tlv_find(m6, m6_len, AP2_TLV_STATE, &state, 1, &state_len) || state != 6 ||
        !airplay2_tlv_find(m6, m6_len, AP2_TLV_ENCRYPTED_DATA, enc, sizeof enc, &enc_len) ||
        enc_len <= 16)
        return false;

    uint8_t nonce[12], sub[512];
    size_t sub_len = enc_len - 16;
    airplay2_hap_nonce_tag(nonce, "PS-Msg06");
    if (!airplay2_chacha20_open(ps->encrypt_key, nonce, NULL, 0, enc, sub_len, enc + sub_len, sub)) {
        if (hap_err) *hap_err = AP2_HAP_ERR_AUTH;
        return false;
    }
    uint8_t acc_id[128], acc_pk[32], acc_sig[64];
    size_t acc_id_len = 0, acc_pk_len = 0, acc_sig_len = 0;
    if (!airplay2_tlv_find(sub, sub_len, AP2_TLV_IDENTIFIER, acc_id, sizeof acc_id - 1, &acc_id_len) ||
        !airplay2_tlv_find(sub, sub_len, AP2_TLV_PUBLIC_KEY, acc_pk, 32, &acc_pk_len) ||
        acc_pk_len != 32 ||
        !airplay2_tlv_find(sub, sub_len, AP2_TLV_SIGNATURE, acc_sig, 64, &acc_sig_len) ||
        acc_sig_len != 64) {
        if (hap_err) *hap_err = AP2_HAP_ERR_AUTH;
        return false;
    }
    acc_id[acc_id_len] = 0;

    // AccessoryX = HKDF-SHA512(srp_key, "Pair-Setup-Accessory-Sign-Salt", "Pair-Setup-Accessory-Sign-Info")
    static const uint8_t asalt[] = "Pair-Setup-Accessory-Sign-Salt";
    static const uint8_t ainfo[] = "Pair-Setup-Accessory-Sign-Info";
    uint8_t acc_x[32];
    if (!airplay2_hkdf_sha512(ps->srp_key, 64, asalt, sizeof asalt - 1,
                              ainfo, sizeof ainfo - 1, acc_x, 32))
        return false;
    uint8_t acc_info[32 + 128 + 32];
    memcpy(acc_info, acc_x, 32);
    memcpy(acc_info + 32, acc_id, acc_id_len);
    memcpy(acc_info + 32 + acc_id_len, acc_pk, 32);
    if (!airplay2_ed25519_verify(acc_pk, acc_info, 32 + acc_id_len + 32, acc_sig)) {
        if (hap_err) *hap_err = AP2_HAP_ERR_AUTH;
        return false;
    }

    memset(cred_out, 0, sizeof *cred_out);
    COPY(cred_out->device_id, (const char *)acc_id);
    COPY(cred_out->controller_id, ps->controller_id);
    memcpy(cred_out->controller_sk, ps->controller_sk, 32);
    memcpy(cred_out->controller_pk, ps->controller_pk, 32);
    memcpy(cred_out->accessory_pk, acc_pk, 32);
    return true;
}

// --- Encrypted credential store (0600 AES-256-GCM) ---

static const uint8_t CRED_MAGIC[8] = {'P', 'E', 'A', 'R', 'A', 'P', '2', 0x01};

bool airplay2_cred_load_or_init_key(const char *key_path, uint8_t master_key[32]) {
    if (!key_path || !*key_path || !master_key) return false;
    int fd = open(key_path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0) {
        struct stat st;
        bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0077) == 0 &&
                  read(fd, master_key, 32) == 32;
        close(fd);
        return ok;
    }
    if (errno != ENOENT) return false;
    if (RAND_bytes(master_key, 32) != 1) return false;
    fd = open(key_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    ssize_t wr = write(fd, master_key, 32);
    int rc = close(fd);
    if (wr != 32 || rc != 0) {
        unlink(key_path);
        return false;
    }
    return true;
}

static bool aes256_gcm_seal(const uint8_t key[32], const uint8_t iv[12],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *pt, size_t pt_len,
                            uint8_t *ct, uint8_t tag[16]) {
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    int len = 0, total = 0;
    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, NULL) == 1 &&
              EVP_EncryptInit_ex(ctx, NULL, NULL, key, iv) == 1 &&
              EVP_EncryptUpdate(ctx, NULL, &len, aad, (int)aad_len) == 1 &&
              EVP_EncryptUpdate(ctx, ct, &len, pt, (int)pt_len) == 1;
    total = len;
    if (ok) {
        ok = EVP_EncryptFinal_ex(ctx, ct + total, &len) == 1;
        total += len;
    }
    if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, tag) == 1;
    EVP_CIPHER_CTX_free(ctx);
    return ok && (size_t)total == pt_len;
}

static bool aes256_gcm_open(const uint8_t key[32], const uint8_t iv[12],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *ct, size_t ct_len,
                            const uint8_t tag[16], uint8_t *pt) {
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    int len = 0, total = 0;
    uint8_t tag_copy[16];
    memcpy(tag_copy, tag, 16);
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, NULL) == 1 &&
              EVP_DecryptInit_ex(ctx, NULL, NULL, key, iv) == 1 &&
              EVP_DecryptUpdate(ctx, NULL, &len, aad, (int)aad_len) == 1 &&
              EVP_DecryptUpdate(ctx, pt, &len, ct, (int)ct_len) == 1;
    total = len;
    if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, tag_copy) == 1;
    if (ok) {
        ok = EVP_DecryptFinal_ex(ctx, pt + total, &len) == 1;
        total += len;
    }
    EVP_CIPHER_CTX_free(ctx);
    return ok && (size_t)total == ct_len;
}

bool airplay2_cred_save(const char *path, const uint8_t master_key[32],
                        const struct ap2_credential *creds, size_t count) {
    if (!path || !*path || !master_key || count > AP2_MAX_CREDS) return false;
    json_t *arr = json_array();
    if (!arr) return false;
    for (size_t i = 0; i < count; ++i) {
        char sk_h[65], pk_h[65], apk_h[65];
        hex_encode(creds[i].controller_sk, 32, sk_h, sizeof sk_h);
        hex_encode(creds[i].controller_pk, 32, pk_h, sizeof pk_h);
        hex_encode(creds[i].accessory_pk, 32, apk_h, sizeof apk_h);
        json_t *obj = json_pack("{s:s,s:s,s:s,s:s,s:s,s:s,s:s,s:s}",
                                "deviceId", creds[i].device_id,
                                "controllerId", creds[i].controller_id,
                                "name", creds[i].name,
                                "model", creds[i].model,
                                "address", creds[i].address,
                                "controllerSk", sk_h,
                                "controllerPk", pk_h,
                                "accessoryPk", apk_h);
        if (!obj || json_array_append_new(arr, obj) != 0) {
            json_decref(arr);
            return false;
        }
    }
    char *plain = json_dumps(arr, JSON_COMPACT);
    json_decref(arr);
    if (!plain) return false;
    size_t pt_len = strlen(plain);
    uint8_t derived[32], iv[12], tag[16];
    static const uint8_t salt[] = "Pear-AirPlay2-Creds-v1";
    static const uint8_t info[] = "AES-256-GCM-Key";
    bool ok = airplay2_hkdf_sha512(master_key, 32, salt, sizeof salt - 1,
                                   info, sizeof info - 1, derived, 32) &&
              RAND_bytes(iv, sizeof iv) == 1;
    uint8_t *ct = ok ? malloc(pt_len + 1) : NULL;
    if (ok && ct) {
        ok = aes256_gcm_seal(derived, iv, CRED_MAGIC, sizeof CRED_MAGIC,
                             (const uint8_t *)plain, pt_len, ct, tag);
    } else {
        ok = false;
    }
    OPENSSL_cleanse(plain, pt_len);
    free(plain);
    OPENSSL_cleanse(derived, sizeof derived);
    if (!ok) {
        free(ct);
        return false;
    }

    char tmp[PATH_MAX];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) {
        free(ct);
        return false;
    }
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        free(ct);
        return false;
    }
    uint8_t hdr[8 + 12 + 16];
    memcpy(hdr, CRED_MAGIC, 8);
    memcpy(hdr + 8, iv, 12);
    memcpy(hdr + 20, tag, 16);
    ok = write(fd, hdr, sizeof hdr) == (ssize_t)sizeof hdr &&
         write(fd, ct, pt_len) == (ssize_t)pt_len &&
         fchmod(fd, 0600) == 0 && close(fd) == 0 && rename(tmp, path) == 0;
    if (!ok) {
        close(fd);
        unlink(tmp);
    }
    free(ct);
    return ok;
}

bool airplay2_cred_load(const char *path, const uint8_t master_key[32],
                        struct ap2_credential *creds, size_t max_creds, size_t *out_count) {
    if (!path || !*path || !master_key || !creds || !out_count) return false;
    *out_count = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 36 ||
        st.st_size > 256 * 1024 || (st.st_mode & 0077) != 0) {
        close(fd);
        return false;
    }
    size_t total = (size_t)st.st_size;
    uint8_t *raw = malloc(total);
    if (!raw) {
        close(fd);
        return false;
    }
    ssize_t rd = read(fd, raw, total);
    close(fd);
    if (rd != (ssize_t)total || memcmp(raw, CRED_MAGIC, 8) != 0) {
        free(raw);
        return false;
    }
    const uint8_t *iv = raw + 8;
    const uint8_t *tag = raw + 20;
    const uint8_t *ct = raw + 36;
    size_t ct_len = total - 36;
    uint8_t derived[32];
    static const uint8_t salt[] = "Pear-AirPlay2-Creds-v1";
    static const uint8_t info[] = "AES-256-GCM-Key";
    uint8_t *pt = malloc(ct_len + 1);
    bool ok = pt && airplay2_hkdf_sha512(master_key, 32, salt, sizeof salt - 1,
                                         info, sizeof info - 1, derived, 32) &&
              aes256_gcm_open(derived, iv, CRED_MAGIC, sizeof CRED_MAGIC, ct, ct_len, tag, pt);
    OPENSSL_cleanse(derived, sizeof derived);
    free(raw);
    if (!ok) {
        free(pt);
        return false;
    }
    pt[ct_len] = 0;
    json_t *arr = json_loadb((const char *)pt, ct_len, JSON_REJECT_DUPLICATES, NULL);
    OPENSSL_cleanse(pt, ct_len);
    free(pt);
    if (!json_is_array(arr)) {
        json_decref(arr);
        return false;
    }
    size_t n = 0, i;
    json_t *obj;
    json_array_foreach(arr, i, obj) {
        if (n >= max_creds) break;
        const char *did = json_string_value(json_object_get(obj, "deviceId"));
        const char *cid = json_string_value(json_object_get(obj, "controllerId"));
        const char *nm = json_string_value(json_object_get(obj, "name"));
        const char *md = json_string_value(json_object_get(obj, "model"));
        const char *ad = json_string_value(json_object_get(obj, "address"));
        const char *sk = json_string_value(json_object_get(obj, "controllerSk"));
        const char *pk = json_string_value(json_object_get(obj, "controllerPk"));
        const char *apk = json_string_value(json_object_get(obj, "accessoryPk"));
        if (!did || !cid || !sk || !pk || !apk) continue;
        struct ap2_credential c = {0};
        if (!hex_decode(sk, c.controller_sk, 32) || !hex_decode(pk, c.controller_pk, 32) ||
            !hex_decode(apk, c.accessory_pk, 32))
            continue;
        COPY(c.device_id, did);
        COPY(c.controller_id, cid);
        if (nm) COPY(c.name, nm);
        if (md) COPY(c.model, md);
        if (ad) COPY(c.address, ad);
        creds[n++] = c;
    }
    json_decref(arr);
    *out_count = n;
    return true;
}

// --- IEEE 1588 PTPv2 & NTP clock synchronization ---

size_t airplay2_ptp_encode(const struct ap2_ptp_packet *pkt, uint8_t *out, size_t cap) {
    if (!pkt || !out) return 0;
    size_t len = pkt->msg_type == AP2_PTP_DELAY_RESP ? 54 : 44;
    if (cap < len) return 0;
    memset(out, 0, len);
    out[0] = (uint8_t)(0x10u | (pkt->msg_type & 0x0fu)); // transportSpecific=1 (gPTP/802.1AS)
    out[1] = pkt->version ? pkt->version : 0x02;
    wr_be16(out + 2, (uint16_t)len);
    out[4] = pkt->domain;
    wr_be16(out + 6, pkt->flags);
    wr_be64(out + 8, (uint64_t)(pkt->correction_ns << 16));
    memcpy(out + 20, pkt->source_port_id, 10);
    wr_be16(out + 30, pkt->sequence_id);
    out[32] = pkt->control_field;
    out[33] = (uint8_t)pkt->log_msg_interval;
    // 48-bit seconds + 32-bit nanoseconds
    wr_be16(out + 34, (uint16_t)((pkt->ts_sec >> 32) & 0xffffu));
    wr_be32(out + 36, (uint32_t)(pkt->ts_sec & 0xffffffffu));
    wr_be32(out + 40, pkt->ts_nsec);
    if (pkt->msg_type == AP2_PTP_DELAY_RESP) memcpy(out + 44, pkt->req_port_id, 10);
    return len;
}

bool airplay2_ptp_decode(const uint8_t *buf, size_t len, struct ap2_ptp_packet *out) {
    if (!buf || !out || len < 44) return false;
    uint8_t ver = buf[1] & 0x0fu;
    if (ver != 2) return false;
    uint16_t mlen = rd_be16(buf + 2);
    if (mlen < 44 || mlen > len) return false;
    memset(out, 0, sizeof *out);
    out->msg_type = buf[0] & 0x0fu;
    out->version = ver;
    out->msg_length = mlen;
    out->domain = buf[4];
    out->flags = rd_be16(buf + 6);
    out->correction_ns = (int64_t)rd_be64(buf + 8) >> 16;
    memcpy(out->source_port_id, buf + 20, 10);
    out->sequence_id = rd_be16(buf + 30);
    out->control_field = buf[32];
    out->log_msg_interval = (int8_t)buf[33];
    out->ts_sec = ((uint64_t)rd_be16(buf + 34) << 32) | (uint64_t)rd_be32(buf + 36);
    out->ts_nsec = rd_be32(buf + 40);
    if (out->ts_nsec >= 1000000000u) return false;
    if (out->msg_type == AP2_PTP_DELAY_RESP) {
        if (mlen < 54) return false;
        memcpy(out->req_port_id, buf + 44, 10);
    }
    return true;
}

static const uint64_t NTP_UNIX_EPOCH_DELTA = 2208988800ULL;

uint64_t airplay2_ns_to_ntp(int64_t unix_ns) {
    if (unix_ns < 0) unix_ns = 0;
    uint64_t secs = (uint64_t)(unix_ns / 1000000000LL) + NTP_UNIX_EPOCH_DELTA;
    uint64_t nsec = (uint64_t)(unix_ns % 1000000000LL);
    uint64_t frac = (nsec << 32) / 1000000000ULL;
    return (secs << 32) | (frac & 0xffffffffULL);
}

int64_t airplay2_ntp_to_ns(uint64_t ntp) {
    uint64_t secs = ntp >> 32;
    uint64_t frac = ntp & 0xffffffffULL;
    int64_t unix_secs = (int64_t)secs - (int64_t)NTP_UNIX_EPOCH_DELTA;
    int64_t nsec = (int64_t)((frac * 1000000000ULL) >> 32);
    return unix_secs * 1000000000LL + nsec;
}

void airplay2_clock_init(struct ap2_clock_sync *cs, enum ap2_timing_mode mode, bool allow_no_ptp) {
    if (!cs) return;
    memset(cs, 0, sizeof *cs);
    cs->requested = mode;
    cs->active = (mode == AP2_TIMING_NTP) ? AP2_TIMING_NTP
                 : (mode == AP2_TIMING_PTP_FOLLOW) ? AP2_TIMING_PTP_FOLLOW
                                                   : AP2_TIMING_PTP;
    cs->allow_no_ptp = allow_no_ptp;
}

static bool apply_clock_sample(struct ap2_clock_sync *cs, int64_t offset, int64_t delay,
                               int64_t now_mono_ns) {
    if (delay < 0) return false;
    if (cs->samples == 0) {
        cs->offset_ns = offset;
        cs->mean_delay_ns = delay;
        cs->jitter_ns = 0;
        cs->drift_ppm = 0.0;
    } else {
        int64_t diff = offset - cs->offset_ns;
        int64_t abs_diff = diff < 0 ? -diff : diff;
        cs->jitter_ns = cs->jitter_ns + (abs_diff - cs->jitter_ns) / 8;
        // Exponential moving average (alpha = 1/4 for offset, 1/4 for delay)
        cs->offset_ns = cs->offset_ns + diff / 4;
        cs->mean_delay_ns = cs->mean_delay_ns + (delay - cs->mean_delay_ns) / 4;
        if (now_mono_ns > cs->prev_sample_mono_ns) {
            double dt_s = (double)(now_mono_ns - cs->prev_sample_mono_ns) * 1e-9;
            if (dt_s >= 0.05) {
                double inst_ppm = ((double)(offset - cs->prev_offset_ns) / (dt_s * 1e9)) * 1e6;
                cs->drift_ppm = cs->drift_ppm * 0.75 + inst_ppm * 0.25;
            }
        }
    }
    cs->prev_offset_ns = offset;
    cs->prev_sample_mono_ns = now_mono_ns;
    cs->samples++;
    cs->ptp_misses = 0;
    cs->locked = cs->samples >= 2 && cs->jitter_ns < 50000000LL; // < 50 ms jitter
    return true;
}

bool airplay2_clock_ptp_sample(struct ap2_clock_sync *cs,
                               int64_t t1_master_tx_ns, int64_t t2_slave_rx_ns,
                               int64_t t3_slave_tx_ns, int64_t t4_master_rx_ns,
                               int64_t now_mono_ns) {
    if (!cs) return false;
    // IEEE 1588:
    //   offset = ((t2 - t1) - (t4 - t3)) / 2
    //   meanPathDelay = ((t2 - t1) + (t4 - t3)) / 2
    int64_t d1 = t2_slave_rx_ns - t1_master_tx_ns;
    int64_t d2 = t4_master_rx_ns - t3_slave_tx_ns;
    int64_t offset = (d1 - d2) / 2;
    int64_t delay = (d1 + d2) / 2;
    if (cs->requested == AP2_TIMING_PTP_FOLLOW)
        cs->active = AP2_TIMING_PTP_FOLLOW;
    else
        cs->active = AP2_TIMING_PTP;
    return apply_clock_sample(cs, offset, delay, now_mono_ns);
}

bool airplay2_clock_ntp_sample(struct ap2_clock_sync *cs,
                               uint64_t t1_ntp, uint64_t t2_ntp,
                               uint64_t t3_ntp, uint64_t t4_ntp,
                               int64_t now_mono_ns) {
    if (!cs) return false;
    int64_t t1 = airplay2_ntp_to_ns(t1_ntp);
    int64_t t2 = airplay2_ntp_to_ns(t2_ntp);
    int64_t t3 = airplay2_ntp_to_ns(t3_ntp);
    int64_t t4 = airplay2_ntp_to_ns(t4_ntp);
    // NTP: offset = ((t2 - t1) + (t3 - t4)) / 2, delay = (t4 - t1) - (t3 - t2)
    int64_t offset = ((t2 - t1) + (t3 - t4)) / 2;
    int64_t rtt = (t4 - t1) - (t3 - t2);
    if (rtt < 0) return false;
    cs->active = AP2_TIMING_NTP;
    return apply_clock_sample(cs, offset, rtt / 2, now_mono_ns);
}

void airplay2_clock_ptp_timeout(struct ap2_clock_sync *cs) {
    if (!cs) return;
    cs->ptp_misses++;
    if (cs->ptp_misses >= 3) {
        cs->locked = false;
        if (cs->requested == AP2_TIMING_AUTO || cs->allow_no_ptp) {
            cs->active = AP2_TIMING_NTP;
        }
    }
}

void airplay2_clock_info(const struct ap2_clock_sync *cs, struct ap2_timing_info *out) {
    if (!cs || !out) return;
    memset(out, 0, sizeof *out);
    out->requested_mode = cs->requested;
    out->active_mode = cs->active;
    out->offset_ns = cs->offset_ns;
    out->mean_delay_ns = cs->mean_delay_ns;
    out->jitter_ns = cs->jitter_ns;
    out->rtt_ms = (double)cs->mean_delay_ns * 2.0 / 1e6;
    out->drift_ppm = cs->drift_ppm;
    out->samples = cs->samples;
    out->locked = cs->locked;
    out->ptp_fallback_ntp = (cs->requested != AP2_TIMING_NTP && cs->active == AP2_TIMING_NTP);
}

// --- RTSP / DMAP / bplist00 AirPlay 2 control framing ---

size_t airplay2_rtsp_format(char *out, size_t cap, const char *method, const char *uri,
                            int cseq, const char *dacp_id, const char *active_remote,
                            const char *content_type, const uint8_t *body, size_t body_len,
                            const char *extra_headers) {
    if (!out || !method || !uri || cap < 64) return 0;
    int n = snprintf(out, cap, "%s %s RTSP/1.0\r\nCSeq: %d\r\nUser-Agent: AirPlay/550.10\r\n",
                     method, uri, cseq);
    if (n <= 0 || (size_t)n >= cap) return 0;
    size_t used = (size_t)n;
    if (dacp_id && *dacp_id) {
        n = snprintf(out + used, cap - used, "DACP-ID: %s\r\n", dacp_id);
        if (n <= 0 || used + (size_t)n >= cap) return 0;
        used += (size_t)n;
    }
    if (active_remote && *active_remote) {
        n = snprintf(out + used, cap - used, "Active-Remote: %s\r\n", active_remote);
        if (n <= 0 || used + (size_t)n >= cap) return 0;
        used += (size_t)n;
    }
    if (extra_headers && *extra_headers) {
        n = snprintf(out + used, cap - used, "%s", extra_headers);
        if (n <= 0 || used + (size_t)n >= cap) return 0;
        used += (size_t)n;
    }
    if (content_type && *content_type && body_len > 0) {
        n = snprintf(out + used, cap - used, "Content-Type: %s\r\nContent-Length: %zu\r\n",
                     content_type, body_len);
        if (n <= 0 || used + (size_t)n >= cap) return 0;
        used += (size_t)n;
    }
    if (cap - used < 2 + body_len + 1) return 0;
    memcpy(out + used, "\r\n", 2);
    used += 2;
    if (body && body_len > 0) {
        memcpy(out + used, body, body_len);
        used += body_len;
    }
    out[used] = 0;
    return used;
}

bool airplay2_rtsp_parse_response(const uint8_t *buf, size_t len, struct ap2_rtsp_response *out) {
    if (!buf || !out || len < 16) return false;
    memset(out, 0, sizeof *out);
    const uint8_t *end = NULL;
    for (size_t i = 0; i + 3 < len; ++i) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            end = buf + i + 4;
            break;
        }
    }
    if (!end) return false;
    size_t hlen = (size_t)(end - buf);
    out->header_len = hlen;
    char hdr[4096];
    if (hlen >= sizeof hdr) return false;
    memcpy(hdr, buf, hlen);
    hdr[hlen] = 0;

    char *p = hdr;
    char *line = strsep(&p, "\r");
    if (!line || (strncmp(line, "RTSP/1.0 ", 9) && strncmp(line, "HTTP/1.1 ", 9))) return false;
    out->status = atoi(line + 9);
    if (out->status < 100 || out->status > 599) return false;
    if (p && *p == '\n') ++p;
    while (p && *p) {
        char *nl = strstr(p, "\r\n");
        if (!nl) break;
        *nl = 0;
        if (!*p) break;
        char *colon = strchr(p, ':');
        if (colon) {
            *colon++ = 0;
            while (*colon == ' ' || *colon == '\t') ++colon;
            if (!strcasecmp(p, "CSeq"))
                out->cseq = atoi(colon);
            else if (!strcasecmp(p, "Content-Length"))
                out->content_len = (size_t)strtoull(colon, NULL, 10);
            else if (!strcasecmp(p, "Content-Type"))
                COPY(out->content_type, colon);
        }
        p = nl + 2;
    }
    return true;
}

float airplay2_volume_linear_to_db(double linear_0_to_1) {
    if (linear_0_to_1 <= 0.0005) return -144.0f;
    if (linear_0_to_1 >= 1.0) return 0.0f;
    // AirPlay volume range is [-30.0 dB, 0.0 dB] (mute = -144.0 dB).
    double db = 20.0 * log10(linear_0_to_1);
    if (db < -30.0) db = -30.0;
    if (db > 0.0) db = 0.0;
    return (float)db;
}

size_t airplay2_format_volume_request(char *out, size_t cap, const char *uri, int cseq,
                                      float volume_db) {
    if (volume_db <= -100.0f)
        volume_db = -144.0f;
    else if (volume_db < -30.0f)
        volume_db = -30.0f;
    else if (volume_db > 0.0f)
        volume_db = 0.0f;
    char body[64];
    int blen = snprintf(body, sizeof body, "volume: %.6f\r\n", (double)volume_db);
    if (blen <= 0 || (size_t)blen >= sizeof body) return 0;
    return airplay2_rtsp_format(out, cap, "SET_PARAMETER", uri, cseq, NULL, NULL,
                                "text/parameters", (const uint8_t *)body, (size_t)blen, NULL);
}

static size_t dmap_append_str(uint8_t *buf, size_t cap, size_t pos, const char tag[4], const char *val) {
    if (!val || !*val) return pos;
    size_t vlen = strlen(val);
    if (pos + 8 + vlen > cap) return 0;
    memcpy(buf + pos, tag, 4);
    wr_be32(buf + pos + 4, (uint32_t)vlen);
    memcpy(buf + pos + 8, val, vlen);
    return pos + 8 + vlen;
}

size_t airplay2_dmap_now_playing(const struct ap2_now_playing *np, uint8_t *out, size_t cap) {
    if (!np || !out || cap < 16) return 0;
    size_t pos = 8; // Reserve 8 bytes for outer "mlit" container.
    pos = dmap_append_str(out, cap, pos, "minm", np->title);
    if (!pos) return 0;
    pos = dmap_append_str(out, cap, pos, "asar", np->artist);
    if (!pos) return 0;
    pos = dmap_append_str(out, cap, pos, "asal", np->album);
    if (!pos) return 0;
    memcpy(out, "mlit", 4);
    wr_be32(out + 4, (uint32_t)(pos - 8));
    return pos;
}

// Compact self-contained Apple binary plist ("bplist00") writer for SETUP & nowPlaying.
struct bplist_writer {
    uint8_t *buf;
    size_t cap, pos;
    uint32_t offsets[64];
    uint32_t count;
    bool failed;
};

static void bp_init(struct bplist_writer *w, uint8_t *buf, size_t cap) {
    memset(w, 0, sizeof *w);
    w->buf = buf;
    w->cap = cap;
    if (cap < 40) {
        w->failed = true;
        return;
    }
    memcpy(buf, "bplist00", 8);
    w->pos = 8;
}

static void bp_write(struct bplist_writer *w, const void *data, size_t n) {
    if (w->failed || w->pos + n > w->cap) {
        w->failed = true;
        return;
    }
    memcpy(w->buf + w->pos, data, n);
    w->pos += n;
}

static void bp_write_u8(struct bplist_writer *w, uint8_t b) { bp_write(w, &b, 1); }

static void bp_write_len_marker(struct bplist_writer *w, uint8_t high_nibble, size_t len) {
    if (len < 15) {
        bp_write_u8(w, (uint8_t)((high_nibble << 4) | (len & 0x0fu)));
    } else if (len < 256) {
        bp_write_u8(w, (uint8_t)((high_nibble << 4) | 0x0fu));
        bp_write_u8(w, 0x10); // 1-byte int
        bp_write_u8(w, (uint8_t)len);
    } else {
        bp_write_u8(w, (uint8_t)((high_nibble << 4) | 0x0fu));
        bp_write_u8(w, 0x11); // 2-byte int
        uint8_t be[2];
        wr_be16(be, (uint16_t)len);
        bp_write(w, be, 2);
    }
}

static uint32_t bp_mark(struct bplist_writer *w) {
    if (w->count >= LEN(w->offsets)) {
        w->failed = true;
        return 0;
    }
    uint32_t id = w->count++;
    w->offsets[id] = (uint32_t)w->pos;
    return id;
}

static uint32_t bp_str(struct bplist_writer *w, const char *s) {
    uint32_t id = bp_mark(w);
    size_t len = strlen(s);
    bp_write_len_marker(w, 0x05, len); // ASCII/UTF-8 string
    bp_write(w, s, len);
    return id;
}

static uint32_t bp_u64(struct bplist_writer *w, uint64_t v) {
    uint32_t id = bp_mark(w);
    bp_write_u8(w, 0x13); // 8-byte int
    uint8_t be[8];
    wr_be64(be, v);
    bp_write(w, be, 8);
    return id;
}

static uint32_t bp_bool(struct bplist_writer *w, bool v) {
    uint32_t id = bp_mark(w);
    bp_write_u8(w, v ? 0x09 : 0x08);
    return id;
}

static uint32_t bp_data(struct bplist_writer *w, const uint8_t *d, size_t n) {
    uint32_t id = bp_mark(w);
    bp_write_len_marker(w, 0x04, n);
    bp_write(w, d, n);
    return id;
}

static uint32_t bp_dict(struct bplist_writer *w, const uint32_t *keys, const uint32_t *vals, size_t n) {
    uint32_t id = bp_mark(w);
    bp_write_len_marker(w, 0x0d, n);
    for (size_t i = 0; i < n; ++i) bp_write_u8(w, (uint8_t)keys[i]);
    for (size_t i = 0; i < n; ++i) bp_write_u8(w, (uint8_t)vals[i]);
    return id;
}

static size_t bp_finish(struct bplist_writer *w, uint32_t root_id) {
    if (w->failed) return 0;
    uint64_t offset_table = (uint64_t)w->pos;
    for (uint32_t i = 0; i < w->count; ++i) {
        uint8_t be[4];
        wr_be32(be, w->offsets[i]);
        bp_write(w, be, 4);
    }
    uint8_t trailer[32] = {0};
    trailer[6] = 4; // offsetIntSize = 4 bytes
    trailer[7] = 1; // objectRefSize = 1 byte
    wr_be64(trailer + 8, (uint64_t)w->count);
    wr_be64(trailer + 16, (uint64_t)root_id);
    wr_be64(trailer + 24, offset_table);
    bp_write(w, trailer, sizeof trailer);
    return w->failed ? 0 : w->pos;
}

size_t airplay2_bplist_now_playing(const struct ap2_now_playing *np, uint8_t *out, size_t cap) {
    if (!np || !out) return 0;
    struct bplist_writer w;
    bp_init(&w, out, cap);
    uint32_t k[6], v[6];
    size_t n = 0;
    k[n] = bp_str(&w, "title");    v[n] = bp_str(&w, np->title); n++;
    k[n] = bp_str(&w, "artist");   v[n] = bp_str(&w, np->artist); n++;
    k[n] = bp_str(&w, "album");    v[n] = bp_str(&w, np->album); n++;
    k[n] = bp_str(&w, "duration"); v[n] = bp_u64(&w, (uint64_t)(np->duration_secs * 1000.0)); n++;
    k[n] = bp_str(&w, "elapsed");  v[n] = bp_u64(&w, (uint64_t)(np->elapsed_secs * 1000.0)); n++;
    k[n] = bp_str(&w, "playing");  v[n] = bp_bool(&w, np->playing); n++;
    uint32_t root = bp_dict(&w, k, v, n);
    return bp_finish(&w, root);
}

size_t airplay2_bplist_setup(enum ap2_timing_mode timing, enum ap2_codec codec,
                             const uint8_t shk[32], uint64_t stream_conn_id,
                             uint8_t *out, size_t cap) {
    if (!out || !shk) return 0;
    struct bplist_writer w;
    bp_init(&w, out, cap);
    uint32_t k[6], v[6];
    size_t n = 0;
    k[n] = bp_str(&w, "timingProtocol");
    v[n] = bp_str(&w, timing == AP2_TIMING_NTP ? "NTP" : "PTP");
    n++;
    k[n] = bp_str(&w, "type");
    v[n] = bp_u64(&w, 96); // Realtime AirPlay 2 audio stream
    n++;
    k[n] = bp_str(&w, "ct");
    v[n] = bp_u64(&w, codec == AP2_CODEC_ALAC_UNCOMPRESSED ? 2 : 1); // 2=ALAC, 1=PCM
    n++;
    k[n] = bp_str(&w, "spf");
    v[n] = bp_u64(&w, AP2_SAMPLES_PER_PACKET);
    n++;
    k[n] = bp_str(&w, "shk");
    v[n] = bp_data(&w, shk, 32);
    n++;
    k[n] = bp_str(&w, "streamConnectionID");
    v[n] = bp_u64(&w, stream_conn_id);
    n++;
    uint32_t root = bp_dict(&w, k, v, n);
    return bp_finish(&w, root);
}

size_t airplay2_format_dmap_request(char *out, size_t cap, const char *uri, int cseq,
                                    uint32_t rtp_time, const struct ap2_now_playing *np) {
    uint8_t dmap[1024];
    size_t dlen = airplay2_dmap_now_playing(np, dmap, sizeof dmap);
    if (!dlen) return 0;
    char extra[64];
    snprintf(extra, sizeof extra, "RTP-Info: rtptime=%u\r\n", rtp_time);
    return airplay2_rtsp_format(out, cap, "SET_PARAMETER", uri, cseq, NULL, NULL,
                                "application/x-dmap-tagged", dmap, dlen, extra);
}

size_t airplay2_format_artwork_request(char *out, size_t cap, const char *uri, int cseq,
                                       uint32_t rtp_time, const uint8_t *jpeg, size_t jpeg_len) {
    if (!jpeg || !jpeg_len) return 0;
    char extra[64];
    snprintf(extra, sizeof extra, "RTP-Info: rtptime=%u\r\n", rtp_time);
    return airplay2_rtsp_format(out, cap, "SET_PARAMETER", uri, cseq, NULL, NULL,
                                "image/jpeg", jpeg, jpeg_len, extra);
}

// --- PCM / ALAC-uncompressed RTP packetizer ---

bool airplay2_packetizer_init(struct ap2_packetizer *pk, enum ap2_codec codec,
                              uint32_t ring_ms, uint32_t lead_ms, uint32_t headroom_ms,
                              uint32_t ssrc, const uint8_t audio_key_opt[32]) {
    if (!pk) return false;
    memset(pk, 0, sizeof *pk);
    if (ring_ms < 100) ring_ms = 2000;
    if (ring_ms > 10000) ring_ms = 10000;
    uint32_t cap_frames = (uint32_t)(((uint64_t)ring_ms * AP2_SAMPLE_RATE) / 1000u);
    if (cap_frames < AP2_SAMPLES_PER_PACKET * 4) cap_frames = AP2_SAMPLES_PER_PACKET * 4;
    pk->ring = calloc((size_t)cap_frames * AP2_CHANNELS, sizeof(int16_t));
    if (!pk->ring) return false;
    pk->codec = codec;
    pk->ssrc = ssrc;
    pk->ring_cap_frames = cap_frames;
    pk->first_packet = true;
    if (audio_key_opt) {
        memcpy(pk->audio_key, audio_key_opt, 32);
        pk->encrypted = true;
    }
    pk->stats.buffer_capacity_frames = cap_frames;
    pk->stats.lead_ms = lead_ms;
    pk->stats.headroom_ms = headroom_ms;
    pk->stats.volume_db = 0.0f;
    return true;
}

void airplay2_packetizer_free(struct ap2_packetizer *pk) {
    if (!pk) return;
    free(pk->ring);
    memset(pk, 0, sizeof *pk);
}

uint32_t airplay2_packetizer_write_pcm(struct ap2_packetizer *pk, const int16_t *interleaved_stereo,
                                       uint32_t frames) {
    if (!pk || !pk->ring || !interleaved_stereo || frames == 0) return 0;
    uint32_t free_frames = pk->ring_cap_frames - pk->ring_count;
    uint32_t take_frames = frames < free_frames ? frames : free_frames;
    for (uint32_t i = 0; i < take_frames; ++i) {
        uint32_t idx = pk->ring_write * AP2_CHANNELS;
        pk->ring[idx] = interleaved_stereo[i * 2];
        pk->ring[idx + 1] = interleaved_stereo[i * 2 + 1];
        pk->ring_write = (pk->ring_write + 1) % pk->ring_cap_frames;
    }
    pk->ring_count += take_frames;
    pk->stats.frames_written += take_frames;
    pk->stats.buffer_frames = pk->ring_count;
    return take_frames;
}

void airplay2_packetizer_flush(struct ap2_packetizer *pk) {
    if (!pk) return;
    pk->ring_read = pk->ring_write = pk->ring_count = 0;
    pk->first_packet = true;
    pk->stats.buffer_frames = 0;
    pk->stats.flushes++;
}

size_t airplay2_packetizer_next_rtp(struct ap2_packetizer *pk, uint8_t *out, size_t out_cap) {
    if (!pk || !pk->ring || !out) return 0;
    if (pk->ring_count < AP2_SAMPLES_PER_PACKET) {
        pk->stats.underruns++;
        return 0;
    }
    // 12-byte RTP header + payload + optional 24-byte AEAD trailer (16 tag + 8 nonce).
    size_t raw_payload_len = (pk->codec == AP2_CODEC_ALAC_UNCOMPRESSED)
                                 ? (3u + AP2_SAMPLES_PER_PACKET * 4u)
                                 : (AP2_SAMPLES_PER_PACKET * 4u);
    size_t need = 12u + raw_payload_len + (pk->encrypted ? 24u : 0u);
    if (out_cap < need) return 0;

    // RTP header
    out[0] = 0x80;
    out[1] = (uint8_t)(0x60u | (pk->first_packet ? 0x80u : 0x00u));
    wr_be16(out + 2, pk->seq);
    wr_be32(out + 4, pk->rtp_timestamp);
    wr_be32(out + 8, pk->ssrc);

    uint8_t plain[3 + AP2_SAMPLES_PER_PACKET * 4];
    size_t p = 0;
    if (pk->codec == AP2_CODEC_ALAC_UNCOMPRESSED) {
        // ALAC uncompressed stereo frame header (CPE=1, instance=0, unused=0, hasSize=0, uncompressed=1)
        plain[0] = 0x20;
        plain[1] = 0x00;
        plain[2] = 0x12;
        p = 3;
    }
    for (uint32_t i = 0; i < AP2_SAMPLES_PER_PACKET; ++i) {
        uint32_t idx = pk->ring_read * AP2_CHANNELS;
        uint16_t l = (uint16_t)pk->ring[idx];
        uint16_t r = (uint16_t)pk->ring[idx + 1];
        wr_be16(plain + p, l);
        wr_be16(plain + p + 2, r);
        p += 4;
        pk->ring_read = (pk->ring_read + 1) % pk->ring_cap_frames;
    }
    pk->ring_count -= AP2_SAMPLES_PER_PACKET;
    size_t total = 12 + p;

    if (pk->encrypted) {
        uint8_t nonce12[12];
        uint64_t pkt_nonce = pk->stats.packets_sent;
        airplay2_hap_nonce_u64(nonce12, pkt_nonce);
        uint8_t tag[16];
        // AirPlay 2 realtime audio AAD is RTP bytes 4..11 (timestamp + SSRC).
        if (!airplay2_chacha20_seal(pk->audio_key, nonce12, out + 4, 8, plain, p, out + 12, tag))
            return 0;
        memcpy(out + 12 + p, tag, 16);
        wr_le64(out + 12 + p + 16, pkt_nonce);
        total = 12 + p + 24;
    } else {
        memcpy(out + 12, plain, p);
    }

    pk->seq++;
    pk->rtp_timestamp += AP2_SAMPLES_PER_PACKET;
    pk->first_packet = false;
    pk->stats.frames_sent += AP2_SAMPLES_PER_PACKET;
    pk->stats.packets_sent++;
    pk->stats.buffer_frames = pk->ring_count;
    return total;
}

// --- Pear App Integration & Cancellable Background Worker ---

enum ap2_worker_msg_code {
    AP2_MSG_FOUND_DEVICE = 1,
    AP2_MSG_SCAN_DONE = 2,
    AP2_MSG_PAIR_PIN_READY = 3,
    AP2_MSG_PAIR_DONE = 4,
    AP2_MSG_READY = 5,
    AP2_MSG_TELEMETRY = 6,
    AP2_MSG_ERROR = 7,
    // Parent -> worker commands:
    AP2_CMD_PIN = 20,
    AP2_CMD_NOW_PLAYING = 21,
    AP2_CMD_VOLUME = 22,
    AP2_CMD_FLUSH = 23
};

struct ap2_ipc_msg {
    enum ap2_worker_msg_code code;
    struct ap2_device device;
    struct ap2_credential cred;
    struct ap2_stats stats;
    struct ap2_timing_info timing;
    struct ap2_now_playing np;
    float volume_db;
    char text[180];
};

struct airplay2 {
    struct ap2_device devices[AP2_MAX_DEVICES];
    int count;
    struct ap2_credential creds[AP2_MAX_CREDS];
    size_t cred_count;
    bool creds_loaded;
    int fd;
    pid_t pid;
    bool scanning, pairing_active, awaiting_pin, routed, live;
    enum ap2_timing_mode timing_pref;
    char sink[64], address[32], message[180];
    char last_track_id[25], last_track_name[128];
    double last_volume;
    bool last_playing;
    struct ap2_stats stats;
    struct ap2_timing_info timing;
};

static bool ap2_status(struct app *a, const char *msg) {
    COPY(a->status, msg);
    if (a->airplay2) COPY(a->airplay2->message, msg);
    a->dirty = true;
    return false;
}

static struct airplay2 *ap2_ensure(struct app *a) {
    if (!a->airplay2) {
        a->airplay2 = take(&a->storage, sizeof *a->airplay2);
        if (a->airplay2) {
            a->airplay2->fd = -1;
            a->airplay2->timing_pref = AP2_TIMING_AUTO;
            a->airplay2->last_volume = -1.0;
        }
    }
    return a->airplay2;
}

static void ap2_load_creds(struct app *a) {
    struct airplay2 *ap = ap2_ensure(a);
    if (!ap || ap->creds_loaded || !a->root[0]) return;
    ap->creds_loaded = true;
    char kpath[PATH_MAX], cpath[PATH_MAX];
    if (snprintf(kpath, sizeof kpath, "%s/airplay2.key", a->root) >= PATH_MAX ||
        snprintf(cpath, sizeof cpath, "%s/airplay2-creds.enc", a->root) >= PATH_MAX)
        return;
    uint8_t key[32];
    if (airplay2_cred_load_or_init_key(kpath, key)) {
        (void)airplay2_cred_load(cpath, key, ap->creds, AP2_MAX_CREDS, &ap->cred_count);
        OPENSSL_cleanse(key, sizeof key);
    }
}

static void ap2_store_cred(struct app *a, const struct ap2_credential *cred) {
    struct airplay2 *ap = ap2_ensure(a);
    if (!ap || !cred || !cred->device_id[0]) return;
    ap2_load_creds(a);
    size_t slot = ap->cred_count;
    for (size_t i = 0; i < ap->cred_count; ++i) {
        if (!strcmp(ap->creds[i].device_id, cred->device_id)) {
            slot = i;
            break;
        }
    }
    if (slot < AP2_MAX_CREDS) {
        ap->creds[slot] = *cred;
        if (slot == ap->cred_count) ap->cred_count++;
    }
    if (!a->root[0]) return;
    char kpath[PATH_MAX], cpath[PATH_MAX];
    if (snprintf(kpath, sizeof kpath, "%s/airplay2.key", a->root) >= PATH_MAX ||
        snprintf(cpath, sizeof cpath, "%s/airplay2-creds.enc", a->root) >= PATH_MAX)
        return;
    uint8_t key[32];
    if (airplay2_cred_load_or_init_key(kpath, key)) {
        (void)airplay2_cred_save(cpath, key, ap->creds, ap->cred_count);
        OPENSSL_cleanse(key, sizeof key);
    }
}

static const struct ap2_credential *ap2_find_cred(struct app *a, const char *device_id,
                                                  const char *address) {
    struct airplay2 *ap = ap2_ensure(a);
    if (!ap) return NULL;
    ap2_load_creds(a);
    for (size_t i = 0; i < ap->cred_count; ++i) {
        if (device_id && *device_id && !strcmp(ap->creds[i].device_id, device_id))
            return &ap->creds[i];
        if (address && *address && !strcmp(ap->creds[i].address, address))
            return &ap->creds[i];
    }
    return NULL;
}

static void ap2_worker_send(int fd, const struct ap2_ipc_msg *m) {
    (void)send(fd, m, sizeof *m, MSG_NOSIGNAL);
}

static void ap2_worker_err(int fd, const char *text) {
    struct ap2_ipc_msg m = {.code = AP2_MSG_ERROR};
    COPY(m.text, text);
    ap2_worker_send(fd, &m);
}

static pid_t ap2_spawn_helper(char *const argv[], int out_fd) {
    pid_t owner = getpid(), child = fork();
    if (!child) {
        int nil = open("/dev/null", O_RDWR);
        if (nil < 0 || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != owner ||
            dup2(nil, 0) < 0 || dup2(out_fd < 0 ? nil : out_fd, 1) < 0 || dup2(nil, 2) < 0 ||
            pear_syscall6(SYS_close_range, 3, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(125);
        setenv("LC_ALL", "C", 1);
        execv(argv[0], argv);
        _exit(127);
    }
    return child;
}

static void ap2_worker_scan(int report_fd) {
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) {
        ap2_worker_err(report_fd, "Could not start AirPlay 2 discovery.");
        return;
    }
    char *args[] = {"/usr/bin/avahi-browse", "-rpt", "_airplay._tcp", NULL};
    pid_t child = ap2_spawn_helper(args, p[1]);
    close(p[1]);
    struct area buf = area_new(256 * 1024, false);
    size_t used = 0;
    int64_t deadline = mono_ms() + 8000;
    while (buf.base && child > 0 && used + 1 < buf.size && mono_ms() < deadline) {
        struct pollfd f = {p[0], POLLIN, 0};
        if (poll(&f, 1, 100) <= 0) continue;
        ssize_t n = read(p[0], (char *)buf.base + used, buf.size - used - 1);
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(p[0]);
    if (child > 0) {
        kill(child, SIGKILL);
        while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (!buf.base) {
        ap2_worker_err(report_fd, "Out of memory during AirPlay 2 scan.");
        return;
    }
    ((char *)buf.base)[used] = 0;
    char *rest = buf.base, *line;
    int sent = 0;
    while (sent < AP2_MAX_DEVICES && (line = strsep(&rest, "\r\n"))) {
        struct ap2_ipc_msg m = {.code = AP2_MSG_FOUND_DEVICE};
        if (airplay2_parse_service(line, &m.device)) {
            ap2_worker_send(report_fd, &m);
            ++sent;
        }
    }
    area_free(&buf);
    struct ap2_ipc_msg done = {.code = AP2_MSG_SCAN_DONE};
    ap2_worker_send(report_fd, &done);
}

static bool ap2_sock_write_all(int fd, const uint8_t *buf, size_t len, int timeout_ms) {
    int64_t deadline = mono_ms() + timeout_ms;
    size_t pos = 0;
    while (pos < len) {
        ssize_t n = send(fd, buf + pos, len - pos, MSG_NOSIGNAL);
        if (n > 0) {
            pos += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
            int rem = (int)(deadline - mono_ms());
            if (rem <= 0) return false;
            struct pollfd pf = {fd, POLLOUT, 0};
            if (poll(&pf, 1, rem) <= 0) return false;
            continue;
        }
        return false;
    }
    return true;
}

static ssize_t ap2_rtsp_exchange(int fd, struct ap2_hap_channel *ch,
                                 const char *req, size_t req_len,
                                 uint8_t *resp, size_t resp_cap,
                                 struct ap2_rtsp_response *parsed) {
    uint8_t wire[8192];
    const uint8_t *send_buf = (const uint8_t *)req;
    size_t send_len = req_len;
    if (ch && ch->active) {
        send_len = airplay2_channel_encrypt(ch, (const uint8_t *)req, req_len, wire, sizeof wire);
        if (!send_len) return -1;
        send_buf = wire;
    }
    if (!ap2_sock_write_all(fd, send_buf, send_len, 4000)) return -1;
    uint8_t raw[8192];
    size_t used = 0;
    int64_t deadline = mono_ms() + 4000;
    while (mono_ms() < deadline && used < sizeof raw) {
        struct pollfd pf = {fd, POLLIN, 0};
        int rem = (int)(deadline - mono_ms());
        if (rem <= 0 || poll(&pf, 1, rem) <= 0) break;
        ssize_t n = recv(fd, raw + used, sizeof raw - used, 0);
        if (n <= 0) break;
        used += (size_t)n;
        if (ch && ch->active) {
            size_t pt_len = 0;
            if (airplay2_channel_decrypt(ch, raw, used, resp, resp_cap, &pt_len) &&
                airplay2_rtsp_parse_response(resp, pt_len, parsed) &&
                pt_len >= parsed->header_len + parsed->content_len)
                return (ssize_t)pt_len;
        } else {
            if (used > resp_cap) return -1;
            memcpy(resp, raw, used);
            if (airplay2_rtsp_parse_response(resp, used, parsed) &&
                used >= parsed->header_len + parsed->content_len)
                return (ssize_t)used;
        }
    }
    return -1;
}

static int ap2_tcp_connect(const struct sockaddr_in *sa) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int rc = connect(fd, (const struct sockaddr *)sa, sizeof *sa);
    if (rc != 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    struct pollfd pf = {fd, POLLOUT, 0};
    if (rc != 0 && poll(&pf, 1, 5000) <= 0) {
        close(fd);
        return -1;
    }
    int err = 0;
    socklen_t elen = sizeof err;
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) != 0 || err != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void ap2_worker_pair(int report_fd, const struct ap2_device *dev) {
    struct sockaddr_in sa;
    if (!airplay2_endpoint(dev->address, &sa)) {
        ap2_worker_err(report_fd, "Invalid AirPlay 2 speaker address.");
        return;
    }
    int fd = ap2_tcp_connect(&sa);
    if (fd < 0) {
        ap2_worker_err(report_fd, "Could not reach AirPlay 2 speaker.");
        return;
    }
    int cseq = 1;
    char req[4096];
    uint8_t resp[4096];
    struct ap2_rtsp_response r;
    // Trigger on-screen PIN display.
    size_t rlen = airplay2_rtsp_format(req, sizeof req, "POST", "/pair-pin-start", cseq++,
                                       NULL, NULL, NULL, NULL, 0, NULL);
    if (ap2_rtsp_exchange(fd, NULL, req, rlen, resp, sizeof resp, &r) < 0 || r.status != 200) {
        close(fd);
        ap2_worker_err(report_fd, "Speaker refused PIN pairing start.");
        return;
    }
    // Send Pair-Setup M1.
    struct ap2_pair_setup ps;
    uint8_t tlv[2048], tlv_out[2048];
    size_t m1_len = airplay2_ps_m1(&ps, "pear-music-ap2", NULL, false, tlv, sizeof tlv);
    rlen = airplay2_rtsp_format(req, sizeof req, "POST", "/pair-setup", cseq++, NULL, NULL,
                                "application/octet-stream", tlv, m1_len, NULL);
    if (!m1_len || ap2_rtsp_exchange(fd, NULL, req, rlen, resp, sizeof resp, &r) < 0 || r.status != 200) {
        close(fd);
        ap2_worker_err(report_fd, "AirPlay 2 Pair-Setup M1 failed.");
        return;
    }
    const uint8_t *m2 = resp + r.header_len;
    size_t m2_len = r.content_len;
    uint8_t m2_copy[2048];
    if (m2_len > sizeof m2_copy) {
        close(fd);
        ap2_worker_err(report_fd, "AirPlay 2 Pair-Setup M2 too large.");
        return;
    }
    memcpy(m2_copy, m2, m2_len);

    // Notify parent to prompt user for the 4-digit PIN.
    struct ap2_ipc_msg ready_pin = {.code = AP2_MSG_PAIR_PIN_READY};
    COPY(ready_pin.text, "Enter the 4-digit PIN displayed on the AirPlay 2 speaker.");
    ap2_worker_send(report_fd, &ready_pin);

    // Wait up to 90s for PIN from parent.
    struct pollfd pf = {report_fd, POLLIN, 0};
    struct ap2_ipc_msg cmd;
    if (poll(&pf, 1, 90000) <= 0 || recv(report_fd, &cmd, sizeof cmd, 0) != (ssize_t)sizeof cmd ||
        cmd.code != AP2_CMD_PIN) {
        close(fd);
        ap2_worker_err(report_fd, "AirPlay 2 PIN entry timed out or cancelled.");
        return;
    }
    uint8_t herr = 0;
    size_t m3_len = airplay2_ps_m2_to_m3(&ps, m2_copy, m2_len, cmd.text, tlv_out, sizeof tlv_out, &herr);
    rlen = airplay2_rtsp_format(req, sizeof req, "POST", "/pair-setup", cseq++, NULL, NULL,
                                "application/octet-stream", tlv_out, m3_len, NULL);
    if (!m3_len || ap2_rtsp_exchange(fd, NULL, req, rlen, resp, sizeof resp, &r) < 0 || r.status != 200) {
        close(fd);
        ap2_worker_err(report_fd, herr ? airplay2_hap_error_str(herr) : "AirPlay 2 PIN verification failed.");
        return;
    }
    size_t m5_len = airplay2_ps_m4_to_m5(&ps, resp + r.header_len, r.content_len,
                                         tlv_out, sizeof tlv_out, &herr);
    rlen = airplay2_rtsp_format(req, sizeof req, "POST", "/pair-setup", cseq++, NULL, NULL,
                                "application/octet-stream", tlv_out, m5_len, NULL);
    if (!m5_len || ap2_rtsp_exchange(fd, NULL, req, rlen, resp, sizeof resp, &r) < 0 || r.status != 200) {
        close(fd);
        ap2_worker_err(report_fd, herr ? airplay2_hap_error_str(herr) : "AirPlay 2 Pair-Setup M5 failed.");
        return;
    }
    struct ap2_ipc_msg done = {.code = AP2_MSG_PAIR_DONE};
    if (!airplay2_ps_m6_finish(&ps, resp + r.header_len, r.content_len, &done.cred, &herr)) {
        close(fd);
        ap2_worker_err(report_fd, herr ? airplay2_hap_error_str(herr) : "AirPlay 2 Pair-Setup M6 failed.");
        return;
    }
    COPY(done.cred.name, dev->name);
    COPY(done.cred.model, dev->model);
    COPY(done.cred.address, dev->address);
    if (dev->device_id[0]) COPY(done.cred.device_id, dev->device_id);
    close(fd);
    ap2_worker_send(report_fd, &done);
}

static void ap2_worker_stream(int report_fd, const struct sockaddr_in *sa, const char *sink,
                              enum ap2_timing_mode timing, const struct ap2_credential *cred,
                              bool have_cred) {
    int rtsp_fd = ap2_tcp_connect(sa);
    if (rtsp_fd < 0) {
        ap2_worker_err(report_fd, "Could not connect to AirPlay 2 speaker.");
        return;
    }
    int cseq = 1;
    char req[4096];
    uint8_t resp[4096];
    struct ap2_rtsp_response r;
    struct ap2_hap_channel ch = {0};

    // 1. GET /info
    size_t rlen = airplay2_rtsp_format(req, sizeof req, "GET", "/info", cseq++,
                                       NULL, NULL, NULL, NULL, 0, NULL);
    if (ap2_rtsp_exchange(rtsp_fd, NULL, req, rlen, resp, sizeof resp, &r) < 0 || r.status != 200) {
        close(rtsp_fd);
        ap2_worker_err(report_fd, "AirPlay 2 /info handshake failed.");
        return;
    }

    // 2. Pair-Verify (when paired) or Transient Pair-Setup
    if (have_cred) {
        struct ap2_pair_verify pv;
        uint8_t tlv[1024], tlv_out[1024];
        uint8_t herr = 0;
        size_t m1_len = airplay2_pv_m1(&pv, cred, tlv, sizeof tlv);
        rlen = airplay2_rtsp_format(req, sizeof req, "POST", "/pair-verify", cseq++, NULL, NULL,
                                    "application/octet-stream", tlv, m1_len, NULL);
        if (!m1_len || ap2_rtsp_exchange(rtsp_fd, NULL, req, rlen, resp, sizeof resp, &r) < 0 ||
            r.status != 200) {
            close(rtsp_fd);
            ap2_worker_err(report_fd, "AirPlay 2 Pair-Verify M1 failed.");
            return;
        }
        size_t m3_len = airplay2_pv_m2_to_m3(&pv, resp + r.header_len, r.content_len,
                                             tlv_out, sizeof tlv_out, &herr);
        rlen = airplay2_rtsp_format(req, sizeof req, "POST", "/pair-verify", cseq++, NULL, NULL,
                                    "application/octet-stream", tlv_out, m3_len, NULL);
        if (!m3_len || ap2_rtsp_exchange(rtsp_fd, NULL, req, rlen, resp, sizeof resp, &r) < 0 ||
            r.status != 200 ||
            !airplay2_pv_m4_finish(&pv, resp + r.header_len, r.content_len, &ch, &herr)) {
            close(rtsp_fd);
            ap2_worker_err(report_fd, herr ? airplay2_hap_error_str(herr) : "AirPlay 2 Pair-Verify failed.");
            return;
        }
    } else {
        struct ap2_pair_setup ps;
        uint8_t tlv[1024];
        size_t m1_len = airplay2_ps_m1(&ps, "pear-music-ap2", NULL, true, tlv, sizeof tlv);
        rlen = airplay2_rtsp_format(req, sizeof req, "POST", "/pair-setup", cseq++, NULL, NULL,
                                    "application/octet-stream", tlv, m1_len, NULL);
        if (!m1_len || ap2_rtsp_exchange(rtsp_fd, NULL, req, rlen, resp, sizeof resp, &r) < 0) {
            close(rtsp_fd);
            ap2_worker_err(report_fd, "AirPlay 2 transient Pair-Setup failed.");
            return;
        }
        if (r.status == 470) {
            close(rtsp_fd);
            ap2_worker_err(report_fd, "Speaker requires PIN pairing before connecting.");
            return;
        }
    }

    // 3. SETUP with bplist00 + audio key
    uint8_t shk[32];
    if (RAND_bytes(shk, sizeof shk) != 1) {
        close(rtsp_fd);
        ap2_worker_err(report_fd, "Random audio key generation failed.");
        return;
    }
    uint8_t bplist[1024];
    char uri[96], host_ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &sa->sin_addr, host_ip, sizeof host_ip);
    snprintf(uri, sizeof uri, "rtsp://%s/%u", host_ip, (unsigned)getpid());
    size_t blen = airplay2_bplist_setup(timing, AP2_CODEC_ALAC_UNCOMPRESSED, shk,
                                        (uint64_t)getpid(), bplist, sizeof bplist);
    rlen = airplay2_rtsp_format(req, sizeof req, "SETUP", uri, cseq++, NULL, NULL,
                                "application/x-apple-binary-plist", bplist, blen, NULL);
    if (!blen || ap2_rtsp_exchange(rtsp_fd, &ch, req, rlen, resp, sizeof resp, &r) < 0 ||
        r.status != 200) {
        close(rtsp_fd);
        ap2_worker_err(report_fd, "AirPlay 2 SETUP failed.");
        return;
    }
    // 4. RECORD
    rlen = airplay2_rtsp_format(req, sizeof req, "RECORD", uri, cseq++, NULL, NULL, NULL, NULL, 0,
                                "Range: npt=0-\r\nRTP-Info: seq=0;rtptime=0\r\n");
    (void)ap2_rtsp_exchange(rtsp_fd, &ch, req, rlen, resp, sizeof resp, &r);

    // 5. Create disposable PipeWire null sink + capture 44.1 kHz stereo PCM
    char pw_args[384];
    snprintf(pw_args, sizeof pw_args,
             "{ factory.name = support.null-audio-sink node.name = %s "
             "node.description = \"Pear AirPlay 2\" media.class = Audio/Sink "
             "audio.position = [ FL FR ] node.virtual = true priority.session = 0 "
             "object.linger = false }",
             sink);
    char *create[] = {"/usr/bin/pw-cli", "-m", "create-node", "adapter", pw_args, NULL};
    pid_t sink_pid = ap2_spawn_helper(create, -1);
    usleep(120000);
    int pcm_pipe[2];
    pid_t rec_pid = -1;
    if (pipe2(pcm_pipe, O_CLOEXEC) == 0) {
        char target[96];
        snprintf(target, sizeof target, "--target=%s", sink);
        char *rec[] = {"/usr/bin/pw-record",
                       target,
                       "--properties={ stream.capture.sink = true node.dont-reconnect = true "
                       "node.dont-fallback = true }",
                       "--channels=2",
                       "--rate=44100",
                       "--format=s16",
                       "--raw",
                       "-",
                       NULL};
        rec_pid = ap2_spawn_helper(rec, pcm_pipe[1]);
        close(pcm_pipe[1]);
    } else {
        pcm_pipe[0] = -1;
    }

    struct ap2_packetizer pkt;
    struct ap2_clock_sync clk;
    airplay2_packetizer_init(&pkt, AP2_CODEC_ALAC_UNCOMPRESSED, 2000, 120, 40,
                             (uint32_t)getpid(), shk);
    airplay2_clock_init(&clk, timing, true);
    pkt.stats.connected = true;
    pkt.stats.playing = true;

    struct ap2_ipc_msg ready_msg = {.code = AP2_MSG_READY, .stats = pkt.stats};
    airplay2_clock_info(&clk, &ready_msg.timing);
    ap2_worker_send(report_fd, &ready_msg);

    int64_t next_telemetry = mono_ms() + 1000;
    uint8_t rtp_buf[2048];
    int16_t pcm_in[AP2_SAMPLES_PER_PACKET * 2];
    for (;;) {
        struct pollfd fds[2] = {{report_fd, POLLIN, 0}, {pcm_pipe[0], POLLIN, 0}};
        int n = poll(fds, pcm_pipe[0] >= 0 ? 2 : 1, 50);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 || (fds[0].revents & (POLLERR | POLLHUP))) break;
        if (fds[0].revents & POLLIN) {
            struct ap2_ipc_msg cmd;
            if (recv(report_fd, &cmd, sizeof cmd, MSG_DONTWAIT) == (ssize_t)sizeof cmd) {
                if (cmd.code == AP2_CMD_VOLUME) {
                    pkt.stats.volume_db = cmd.volume_db;
                    rlen = airplay2_format_volume_request(req, sizeof req, uri, cseq++, cmd.volume_db);
                    if (rlen) (void)ap2_rtsp_exchange(rtsp_fd, &ch, req, rlen, resp, sizeof resp, &r);
                } else if (cmd.code == AP2_CMD_NOW_PLAYING) {
                    pkt.stats.playing = cmd.np.playing;
                    rlen = airplay2_format_dmap_request(req, sizeof req, uri, cseq++,
                                                        pkt.rtp_timestamp, &cmd.np);
                    if (rlen) (void)ap2_rtsp_exchange(rtsp_fd, &ch, req, rlen, resp, sizeof resp, &r);
                } else if (cmd.code == AP2_CMD_FLUSH) {
                    airplay2_packetizer_flush(&pkt);
                    char extra[80];
                    snprintf(extra, sizeof extra, "RTP-Info: seq=%u;rtptime=%u\r\n",
                             pkt.seq, pkt.rtp_timestamp);
                    rlen = airplay2_rtsp_format(req, sizeof req, "FLUSH", uri, cseq++,
                                                NULL, NULL, NULL, NULL, 0, extra);
                    if (rlen) (void)ap2_rtsp_exchange(rtsp_fd, &ch, req, rlen, resp, sizeof resp, &r);
                }
            }
        }
        if (pcm_pipe[0] >= 0 && (fds[1].revents & POLLIN)) {
            ssize_t got = read(pcm_pipe[0], pcm_in, sizeof pcm_in);
            if (got > 0) {
                uint32_t frames = (uint32_t)(got / 4);
                airplay2_packetizer_write_pcm(&pkt, pcm_in, frames);
                while (pkt.ring_count >= AP2_SAMPLES_PER_PACKET) {
                    (void)airplay2_packetizer_next_rtp(&pkt, rtp_buf, sizeof rtp_buf);
                }
            }
        }
        if (mono_ms() >= next_telemetry) {
            struct ap2_ipc_msg tel = {.code = AP2_MSG_TELEMETRY, .stats = pkt.stats};
            airplay2_clock_info(&clk, &tel.timing);
            ap2_worker_send(report_fd, &tel);
            next_telemetry = mono_ms() + 1000;
        }
    }

    rlen = airplay2_rtsp_format(req, sizeof req, "TEARDOWN", uri, cseq++, NULL, NULL, NULL, NULL, 0, NULL);
    if (rlen) (void)ap2_rtsp_exchange(rtsp_fd, &ch, req, rlen, resp, sizeof resp, &r);
    airplay2_packetizer_free(&pkt);
    if (pcm_pipe[0] >= 0) close(pcm_pipe[0]);
    if (rec_pid > 0) {
        kill(rec_pid, SIGKILL);
        while (waitpid(rec_pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (sink_pid > 0) {
        kill(sink_pid, SIGKILL);
        while (waitpid(sink_pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    close(rtsp_fd);
    ap2_worker_err(report_fd, "AirPlay 2 session closed.");
}

static void ap2_finish(struct app *a, const char *msg) {
    struct airplay2 *ap = a->airplay2;
    if (!ap || ap->pid <= 0) return;
    ring_unwatch(a->ring, AIRPLAY2_MSG);
    ring_unwatch(a->ring, AIRPLAY2_TIMEOUT);
    ring_unwatch(a->ring, AIRPLAY2_ROUTE);
    if (ap->fd >= 0) close(ap->fd);
    ap->fd = -1;
    if (kill(-ap->pid, SIGKILL) < 0) kill(ap->pid, SIGKILL);
    if (!ring_reap(a->ring, ap->pid)) {
        while (waitpid(ap->pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    ap->pid = 0;
    if (ap->routed) output_override(a, NULL, a->ff ? firefox_pid(a->ff) : 0);
    ap->scanning = ap->pairing_active = ap->awaiting_pin = ap->routed = ap->live = false;
    ap->stats.connected = false;
    ap2_status(a, msg);
}

static bool ap2_spawn(struct app *a, int mode, const struct ap2_device *dev,
                      const struct sockaddr_in *sa, enum ap2_timing_mode timing,
                      const struct ap2_credential *cred) {
    if (a->guest || a->offline || !a->ring)
        return ap2_status(a, "AirPlay 2 requires an online session.");
    if (airplay2_busy(a)) return false;
    struct airplay2 *ap = ap2_ensure(a);
    if (!ap) return ap2_status(a, "Not enough memory for AirPlay 2.");
    if (mode == 2) {
        if (output_overridden(a)) return ap2_status(a, "Stop Cast or Audio Studio before AirPlay 2.");
        unsigned char nonce[12];
        if (getrandom(nonce, sizeof nonce, 0) != (ssize_t)sizeof nonce)
            return ap2_status(a, "Could not create AirPlay 2 output sink.");
        strcpy(ap->sink, "pear-airplay2-");
        hex_encode(nonce, sizeof nonce, ap->sink + 14, sizeof ap->sink - 14);
    } else if (mode == 0) {
        ap->count = 0;
    }
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0)
        return ap2_status(a, "Could not create AirPlay 2 session channel.");
    pid_t owner = getpid();
    pid_t pid = fork();
    if (!pid) {
        sigset_t mask;
        sigemptyset(&mask);
        signal(SIGPIPE, SIG_IGN);
        if (setpgid(0, 0) || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != owner ||
            prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
            sigprocmask(SIG_SETMASK, &mask, NULL) || dup2(pair[1], 3) < 0 ||
            pear_syscall6(SYS_close_range, 4, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(125);
        ring_pin_worker(a->ring);
        if (mode == 0)
            ap2_worker_scan(3);
        else if (mode == 1)
            ap2_worker_pair(3, dev);
        else
            ap2_worker_stream(3, sa, ap->sink, timing, cred, cred != NULL);
        _exit(0);
    }
    close(pair[1]);
    if (pid < 0) {
        close(pair[0]);
        return ap2_status(a, "Could not start AirPlay 2 worker.");
    }
    ap->pid = pid;
    ap->fd = pair[0];
    ap->scanning = (mode == 0);
    ap->pairing_active = (mode == 1);
    ap->awaiting_pin = false;
    unsigned timeout_ms = mode == 0 ? 10000u : mode == 1 ? 95000u : 25000u;
    if (!ring_recv(a->ring, ap->fd, AIRPLAY2_MSG) ||
        !ring_timeout(a->ring, timeout_ms, AIRPLAY2_TIMEOUT, false)) {
        ap2_finish(a, "Could not monitor AirPlay 2 worker.");
        return false;
    }
    ap2_status(a, mode == 0   ? "Scanning for AirPlay 2 speakers…"
                  : mode == 1 ? "Starting AirPlay 2 PIN pairing…"
                              : "Connecting to AirPlay 2 speaker…");
    return true;
}

bool airplay2_scan(struct app *a) {
    ap2_load_creds(a);
    return ap2_spawn(a, 0, NULL, NULL, AP2_TIMING_AUTO, NULL);
}

int airplay2_count(const struct app *a) {
    return a->airplay2 ? a->airplay2->count : 0;
}

const struct ap2_device *airplay2_device(const struct app *a, int index) {
    return a->airplay2 && index >= 0 && index < a->airplay2->count ? &a->airplay2->devices[index]
                                                                    : NULL;
}

bool airplay2_pair_begin(struct app *a, int device_index) {
    const struct ap2_device *dev = airplay2_device(a, device_index);
    if (!dev) return false;
    COPY(a->airplay2->address, dev->address);
    return ap2_spawn(a, 1, dev, NULL, AP2_TIMING_AUTO, NULL);
}

bool airplay2_pair_finish(struct app *a, const char *pin) {
    struct airplay2 *ap = a->airplay2;
    if (!ap || !ap->pairing_active || !ap->awaiting_pin || ap->fd < 0 || !pin || !*pin)
        return false;
    struct ap2_ipc_msg cmd = {.code = AP2_CMD_PIN};
    COPY(cmd.text, pin);
    if (send(ap->fd, &cmd, sizeof cmd, MSG_NOSIGNAL | MSG_DONTWAIT) != (ssize_t)sizeof cmd)
        return false;
    ap->awaiting_pin = false;
    ap2_status(a, "Verifying AirPlay 2 PIN…");
    return true;
}

void airplay2_pair_abort(struct app *a) {
    if (a->airplay2 && a->airplay2->pairing_active) ap2_finish(a, "AirPlay 2 pairing cancelled.");
}

bool airplay2_pairing(const struct app *a) {
    return a->airplay2 && a->airplay2->pairing_active;
}

bool airplay2_connect_address(struct app *a, const char *address, enum ap2_timing_mode timing) {
    struct sockaddr_in sa;
    if (!airplay2_endpoint(address, &sa))
        return ap2_status(a, "Enter a private IPv4 address (optional :7000).");
    struct airplay2 *ap = ap2_ensure(a);
    if (!ap) return false;
    COPY(ap->address, address);
    ap->timing_pref = timing;
    const struct ap2_credential *cred = ap2_find_cred(a, NULL, address);
    return ap2_spawn(a, 2, NULL, &sa, timing, cred);
}

bool airplay2_connect(struct app *a, int device_index, enum ap2_timing_mode timing) {
    const struct ap2_device *dev = airplay2_device(a, device_index);
    if (!dev) return false;
    struct sockaddr_in sa;
    if (!airplay2_endpoint(dev->address, &sa)) return false;
    struct airplay2 *ap = ap2_ensure(a);
    COPY(ap->address, dev->address);
    ap->timing_pref = timing;
    const struct ap2_credential *cred = ap2_find_cred(a, dev->device_id, dev->address);
    return ap2_spawn(a, 2, dev, &sa, timing, cred);
}

void airplay2_disconnect(struct app *a) {
    ap2_finish(a, "AirPlay 2 disconnected.");
}

bool airplay2_busy(const struct app *a) {
    return a->airplay2 && a->airplay2->pid > 0;
}

bool airplay2_live(const struct app *a) {
    return a->airplay2 && a->airplay2->live;
}

const char *airplay2_status(const struct app *a) {
    return a->airplay2 ? a->airplay2->message : "";
}

enum ap2_timing_mode airplay2_timing_pref(const struct app *a) {
    return a->airplay2 ? a->airplay2->timing_pref : AP2_TIMING_AUTO;
}

void airplay2_set_timing_pref(struct app *a, enum ap2_timing_mode mode) {
    struct airplay2 *ap = ap2_ensure(a);
    if (ap) ap->timing_pref = mode;
}

bool airplay2_set_volume_db(struct app *a, float volume_db) {
    struct airplay2 *ap = a->airplay2;
    if (!ap || !ap->live || ap->fd < 0) return false;
    struct ap2_ipc_msg cmd = {.code = AP2_CMD_VOLUME, .volume_db = volume_db};
    return send(ap->fd, &cmd, sizeof cmd, MSG_NOSIGNAL | MSG_DONTWAIT) == (ssize_t)sizeof cmd;
}

bool airplay2_flush_pcm(struct app *a) {
    struct airplay2 *ap = a->airplay2;
    if (!ap || !ap->live || ap->fd < 0) return false;
    struct ap2_ipc_msg cmd = {.code = AP2_CMD_FLUSH};
    return send(ap->fd, &cmd, sizeof cmd, MSG_NOSIGNAL | MSG_DONTWAIT) == (ssize_t)sizeof cmd;
}

void airplay2_update_playback(struct app *a) {
    struct airplay2 *ap = a->airplay2;
    if (!ap || !ap->live || ap->fd < 0) return;
    if (a->have_song && a->current.name[0]) {
        bool track_changed = strcmp(ap->last_track_id, a->current.id) != 0 ||
                             strcmp(ap->last_track_name, a->current.name) != 0;
        if (track_changed || ap->last_playing != a->playing) {
            COPY(ap->last_track_id, a->current.id);
            COPY(ap->last_track_name, a->current.name);
            ap->last_playing = a->playing;
            struct ap2_ipc_msg cmd = {.code = AP2_CMD_NOW_PLAYING};
            COPY(cmd.np.title, a->current.name);
            COPY(cmd.np.artist, a->current.artist);
            COPY(cmd.np.album, a->current.album);
            cmd.np.duration_secs = a->duration;
            cmd.np.elapsed_secs = a->position;
            cmd.np.playing = a->playing;
            cmd.np.new_track = track_changed;
            (void)send(ap->fd, &cmd, sizeof cmd, MSG_NOSIGNAL | MSG_DONTWAIT);
        }
    }
    if (fabs(a->volume - ap->last_volume) > 0.01) {
        ap->last_volume = a->volume;
        (void)airplay2_set_volume_db(a, airplay2_volume_linear_to_db(a->volume));
    }
}

bool airplay2_get_stats(const struct app *a, struct ap2_stats *out) {
    if (!a->airplay2 || !out) return false;
    *out = a->airplay2->stats;
    return true;
}

bool airplay2_get_timing(const struct app *a, struct ap2_timing_info *out) {
    if (!a->airplay2 || !out) return false;
    *out = a->airplay2->timing;
    return true;
}

void airplay2_status_summary(const struct app *a, char *buf, size_t cap) {
    if (!buf || !cap) return;
    if (!a->airplay2 || !a->airplay2->live) {
        snprintf(buf, cap, "%s",
                 a->airplay2 && a->airplay2->count ? "Idle (speakers found)" : "Idle");
        return;
    }
    const struct ap2_stats *st = &a->airplay2->stats;
    const struct ap2_timing_info *ti = &a->airplay2->timing;
    snprintf(buf, cap, "Live (%s) · %s %s · %.1f dB · underruns %llu",
             a->airplay2->address,
             airplay2_timing_name(ti->active_mode),
             ti->locked ? "locked" : "unlocked",
             (double)st->volume_db,
             (unsigned long long)st->underruns);
}

static bool ap2_route(struct app *a) {
    struct airplay2 *ap = a->airplay2;
    int state = output_override_state(a);
    if (state > 0) {
        char text[128];
        snprintf(text, sizeof text, "AirPlay 2 connected to %s", ap->address);
        ring_unwatch(a->ring, AIRPLAY2_TIMEOUT);
        ap->live = true;
        ap->last_volume = -1.0;
        ap2_status(a, text);
    } else if (state < 0 || !ring_timeout(a->ring, 80, AIRPLAY2_ROUTE, false)) {
        ap2_finish(a, "Could not route audio to AirPlay 2 sink.");
    } else {
        return false;
    }
    return true;
}

bool airplay2_event(struct app *a, uint64_t tag, int result, bool more) {
    if (!airplay2_busy(a)) return false;
    struct airplay2 *ap = a->airplay2;
    if (tag == AIRPLAY2_TIMEOUT) {
        ap2_finish(a, "AirPlay 2 operation timed out.");
        return true;
    }
    if (tag == AIRPLAY2_ROUTE) return ap2_route(a);
    if (tag != AIRPLAY2_MSG) return false;
    struct ap2_ipc_msg msg;
    if (result != (int)sizeof msg || !ring_data(a->ring)) {
        ap2_finish(a, "AirPlay 2 disconnected.");
        return true;
    }
    memcpy(&msg, ring_data(a->ring), sizeof msg);
    if (msg.code == AP2_MSG_SCAN_DONE && ap->scanning) {
        ap2_finish(a, ap->count ? "Select an AirPlay 2 speaker to pair or connect."
                                : "No AirPlay 2 speakers found.");
        return true;
    }
    if (msg.code == AP2_MSG_PAIR_DONE && ap->pairing_active) {
        ap2_store_cred(a, &msg.cred);
        for (int i = 0; i < ap->count; ++i) {
            if (!strcmp(ap->devices[i].device_id, msg.cred.device_id) ||
                !strcmp(ap->devices[i].address, msg.cred.address))
                ap->devices[i].paired = true;
        }
        ap2_finish(a, "AirPlay 2 speaker paired and credentials saved.");
        return true;
    }
    if (msg.code == AP2_MSG_ERROR) {
        ap2_finish(a, msg.text[0] ? msg.text : "AirPlay 2 error.");
        return true;
    }
    if (!more && !ring_recv(a->ring, ap->fd, AIRPLAY2_MSG)) {
        ap2_finish(a, "Lost AirPlay 2 worker.");
        return true;
    }
    if (msg.code == AP2_MSG_FOUND_DEVICE && ap->scanning && ap->count < AP2_MAX_DEVICES) {
        for (int i = 0; i < ap->count; ++i) {
            if (!strcmp(msg.device.address, ap->devices[i].address)) return false;
        }
        msg.device.paired = ap2_find_cred(a, msg.device.device_id, msg.device.address) != NULL;
        ap->devices[ap->count++] = msg.device;
        return true;
    }
    if (msg.code == AP2_MSG_PAIR_PIN_READY && ap->pairing_active) {
        ap->awaiting_pin = true;
        ap2_status(a, msg.text);
        return true;
    }
    if (msg.code == AP2_MSG_READY && !ap->scanning && !ap->routed) {
        ap->stats = msg.stats;
        ap->timing = msg.timing;
        if (!output_override(a, ap->sink, a->ff ? firefox_pid(a->ff) : 0)) {
            ap2_finish(a, "Could not route Pear audio to AirPlay 2.");
            return true;
        }
        ap->routed = true;
        return ap2_route(a);
    }
    if (msg.code == AP2_MSG_TELEMETRY && ap->live) {
        ap->stats = msg.stats;
        ap->timing = msg.timing;
        return false;
    }
    return false;
}

void airplay2_close(struct app *a) {
    ap2_finish(a, "AirPlay 2 stopped.");
    a->airplay2 = NULL;
}
