// SPDX-License-Identifier: GPL-3.0-only
#include "http.h"
#include "remote.h"
#include "remote_tls.h"
#include "room.h"
#include "rpc_stubs.h"
#include <arpa/inet.h>
#include <assert.h>
#include <openssl/x509v3.h>
#include <stdio.h>
#include <string.h>

static const char ip[] = "192.168.2.5";
static struct remote rm;
static struct app a;
static struct controls controls;
static struct remote_response response;
static char buf[16384];

static int request(const char *method, const char *path, const char *body, const char *key) {
    struct http_request r = {.body = body, .body_len = strlen(body)};
    COPY(r.host, "192.168.2.5:10768");
    COPY(r.origin, rm.origin);
    COPY(r.method, method);
    COPY(r.path, path);
    COPY(r.key, key);
    COPY(r.auth, "Bearer desktop-only");
    remote_handle(&a, &rm, &r, 1, 1000, buf, sizeof buf, &response);
    assert(strstr(response.headers, "frame-ancestors 'none'") && !strstr(response.headers, "Allow-Origin"));
    assert(strlen(response.body) == response.len);
    return response.status;
}

// Exercise both sides of the TLS handshake entirely in memory.
static void transfer(SSL *src, SSL *dst) {
    char buffer[2048];
    int n;
    while ((n = BIO_read(SSL_get_wbio(src), buffer, sizeof buffer)) > 0)
        assert(BIO_write(SSL_get_rbio(dst), buffer, n) == n);
}

static void tls(void) {
    char fingerprint[65], check[65];
    SSL_CTX *host = remote_tls_context(ip, fingerprint);
    SSL_CTX *client = SSL_CTX_new(TLS_client_method());
    assert(host && client && strlen(fingerprint) == 64);
    SSL *server = remote_tls_client(host), *phone = SSL_new(client);
    assert(server && phone);
    SSL_set_bio(phone, BIO_new(BIO_s_mem()), BIO_new(BIO_s_mem()));
    SSL_set_connect_state(phone);
    assert(X509_STORE_add_cert(SSL_CTX_get_cert_store(client), SSL_CTX_get0_certificate(host)));
    assert(X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(phone), ip));
    SSL_set_verify(phone, SSL_VERIFY_PEER, NULL);
    for (int i = 0; i < 12 && (!SSL_is_init_finished(server) || !SSL_is_init_finished(phone)); i++) {
        int n = SSL_do_handshake(phone);
        assert(n == 1 || SSL_get_error(phone, n) == SSL_ERROR_WANT_READ);
        transfer(phone, server);
        n = SSL_do_handshake(server);
        assert(n == 1 || SSL_get_error(server, n) == SSL_ERROR_WANT_READ);
        transfer(server, phone);
    }
    assert(SSL_is_init_finished(server) && SSL_is_init_finished(phone));
    X509 *cert = SSL_get1_peer_certificate(phone);
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned n;
    assert(cert && SSL_get_verify_result(phone) == X509_V_OK && X509_digest(cert, EVP_sha256(), digest, &n));
    assert(n == 32);
    for (unsigned i = 0; i < n; i++) snprintf(check + i * 2, 3, "%02X", digest[i]);
    assert(!strcmp(check, fingerprint));
    assert(SSL_write(phone, "request", 7) == 7);
    transfer(phone, server);
    assert(SSL_read(server, buf, sizeof buf) == 7 && !memcmp(buf, "request", 7));
    assert(SSL_write(server, "response", 8) == 8);
    transfer(server, phone);
    assert(SSL_read(phone, buf, sizeof buf) == 8 && !memcmp(buf, "response", 8));
    X509_free(cert);
    SSL_free(server);
    SSL_free(phone);
    SSL_CTX_free(host);
    SSL_CTX_free(client);
}

