// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "controls.h"
#include "cover_cache.h"
#include "lyrics.h"
#include "room.h"
#include "deeplink.h"
#include "apple_api.h"
#include <curl/curl.h>
#include <string.h>
#include <poll.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/tcp.h>

// libcurl handles TLS and HTTP. Only the ring decides when to wake the UI.
// Two reserved catalog tasks and a dedicated panorama surround the
// thumbnail pool. HTTP/2 can fill three five-column shelves on one socket.
// A screen full of thumbnail requests must not block opening a catalog page.
enum { COVER_END = 2 + COVER_STREAMS, MAX_JOBS = COVER_END + 2 + 1 };
struct task {
    CURL *easy;
    size_t used, capacity;
    unsigned char *data;
    unsigned version;
    int request;
    bool apple;
    bool held; // finished artwork the decode thread still reads
    char market[3];
};
struct watched {
    int fd, mask;
    bool armed;
};
struct network {
    struct app *a;
    CURLM *m;
    struct task tasks[MAX_JOBS], library;
    struct watched watch[NET_END - NET_START];
    bool timer, immediate, closing, http3, oneshot, stats;
};
// Apply Linux kernel low-latency TCP tuning per socket (best-effort; never fails connect):
// TCP_NODELAY, TCP_QUICKACK, BBR congestion control, TCP_USER_TIMEOUT, IPTOS_LOWDELAY, SO_PRIORITY.
static int tune_socket(void *clientp, curl_socket_t fd, curlsocktype purpose) {
    (void)clientp;
    if (purpose != CURLSOCKTYPE_IPCXN || fd < 0) return CURL_SOCKOPT_OK;
    int type = 0;
    socklen_t len = sizeof type;
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) || type != SOCK_STREAM)
        return CURL_SOCKOPT_OK;
    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef TCP_QUICKACK
    (void)setsockopt(fd, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof one);
#endif
#ifdef TCP_CONGESTION
    (void)setsockopt(fd, IPPROTO_TCP, TCP_CONGESTION, "bbr", 3);
#endif
#ifdef TCP_USER_TIMEOUT
    unsigned int user_to = 15000;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &user_to, sizeof user_to);
#endif
#ifdef IPTOS_LOWDELAY
    int tos = IPTOS_LOWDELAY;
    int domain = 0;
    len = sizeof domain;
    if (!getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &domain, &len)) {
        if (domain == AF_INET6)
            (void)setsockopt(fd, IPPROTO_IPV6, IPV6_TCLASS, &tos, sizeof tos);
        else if (domain == AF_INET)
            (void)setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof tos);
    }
#endif
#ifdef SO_PRIORITY
    // TOS can update the queue priority, so apply this last.
    int prio = 6;
    (void)setsockopt(fd, SOL_SOCKET, SO_PRIORITY, &prio, sizeof prio);
