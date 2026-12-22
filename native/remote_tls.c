// SPDX-License-Identifier: GPL-3.0-only
#include "remote_tls.h"
#include <openssl/rand.h>
#include <openssl/x509v3.h>
#include <stdio.h>

SSL_CTX *remote_tls_context(const char *ip, char fingerprint[65]) {
    fingerprint[0] = 0;
    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
    EVP_PKEY *key = EVP_EC_gen("prime256v1");
    X509 *cert = X509_new();
    X509_NAME *name = X509_NAME_new();
    char alt[32];
    snprintf(alt, sizeof alt, "IP:%s", ip);
    X509_EXTENSION *san = X509V3_EXT_conf_nid(NULL, NULL, NID_subject_alt_name, alt);
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    uint64_t serial;
    if (!ctx || !key || !cert || !name || !san ||
        !SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION) ||
        RAND_bytes((unsigned char *)&serial, sizeof serial) != 1 ||
        !X509_set_version(cert, 2) ||
        !ASN1_INTEGER_set_uint64(X509_get_serialNumber(cert), serial | 1) ||
        !X509_gmtime_adj(X509_getm_notBefore(cert), -300) ||
        !X509_gmtime_adj(X509_getm_notAfter(cert), 30 * 86400) ||
        !X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                    (const unsigned char *)"Pear Music", -1, -1, 0) ||
        !X509_set_subject_name(cert, name) || !X509_set_issuer_name(cert, name) ||
        !X509_add_ext(cert, san, -1) || !X509_set_pubkey(cert, key) ||
        !X509_sign(cert, key, EVP_sha256()) ||
        !X509_digest(cert, EVP_sha256(), digest, &length) || length != 32 ||
        !SSL_CTX_use_certificate(ctx, cert) || !SSL_CTX_use_PrivateKey(ctx, key) ||
        !SSL_CTX_check_private_key(ctx)) {
        SSL_CTX_free(ctx);
        ctx = NULL;
    } else {
        SSL_CTX_set_options(ctx, SSL_OP_NO_RENEGOTIATION);
        for (unsigned i = 0; i < length; i++)
            snprintf(fingerprint + 2 * i, 3, "%02X", digest[i]);
    }
    X509_EXTENSION_free(san);
    X509_NAME_free(name);
    X509_free(cert);
    EVP_PKEY_free(key);
    return ctx;
}

// io_uring owns the socket. Only ciphertext crosses the two memory BIOs.
SSL *remote_tls_client(SSL_CTX *context) {
    SSL *ssl = SSL_new(context);
    BIO *input = BIO_new(BIO_s_mem()), *output = BIO_new(BIO_s_mem());
    if (!ssl || !input || !output) {
        SSL_free(ssl);
        BIO_free(input);
        BIO_free(output);
        return NULL;
    }
    SSL_set_bio(ssl, input, output);
    SSL_set_accept_state(ssl);
    return ssl;
}
