// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_REMOTE_TLS_H
#define PEAR_REMOTE_TLS_H
#include <openssl/ssl.h>

// One ephemeral certificate per sharing session. No key material on disk.
SSL_CTX *remote_tls_context(const char *ip, char fingerprint[65]);
SSL *remote_tls_client(SSL_CTX *context);
#endif