#endif
    return CURL_SOCKOPT_OK;
}
static int sock(CURL *easy, curl_socket_t fd, int what, void *data, void *socket_data) {
    (void)easy;
    (void)socket_data;
    struct network *n = data;
    int chosen = -1;
    for (unsigned i = 0; i < LEN(n->watch); i++) {
        if (n->watch[i].fd == fd) {
            chosen = (int)i;
            break;
        }
        if (n->watch[i].fd < 0) chosen = (int)i;
    }
    if (chosen < 0) return -1;
    struct watched *w = n->watch + chosen;
    int mask = (what & CURL_POLL_IN ? POLLIN : 0) | (what & CURL_POLL_OUT ? POLLOUT : 0);
    if (w->armed && !n->closing && what != CURL_POLL_REMOVE && mask == w->mask) return 0;
    if (w->armed) ring_unwatch(n->a->ring, NET_START + chosen);
    *w = (struct watched){.fd = -1};
    if (what == CURL_POLL_REMOVE || what == CURL_POLL_NONE || n->closing) return 0;
    w->fd = fd;
    w->mask = mask;
    // Persistent readiness for reads. Keep writable sockets one-shot to
    // avoid a stream of notifications while the send queue has space.
    w->armed = ring_watch(n->a->ring, fd, mask, NET_START + chosen, mask == POLLIN && !n->oneshot);
    return w->armed ? 0 : -1;
}
static int timer(CURLM *m, long ms, void *data) {
    (void)m;
    struct network *n = data;
    if (ms == 0 && n->timer && n->immediate && !n->closing) return 0;
    if (n->timer) ring_unwatch(n->a->ring, NET_TIMER);
    n->timer = false;
    if (ms < 0 || n->closing) return 0;
    // A zero timeout means run at the next opportunity, outside curl's
    // callback. Coalesce a burst of easy handles into one ring completion.
    n->immediate = !ms;
    n->timer = n->immediate ? ring_defer(n->a->ring, NET_TIMER)
                            : ring_timeout(n->a->ring, ms > 60000 ? 60000 : (unsigned)ms,
                                           NET_TIMER, false);
    return n->timer ? 0 : -1;
}
bool start_net(struct app *a) {
    struct network *n = a->net = take(&a->storage, sizeof(*n));
    if (!n || !(n->m = curl_multi_init())) return false;
    n->a = a;
    n->stats = getenv("PEAR_NET_STATS") != NULL;
    for (unsigned i = 0; i < LEN(n->watch); i++)
        n->watch[i].fd = -1;
    curl_multi_setopt(n->m, CURLMOPT_SOCKETFUNCTION, sock);
    curl_multi_setopt(n->m, CURLMOPT_SOCKETDATA, n);
    curl_multi_setopt(n->m, CURLMOPT_TIMERFUNCTION, timer);
    curl_multi_setopt(n->m, CURLMOPT_TIMERDATA, n);
    // Artwork jobs must never leave a query, chart or library page
    // waiting for a free connection. HTTP/2-capable CDNs share streams.
    curl_multi_setopt(n->m, CURLMOPT_MAX_TOTAL_CONNECTIONS, (long)MAX_JOBS + 2);
    curl_multi_setopt(n->m, CURLMOPT_MAXCONNECTS, (long)MAX_JOBS + 2);
    curl_multi_setopt(n->m, CURLMOPT_PIPELINING, CURLPIPE_MULTIPLEX);
    curl_multi_setopt(n->m, CURLMOPT_MAX_HOST_CONNECTIONS, 6L);
    const curl_version_info_data *vi = curl_version_info(CURLVERSION_NOW);
#ifdef CURL_VERSION_HTTP3
    // HTTPS origins without QUIC incur a fallback delay. Keep HTTP/2
    // multiplexing as the default and allow racing QUIC on capable builds.
    n->http3 = vi && (vi->features & CURL_VERSION_HTTP3) && getenv("PEAR_HTTP3");
#else
    (void)vi;
#endif
    for (unsigned i = 0; i < MAX_JOBS; i++) {
        struct task *t = n->tasks + i;
        // The panorama has one reserved slot. Full 1200 px covers can
        // exceed the thumbnail limit and should not block any catalog job.
        t->capacity = i < 2 || i >= COVER_END ? 2 * MIB : MIB / 2;
        if (!(t->data = take(&a->storage, t->capacity))) return false;
    }
    return true;
}
static size_t collect(char *src, size_t sz, size_t count, void *data) {
    struct task *t = data;
    if (!sz || count > (t->capacity - t->used) / sz) return 0;
    memcpy(t->data + t->used, src, sz * count);
    t->used += sz * count;
    return sz * count;
}
static void release(struct network *n, struct task *t) {
    curl_multi_remove_handle(n->m, t->easy);
    curl_easy_cleanup(t->easy);
    t->easy = NULL;
}
static bool begin(struct app *a, const char *url, int request, unsigned version,
                  struct curl_slist *headers, unsigned char *library) {
    struct network *n = a->net;
    if (!n || a->offline) return false;
    unsigned i = request >= 0 ? 2 : (unsigned)(request == -1 ? 0 : 1);
    if (i >= MAX_JOBS) return false;
    if (request == ART) {
        i = MAX_JOBS - 1;
        if (n->tasks[i].easy || n->tasks[i].held) return false;
    } else if (request >= 0) {
        unsigned limit = request < ART ? COVER_END : MAX_JOBS - 1;
        // Prefer the two auxiliary buffers for lyrics and lookups so they
        // don't take thumbnail streams while their own buffers sit idle.
        if (request > ART)
            for (unsigned j = COVER_END; j < limit; ++j)
                if (!n->tasks[j].easy && !n->tasks[j].held) { i = j; break; }
        while (i < limit && (n->tasks[i].easy || n->tasks[i].held))
            i++;
        if (i == limit) return false;
    }
    struct task *t = request == APPLE_LIBRARY ? &n->library : n->tasks + i;
    if (t == &n->library) {
        if (t->easy || !library || !headers) return false;
        t->data = library;
        t->capacity = APPLE_MAX;
    }
    if (t->easy) {
        // Repeated clicks on the same public query must not restart DNS/TLS.
        char *active = NULL;
        if (!headers && !t->apple && t->request == request && request < 0 &&
            !curl_easy_getinfo(t->easy, CURLINFO_EFFECTIVE_URL, &active) && active &&
            !strcmp(active, url)) {
            t->version = version;
            return true;
        }
        release(n, t);
    }
    CURL *e = t->easy = curl_easy_init();
    if (!e) return false;
    t->used = 0;
    t->request = request;
    t->apple = headers != NULL;
    COPY(t->market, a->market);
    t->version = version;
    if (curl_easy_setopt(e, CURLOPT_URL, url) || curl_easy_setopt(e, CURLOPT_PROTOCOLS_STR, "https") ||
        (headers && (curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, 0L) ||
                     curl_easy_setopt(e, CURLOPT_HEADEROPT, CURLHEADER_SEPARATE) ||
                     curl_easy_setopt(e, CURLOPT_HTTPHEADER, headers)))) {
        curl_easy_cleanup(e);
        t->easy = NULL;
        return false;
    }
    curl_easy_setopt(e, CURLOPT_USERAGENT, "PearMusic/1.0 (Linux)");
    if (a->controls && a->controls->view.proxy_url[0] &&
        !strstr(url, "://127.0.0.1") && !strstr(url, "://localhost"))
        curl_easy_setopt(e, CURLOPT_PROXY, a->controls->view.proxy_url);
    else
        curl_easy_setopt(e, CURLOPT_PROXY, "");
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_SOCKOPTFUNCTION, tune_socket);
    curl_easy_setopt(e, CURLOPT_TCP_NODELAY, 1L);
    curl_easy_setopt(e, CURLOPT_TCP_KEEPALIVE, 1L);
    // These CURLOPT values are enum constants, not preprocessor macros.
    curl_easy_setopt(e, CURLOPT_TCP_KEEPIDLE, 30L);
    curl_easy_setopt(e, CURLOPT_TCP_KEEPINTVL, 10L);