int main(void) {
    tls();
    uint32_t mask = htonl(0xffffff00), bound = inet_addr(ip);
    assert(room_lan_peer(bound, mask, inet_addr("192.168.2.9")));
    assert(!room_lan_peer(bound, mask, inet_addr("192.168.3.9")));
    assert(!room_lan_peer(bound, mask, inet_addr("127.0.0.1")));
    assert(!room_lan_peer(bound, mask, inet_addr("198.51.100.5")));

    remote_reset(&rm, ip, REMOTE_PORT);
    assert(!rm.control && !rm.listening && !rm.code[0]);
    assert(request("GET", "/", "", "") == 404);
    COPY(a.current.id, "12345");
    a.remote = true;
    a.position = 28.9;
    COPY(a.current.name, "Example track");
    COPY(a.current.artist, "Example artist");
    COPY(a.current.art, "https://example.org/private");
    a.have_song = true;
    a.duration = 100;
    a.controls = &controls;
    rm.listening = true;
    assert(request("GET", "/now.json", "", "") == 200);
    assert(!strstr(buf, "resume") && !strstr(buf, "12345"));
    assert(strstr(buf, "Example track") && !strstr(buf, "volume") && !strstr(buf, "private"));
    assert(request("POST", "/toggle", "{}", "") == 404 && !a.playing);
    assert(request("POST", "/pair", "{}", "") == 404);
    assert(request("GET", "/now", "", "") == 200 && !strstr(response.body, "/remote.js"));

    rm.listening = false;
    rm.control = true;
    assert(remote_new_code(&rm, 0) && strlen(rm.code) == 6);
    assert(request("GET", "/", "", "") == 200 && !strstr(response.body, rm.code));
    assert(request("GET", "/now.json", "", "") == 404);
    assert(request("GET", "/state", "", "") == 401);
    assert(request("POST", "/toggle", "{}", "") == 401 && !a.playing);
    assert(request("GET", "/toggle", "", "") == 405);
    assert(request("POST", "/api/v2/mcp", "{}", "") == 404);
    struct http_request req = {.method = "GET", .path = "/", .host = "other.local"};
    remote_handle(&a, &rm, &req, 1, 1000, buf, sizeof buf, &response);
    assert(response.status == 403);
    COPY(req.host, "192.168.2.5:10768");
    COPY(req.origin, "http://192.168.2.5:10768");
    remote_handle(&a, &rm, &req, 1, 1000, buf, sizeof buf, &response);
    assert(response.status == 403);

    char body[48], key[65], spare[65];
    snprintf(body, sizeof body, "{\"code\":\"%s\"}", rm.code);
    assert(request("POST", "/pair", body, "") == 403);
    controls.sheet = REMOTE_PANEL;
    assert(request("POST", "/pair", body, "") == 200);
    json_t *obj = json_loads(buf, 0, NULL);
    COPY(key, json_string_value(json_object_get(obj, "key")));
    json_decref(obj);
    assert(strlen(key) == 64 && remote_phone_count(&rm) == 1);
    assert(request("POST", "/pair", body, "") == 403);
    assert(!remote_key_ok(&rm, key, 2, 1000));
    assert(request("GET", "/state", "", key) == 200 && !strstr(buf, key));
    assert(strstr(buf, "pear://resume/12345?at=28"));
    a.current.path = "/private/song";
    assert(request("GET", "/state", "", key) == 200 && !strstr(buf, "resume") && !strstr(buf, "private"));
    a.current.path = NULL;
    COPY(a.current.id, "ra.123");
    assert(request("GET", "/state", "", key) == 200 && !strstr(buf, "resume"));
    COPY(a.current.id, "12345");
    assert(request("POST", "/toggle", "{}", key) == 200 && a.playing);
    assert(request("GET", "/state", "", key) == 200 && !strstr(buf, "resume"));
    assert(request("POST", "/volume", "{\"volume\":2}", key) == 400);
    assert(request("POST", "/volume", "{\"volume\":0.7}", key) == 200 && a.volume == 0.7);
    assert(request("POST", "/seek", "{\"position\":30}", key) == 200 && a.position == 30);
    assert(!remote_key_ok(&rm, key, 1, REMOTE_IDLE_MS + 1000) && !remote_phone_count(&rm));
    assert(!rm.code[0] && remote_pair(&rm, "", 1, REMOTE_IDLE_MS + 1000, key) == 404);

    remote_reset(&rm, ip, REMOTE_PORT);
    rm.control = true;
    assert(remote_new_code(&rm, 0));
    char old[8];
    COPY(old, rm.code);
    for (int i = 0; i < REMOTE_CODE_TRIES; ++i) {
        int64_t now = (i / REMOTE_TRIES) * 60000;
        assert(remote_pair(&rm, "invalid", i, now, spare) == 403 && !spare[0]);
        if ((i + 1) % REMOTE_TRIES == 0)
            assert(remote_pair(&rm, rm.code, 1, now, spare) == 429);
    }
    assert(strcmp(old, rm.code));
    for (int i = 0; i < REMOTE_PHONES; i++) assert(remote_pair(&rm, rm.code, i, 240000, key) == 200);
    assert(remote_pair(&rm, rm.code, 1, 240000, spare) == 409);
    remote_forget(&rm);
    assert(!remote_phone_count(&rm) && !remote_key_ok(&rm, key, REMOTE_PHONES - 1, 240000));
    remote_art_url("https://is1-ssl.mzstatic.com/image/{w}x{h}bb.jpg", buf, sizeof buf);
    assert(strstr(buf, "600x600bb.jpg"));
    remote_art_url("https://is1.mzstatic.com.bad.example/image.jpg", buf, sizeof buf);
    assert(!*buf);
    puts("remote: ok");
}