#if LIBCURL_VERSION_NUM >= 0x080900
    curl_easy_setopt(e, CURLOPT_TCP_KEEPCNT, 3L);
#endif
    curl_easy_setopt(e, CURLOPT_HAPPY_EYEBALLS_TIMEOUT_MS, 100L);
    if (!n->http3 && !(a->controls && *a->controls->view.proxy_url))
        curl_easy_setopt(e, CURLOPT_TCP_FASTOPEN, 1L);
    curl_easy_setopt(e, CURLOPT_HTTP_VERSION,
                     n->http3 ? (long)CURL_HTTP_VERSION_3 : (long)CURL_HTTP_VERSION_2TLS);
    curl_easy_setopt(e, CURLOPT_DNS_CACHE_TIMEOUT, 300L);
    curl_easy_setopt(e, CURLOPT_MAXAGE_CONN, 180L);
    if (request >= 0) curl_easy_setopt(e, CURLOPT_PIPEWAIT, 1L);
    curl_easy_setopt(e, CURLOPT_TIMEOUT_MS, 15000L);
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT_MS, 7000L);
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, t);
    curl_easy_setopt(e, CURLOPT_PRIVATE, t);
    curl_easy_setopt(e, CURLOPT_ACCEPT_ENCODING, "");
    if (curl_multi_add_handle(n->m, e) != CURLM_OK) {
        release(n, t);
        return false;
    }
    return true;
}
bool fetch(struct app *a, const char *url, int request, unsigned version) {
    return begin(a, url, request, version, NULL, NULL);
}
bool net_apple_get(struct app *a, const char *url, int request, unsigned version,
                   struct curl_slist *headers, unsigned char *library) {
    if (a->guest || a->offline || !headers || !apple_api_safe_get(url, request, headers->next != NULL))
        return false;
    return begin(a, url, request, version, headers, library);
}
void net_apple_cancel(struct app *a) {
    struct network *n = a->net;
    if (!n || !n->m) return;
    // Cancel only requests borrowing credentials. Public jobs, even those
    // started by automatic fallback, must survive disconnecting the API.
    if (n->tasks[0].easy && n->tasks[0].apple) {
        release(n, &n->tasks[0]);
        a->load_chart = false;
    }
    if (n->tasks[1].easy && n->tasks[1].apple) {
        release(n, &n->tasks[1]);
        a->load_search = false;
    }
    if (n->library.easy) {
        release(n, &n->library);
        a->getting_library = false;
    }
    n->library = (struct task){0};
}
void net_event(struct app *a, uint64_t tag, int res, bool more) {
    struct network *n = a->net;
    int mask = 0, fd = CURL_SOCKET_TIMEOUT, running;
    struct watched *w = NULL;
    if (tag == NET_TIMER)
        n->timer = false;
    else {
        w = n->watch + (tag - NET_START);
        if (!w->armed) return;
        fd = w->fd;
        w->armed = more;
        if (res == -EINVAL && w->mask == POLLIN && !n->oneshot) {
            n->oneshot = true;
            w->armed = ring_watch(a->ring, fd, POLLIN, tag, false);
            if (w->armed) return;
        }
        if (res < 0 || res & (POLLERR | POLLHUP | POLLNVAL)) mask |= CURL_CSELECT_ERR;
        if (res & POLLIN) mask |= CURL_CSELECT_IN;
        if (res & POLLOUT) mask |= CURL_CSELECT_OUT;
    }
    CURLMcode rc = curl_multi_socket_action(n->m, fd, mask, &running);
    if (rc != CURLM_OK && rc != CURLM_BAD_SOCKET) {
        COPY(a->status, "Network error");
        a->dirty = true;
    }
    if (w && w->fd == fd && !w->armed) {
        // curl omits the callback when interest has not changed.
        w->armed = ring_watch(a->ring, fd, w->mask, tag, w->mask == POLLIN && !n->oneshot);
    }
    int queue;
    CURLMsg *msg;
    while ((msg = curl_multi_info_read(n->m, &queue))) {
        if (msg->msg != CURLMSG_DONE) continue;
        struct task *t = NULL;
        long code = 0;
        curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &t);
        curl_easy_getinfo(msg->easy_handle, CURLINFO_RESPONSE_CODE, &code);
        bool ok = msg->data.result == CURLE_OK && code == 200;
        unsigned cooldown = 0;
        if (!ok && t->request >= 0 && t->request < ART) {
            curl_off_t after = 0;
            curl_easy_getinfo(t->easy, CURLINFO_RETRY_AFTER, &after);
            cooldown = cover_cooldown(code, after);
        }
        if (n->stats) {
            curl_off_t dns = 0, connected = 0, tls = 0, first = 0, total = 0;
            long opened = 0, http = 0;
            curl_easy_getinfo(t->easy, CURLINFO_NAMELOOKUP_TIME_T, &dns);
            curl_easy_getinfo(t->easy, CURLINFO_CONNECT_TIME_T, &connected);
            curl_easy_getinfo(t->easy, CURLINFO_APPCONNECT_TIME_T, &tls);
            curl_easy_getinfo(t->easy, CURLINFO_STARTTRANSFER_TIME_T, &first);
            curl_easy_getinfo(t->easy, CURLINFO_TOTAL_TIME_T, &total);
            curl_easy_getinfo(t->easy, CURLINFO_NUM_CONNECTS, &opened);
            curl_easy_getinfo(t->easy, CURLINFO_HTTP_VERSION, &http);
            const char *version = http == CURL_HTTP_VERSION_3 ? "3" :
                                  http == CURL_HTTP_VERSION_2_0 ? "2" :
                                  http == CURL_HTTP_VERSION_1_1 ? "1.1" :
                                  http == CURL_HTTP_VERSION_1_0 ? "1.0" : "?";
            fprintf(stderr, "net %s status=%ld curl=%d http=%s new=%ld ms dns=%.2f connect=%.2f "
                            "tls=%.2f first=%.2f total=%.2f\n",
                    t->request >= 0 ? "art" : "data", code, msg->data.result, version, opened,
                    dns / 1000., connected / 1000., tls / 1000., first / 1000., total / 1000.);
        }
        release(n, t);
        if (!t->apple && t->request < 0 && strcmp(t->market, a->market)) {
            // Region changes can happen on the other tab before completion.
            if (t->request == -1)
                a->load_chart = false;
            else
                a->load_search = false;
            continue;
        }
        if (t->request == ROOM_LOOKUP)
            room_received(a, t->version, t->data, ok ? t->used : 0);
        else if (t->request == LRC_LOOKUP)
            lyrics_received(a, t->version, t->data, ok ? t->used : 0);
        else if (t->request == RESUME_LOOKUP)
            deeplink_received(a, t->version, t->data, ok ? t->used : 0);
        else if (t->request == CATALOG_LOOKUP)
            catalog_lookup(a, t->version, t->data, ok ? t->used : 0);
        else if (t->apple)
            apple_api_received(a, t->request, t->version, code, t->data, ok ? t->used : 0);
        else if (ok && t->used && t->request >= 0 && t->request <= ART) {
            // A full ring can complete a job inside art_queue itself.
            t->held = true;
            if (!art_queue(a, t->request, t->data, t->used)) {
                t->held = false;
                received(a, t->request, t->version, t->data, t->used);
            }
        } else {
            received(a, t->request, t->version, t->data, ok ? t->used : 0);
            if (cooldown && *a->covers[t->request].url) {
                struct art *c = &a->covers[t->request];
                c->failures = 3;
                c->retry_ns = monotonic_now_ns() + cooldown * 1000000000ULL;
            }
        }
    }
}
void net_release(struct app *a, int request) {
    struct network *n = a->net;
    if (!n) return;
    for (unsigned i = 2; i < MAX_JOBS; i++)
        if (n->tasks[i].held && n->tasks[i].request == request) n->tasks[i].held = false;
}
void end_net(struct app *a) {
    struct network *n = a->net;
    if (!n || !n->m) return;
    n->closing = true;
    net_apple_cancel(a);
    for (unsigned i = 0; i < MAX_JOBS; i++)
        if (n->tasks[i].easy) release(n, n->tasks + i);
    curl_multi_cleanup(n->m);
    a->net = NULL;
}
