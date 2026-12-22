// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "room.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <ifaddrs.h>
#include <jansson.h>
#include <math.h>
#include <net/if.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

// Local, LAN, Tailscale/WireGuard, or optional self-hosted relay Listening Party.
// A one-use URL fragment or timed guest join token is exchanged for a per-peer session bearer key.
// The capability does not appear in the HTTP request target or server logs.
enum { ACCEPT = 720, EXPIRE, RECV = 724, SENT = 732, LIMIT = 740, CLIENTS = 4, ROWS = 8 };
struct client {
    int fd;
    uint32_t peer;
    unsigned used, size, sent;
    char input[6145], output[16384];
};
struct join_token {
    char token[65];
    int64_t expires_at;
    int max_uses, uses;
    bool active;
};
struct peer_entry {
    struct room_peer info;
    char session_token[65];
};
struct ban_entry {
    char peer_id[33];
    uint32_t addr;
    bool has_addr;
    bool active;
};
struct room {
    int fd;
    bool claimed, lan, controls;
    uint32_t address, mask, peer;
    uint16_t port;
    char room_id[33], host_token[65];
    char origin[48], invitation[65], token[65], url[128];
    char relay_url[256];
    struct room_settings settings;
    struct join_token tokens[ROOM_TOKEN_MAX];
    struct peer_entry peers[ROOM_PEER_MAX];
    struct ban_entry bans[ROOM_BAN_MAX];
    int peer_seq;
    int64_t last_control;
    uint64_t hash;
    unsigned revision;
    uint32_t changes;
    int next_ticket, pending;
    int64_t suggestions[4];
    unsigned cursor;
    struct room_request requests[ROOM_REQUEST_MAX];
    struct client clients[CLIENTS];
};

static const char page[] =
    "<!doctype html><html lang=en><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Pear Music · Remote</title><style>"
    "*{box-sizing:border-box}body{margin:0 auto;padding:32px 18px;max-width:620px;min-height:100vh;"
    "background:linear-gradient(150deg,#1b3029,#12141e 58%,#302039);color:#fafaff;font:16px "
    "system-ui}"
    "p,small{color:#bfc3cb}h1{font-size:32px;letter-spacing:-1px;margin:10px 0}h2{font-size:19px}"
    "header{color:#dafa67;font-weight:700;letter-spacing:2px}section{padding:22px;border-radius:24px;"
    "background:#ffffff0c;border:1px solid #ffffff22;margin:22px 0}"
    "button{cursor:pointer;border:0;color:inherit;background:#ffffff15;margin:3px;padding:10px;"
    "border-radius:18px;font:inherit}#toggle{background:#dafa67;color:#151817;font-weight:700}"
    "button:hover{outline:1px solid #dafa67}button:disabled{opacity:.28;cursor:default;outline:0}"
    "article{display:flex;align-items:center;border-bottom:1px solid #ffffff1a;padding:8px 0}"
    "span{flex:1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}small{display:block}"
    "#request{width:100%;background:#10141b;color:inherit;font:inherit;padding:12px;"
    "border:1px solid #ffffff33;border-radius:12px;margin:12px 0}#pending{overflow-wrap:anywhere}"
    "progress{width:100%;accent-color:#dafa67;margin-bottom:12px}nav{text-align:center}</style>"
    "<header>PEAR MUSIC</header><section><small id=msg>Connecting…</small><h1 id=song>Listening "
    "room</h1>"
    "<p id=artist></p><progress id=bar max=1 value=0></progress><nav id=controls hidden>"
    "<input type=range id=seek aria-label='Seek in song' min=0 hidden "
    "style='width:100%;accent-color:#dafa67'>"
    "<button id=previous>Previous</button><button id=toggle>Play</button><button "
    "id=next>Next</button>"
    "<button id=stop>Stop</button></nav></section>"
    "<section><h2><label for=request>Request a song</label></h2>"
    "<small>The host decides what enters the queue.</small>"
    "<input id=request maxlength=1024 placeholder='Apple Music song link or ID' "
    "autocomplete=off spellcheck=false autocapitalize=none>"
    "<button disabled id=propose>Send request</button><p role=status id=notice></p>"
    "<small id=pending></small></section>"
    "<h2 id=heading>Queue</h2><div id=list></div>"
    "<nav><button id=back>Earlier</button><button id=more>Later</button></nav>"
    "<script>'use strict';const el=id=>document.getElementById(id);let key=location.hash.slice(1),"
    "from=0,rev=0,busy=false,alive=true,dragging=false;history.replaceState(null,'','/');"
    "async function send(path,edit=false,idx=-1){const headers={'X-Pear-Key':key};"
    "if(path==='seek')headers['X-Pear-Song']=el('seek').dataset.song;"
    "if(idx>=0){headers['X-Pear-Index']=idx;headers['X-Pear-Revision']=rev}"
    "const r=await fetch('/'+path,{method:edit?'POST':'GET',headers,cache:'no-store'});"
    "if(r.status===409||r.status===429||r.status===403&&edit&&path!=='join')return null;"
    "if(!r.ok)throw Error();return r.json()}"
    "function fail(){alive=false;el('msg').textContent='Room unavailable. Open a fresh invitation in "
    "Pear.';"
    "document.querySelectorAll('button').forEach(b=>b.disabled=true)}"
    "async function refresh(action,idx=-1){if(!alive||busy)return;busy=true;try{"
    "if(action)await send(action,true,idx);const s=await send('state?from='+from);"
    "el('msg').textContent=s.playing?'Playing':s.title?'Paused':'Ready';"
    "el('song').textContent=s.title||'Nothing playing';el('artist').textContent=s.artist;"
    "el('toggle').textContent=s.playing?'Pause':'Play';el('bar').value=s.progress;"
    "el('controls').hidden=!s.controls;el('pending').textContent=s.suggestions.length?"
    "'Waiting for approval · '+s.suggestions.join(', '):'No pending requests';"
    "const seek=el('seek');if(!dragging){seek.hidden=!s.seek;seek.max=Math.max(0,s.duration-1);"
    "seek.value=Math.floor(s.progress*s.duration);seek.dataset.song=s.seek}"
    "if(s.revision===rev&&s.from===Number(el('list').dataset.start))return;"
    "from=s.from;rev=s.revision;el('heading').textContent='Queue · '+s.count;"
    "el('back').disabled=!from;el('more').disabled=from+s.queue.length>=s.count;"
    "const list=el('list');list.dataset.start=from;list.replaceChildren();"
    "s.queue.forEach((item,i)=>{const "
    "row=document.createElement('article'),title=document.createElement('span');"
    "title.textContent=item.title;const "
    "sub=document.createElement('small');sub.textContent=item.artist;"
    "title.append(sub);row.append(title);if(s.edit)for(const [name,glyph] of "
    "[['up','↑'],['down','↓'],['remove','×']]){"
    "const "
    "b=document.createElement('button');b.textContent=glyph;b.title=name;b.setAttribute('aria-label',"
    "name);"
    "const j=from+i;b.disabled=name==='up'&&j===0||name==='down'&&j+1===s.count;"
    "b.onclick=()=>refresh(name,j);row.append(b)}list.append(row)})"
    "}catch{fail()}finally{busy=false}}"
    "el('seek').oninput=()=>dragging=true;el('seek').onchange=()=>{dragging=false;"
    "refresh('seek',+el('seek').value)};el('seek').onblur=()=>dragging=false;"
    "for(const id of ['toggle','previous','next','stop'])el(id).onclick=()=>refresh(id);"
    "el('back').onclick=()=>{if(!busy){from=Math.max(0,from-8);refresh()}};"
    "el('more').onclick=()=>{if(!busy){from+=8;refresh()}};"
    "function parseId(raw){const valid=id=>/^[1-9][0-9]{0,19}$/.test(id);"
    "if(valid(raw))return raw;let url;try{url=new URL(raw)}catch{return ''}"
    "if(url.origin!=='https://music.apple.com'||url.username||url.password)return '';"
    "let p=url.pathname.split('/').slice(1);if(!p.at(-1))p.pop();"
    "if(/^[a-z]{2}$/i.test(p[0]))p.shift();const last=p.at(-1),items=url.searchParams.getAll('i');"
    "if((p.length!==2&&p.length!==3)||!p[1]||!valid(last)||items.length>1)return '';"
    "if(p[0]==='album'&&valid(items[0]))return items[0];"
    "return p[0]==='song'&&(!items.length||items[0]===last)?last:''}"
    "const input=el('request'),push=el('propose'),notice=el('notice');"
    "input.onkeydown=e=>{if(e.key==='Enter')push.click()};"
    "push.onclick=async()=>{const id=parseId(input.value.trim());"
    "if(!id){notice.textContent='Enter an Apple Music song link or ID.';return}"
    "push.disabled=true;try{const r=await fetch('/suggest',{method:'POST',cache:'no-store',"
    "headers:{'X-Pear-Key':key,'X-Pear-Song':id}});"
    "if(r.status===403)return fail();notice.textContent=r.ok?'Sent to the host.':"
    "r.status===409?'Already waiting for approval.':r.status===429?'Please try again later.':"
    "'Check the song link.';if(r.ok){input.value='';refresh()}}catch{fail()}"
    "finally{push.disabled=!alive}};"
    "send('join',true).then(s=>{key=s.key;push.disabled=false;refresh();setInterval(()=>{if(!"
    "document.hidden)refresh()},"
    "1500)"
    "}).catch(fail)"
    "</script></html>";

static int64_t now_epoch(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_REALTIME, &t)) return 0;
    return (int64_t)t.tv_sec;
}

static bool random_hex(char *out, size_t nbytes) {
    unsigned char bytes[32];
    if (nbytes > sizeof bytes || RAND_bytes(bytes, (int)nbytes) != 1) return false;
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < nbytes; i++) {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 15];
    }
    out[2 * nbytes] = 0;
    return true;
}

static bool random_key(char *out) { return random_hex(out, 32); }

static bool matches(const char *key, const char *candidate) {
    if (!key || !candidate || strlen(key) != 64 || strlen(candidate) != 64) return false;
    return CRYPTO_memcmp(key, candidate, 64) == 0;
}

static void sanitize_label(const char *src, char *dst, size_t cap, const char *fallback) {
    if (!cap) return;
    size_t n = 0;
    if (src) {
        for (const unsigned char *p = (const unsigned char *)src; *p && n + 1 < cap; ++p) {
            if (*p < 32 || *p == 127) continue;
            dst[n++] = (char)*p;
        }
    }
    while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\t'))
        --n;
    size_t lead = 0;
    while (lead < n && (dst[lead] == ' ' || dst[lead] == '\t'))
        ++lead;
    if (lead) {
        memmove(dst, dst + lead, n - lead);
        n -= lead;
    }
    dst[n] = 0;
    if (!n && fallback) copy_text(dst, cap, fallback);
}

static struct room *ensure_room(struct app *a) {
    if (!a) return NULL;
    if (!a->room) {
        a->room = take(&a->storage, sizeof(struct room));
        if (!a->room) return NULL;
        a->room->fd = -1;
        for (int i = 0; i < CLIENTS; i++)
            a->room->clients[i].fd = -1;
        COPY(a->room->settings.title, "Pear Listening Room");
        a->room->settings.max_listeners = 1;
        a->room->settings.allow_requests = true;
        a->room->settings.auto_approve = false;
        a->room->settings.require_approval = true;
        a->room->settings.is_private = true;
        a->room->settings.unlisted = true;
    }
    return a->room;
}

static void default_settings(struct room_settings *s) {
    memset(s, 0, sizeof *s);
    COPY(s->title, "Pear Listening Room");
    s->max_listeners = 1;
    s->allow_requests = true;
    s->auto_approve = false;
    s->require_approval = true;
    s->is_private = true;
    s->unlisted = true;
}

bool room_active(const struct app *a) { return a && a->room && a->room->fd >= 0; }
uint32_t room_revision(const struct app *a) { return a && a->room ? a->room->changes : 0; }
const char *room_id(const struct app *a) { return room_active(a) ? a->room->room_id : ""; }
const char *room_host_token(const struct app *a) { return room_active(a) ? a->room->host_token : ""; }

static void changed(struct app *a) {
    ++a->room->changes;
    a->dirty = true;
}

bool room_controls(const struct app *a) { return room_active(a) && a->room->controls; }
void room_enable_controls(struct app *a, bool on) {
    if (!room_active(a) || a->room->controls == on) return;
    a->room->controls = on;
    ++a->room->revision;
    changed(a);
}

const char *room_url(const struct app *a) {
    return room_active(a) && !a->room->claimed ? a->room->url : "";
}

static void release(struct app *a, int i) {
    struct client *c = &a->room->clients[i];
    if (c->fd < 0) return;
    ring_unwatch(a->ring, RECV + i);
    ring_unwatch(a->ring, SENT + i);
    ring_unwatch(a->ring, LIMIT + i);
    shutdown(c->fd, SHUT_RDWR);
    close(c->fd);
    memset(c, 0, sizeof *c);
    c->fd = -1;
}

void room_stop(struct app *a) {
    struct room *r = a ? a->room : NULL;
    if (!r) return;
    if (r->fd >= 0) {
        ring_unwatch(a->ring, ACCEPT);
        ring_unwatch(a->ring, EXPIRE);
        close(r->fd);
        for (int i = 0; i < CLIENTS; i++)
            release(a, i);
    }
    // Preserve revision counter, ticket counter, and user-configured relay URL.
    uint32_t changes = r->changes;
    int ticket = r->next_ticket;
    char relay[sizeof r->relay_url];
    COPY(relay, r->relay_url);
    memset(r, 0, sizeof *r);
    r->changes = changes;
    r->next_ticket = ticket;
    COPY(r->relay_url, relay);
    default_settings(&r->settings);
    r->fd = -1;
    for (int i = 0; i < CLIENTS; i++)
        r->clients[i].fd = -1;
    changed(a);
}

bool room_lan(const struct app *a) { return room_active(a) && a->room->lan; }

static bool cgnat_ipv4(uint32_t addr) {
    uint32_t n = ntohl(addr);
    return (n >> 22) == 0x191; // 100.64.0.0/10 (Tailscale / WireGuard CGNAT)
}

static bool private_ipv4(uint32_t addr) {
    uint32_t n = ntohl(addr);
    return (n >> 24) == 10 || (n >> 20) == 0xac1 || (n >> 16) == 0xc0a8 || cgnat_ipv4(addr);
}

static int addresses(char list[ROOM_LAN_MAX][16], uint32_t masks[ROOM_LAN_MAX]) {
    struct ifaddrs *first;
    if (getifaddrs(&first)) return 0;
    int n = 0;
    for (const struct ifaddrs *it = first; it && n < ROOM_LAN_MAX; it = it->ifa_next) {
        if (!(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK) || !it->ifa_addr ||
            it->ifa_addr->sa_family != AF_INET || !it->ifa_netmask ||
            it->ifa_netmask->sa_family != AF_INET)
            continue;
        struct in_addr ip = ((struct sockaddr_in *)it->ifa_addr)->sin_addr;
        uint32_t mask = ((struct sockaddr_in *)it->ifa_netmask)->sin_addr.s_addr;
        // Allow point-to-point interfaces only for Tailscale/WireGuard CGNAT addresses.
        if ((it->ifa_flags & IFF_POINTOPOINT) && !cgnat_ipv4(ip.s_addr)) continue;
        uint32_t hosts = ~ntohl(mask);
        if (!mask || (!cgnat_ipv4(ip.s_addr) && (!hosts || (hosts & (hosts + 1)))) ||
            !private_ipv4(ip.s_addr) || !inet_ntop(AF_INET, &ip, list[n], 16))
            continue;
        int j = 0;
        while (j < n && strcmp(list[j], list[n]))
            ++j;
        if (j == n) masks[n++] = mask;
    }
    freeifaddrs(first);
    return n;
}

int room_addresses(char list[ROOM_LAN_MAX][16]) {
    uint32_t masks[ROOM_LAN_MAX];
    return list ? addresses(list, masks) : 0;
}

bool room_lan_address(const char *address, uint32_t *addr, uint32_t *mask) {
    char list[ROOM_LAN_MAX][16];
    uint32_t masks[ROOM_LAN_MAX];
    int n = address ? addresses(list, masks) : 0;
    for (int i = 0; i < n; i++)
        if (!strcmp(list[i], address)) {
            struct in_addr ip;
            if (inet_pton(AF_INET, list[i], &ip) != 1) return false;
            *addr = ip.s_addr;
            *mask = masks[i];
            return true;
        }
    return false;
}

bool room_lan_peer(uint32_t bound, uint32_t mask, uint32_t peer) {
    if (!private_ipv4(peer)) return false;
    if (cgnat_ipv4(bound)) return cgnat_ipv4(peer);
    return ((peer ^ bound) & mask) == 0;
}

static bool start(struct app *a, const char *address, uint32_t mask) {
    if (room_active(a) || a->guest) return false;
    struct sockaddr_in addr = {.sin_family = AF_INET};
    if (inet_pton(AF_INET, address, &addr.sin_addr) != 1) return false;
    struct room *r = ensure_room(a);
    if (!r) return false;
    r->fd = -1;
    for (int i = 0; i < CLIENTS; i++)
        r->clients[i].fd = -1;
    default_settings(&r->settings);
    if (!random_hex(r->room_id, 16) || !random_key(r->host_token) || !random_key(r->invitation) ||
        !random_key(r->token))
        goto error;
    r->fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, IPPROTO_TCP);
    r->lan = mask != 0;
    r->controls = !r->lan;
    r->address = addr.sin_addr.s_addr;
    r->mask = mask;
    socklen_t len = sizeof addr;
    if (r->fd < 0 || bind(r->fd, (void *)&addr, len) || listen(r->fd, CLIENTS) ||
        getsockname(r->fd, (void *)&addr, &len) || !ring_accept(a->ring, r->fd, ACCEPT) ||
        !ring_timeout(a->ring, 2 * 60 * 60 * 1000, EXPIRE, false))
        goto error;
    r->port = ntohs(addr.sin_port);
    snprintf(r->origin, sizeof r->origin, "http://%s:%u", address, r->port);
    snprintf(r->url, sizeof r->url, "%s/#%s", r->origin, r->invitation);
    changed(a);
    return true;
error:
    room_stop(a);
    return false;
}

bool room_start(struct app *a) { return start(a, "127.0.0.1", 0); }

bool room_start_lan(struct app *a, const char *address) {
    if (!address || room_active(a) || a->guest || a->native_test) return false;
    char list[ROOM_LAN_MAX][16];
    uint32_t masks[ROOM_LAN_MAX];
    int n = addresses(list, masks);
    for (int i = 0; i < ROOM_LAN_MAX && i < n; i++)
        if (!strcmp(list[i], address)) return start(a, list[i], masks[i]);
    return false;
}

static bool has_active_guest_tokens(const struct room *r) {
    int64_t now = now_epoch();
    for (int i = 0; i < ROOM_TOKEN_MAX; i++) {
        if (r->tokens[i].active && r->tokens[i].uses < r->tokens[i].max_uses &&
            now < r->tokens[i].expires_at)
            return true;
    }
    return false;
}

static bool is_banned(const struct room *r, uint32_t addr, const char *peer_id) {
    for (int i = 0; i < ROOM_BAN_MAX; i++) {
        if (!r->bans[i].active) continue;
        if (peer_id && *peer_id && !strcmp(r->bans[i].peer_id, peer_id)) return true;
        if (r->bans[i].has_addr && addr && addr != htonl(INADDR_LOOPBACK) && r->bans[i].addr == addr)
            return true;
    }
    return false;
}

static bool allowed_peer(const struct room *r, int fd, uint32_t *out) {
    struct sockaddr_in from;
    socklen_t len = sizeof from;
    if (getpeername(fd, (struct sockaddr *)&from, &len) || len != sizeof from ||
        from.sin_family != AF_INET)
        return false;
    *out = from.sin_addr.s_addr;
    if (is_banned(r, *out, NULL)) return false;
    if (!r->lan) return *out == htonl(INADDR_LOOPBACK);
    if (!room_lan_peer(r->address, r->mask, *out)) return false;
    bool multi = r->settings.max_listeners > 1 || has_active_guest_tokens(r);
    return multi || !r->claimed || *out == r->peer;
}

bool room_mint_token(struct app *a, int ttl_seconds, int max_uses, char out[65]) {
    if (!room_active(a) || ttl_seconds < 10 || ttl_seconds > 86400 * 7 || max_uses < 1 ||
        max_uses > ROOM_PEER_MAX)
        return false;
    struct room *r = a->room;
    int64_t now = now_epoch();
    int slot = -1;
    for (int i = 0; i < ROOM_TOKEN_MAX; i++) {
        if (!r->tokens[i].active || now >= r->tokens[i].expires_at ||
            r->tokens[i].uses >= r->tokens[i].max_uses) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return false;
    char tok[65];
    if (!random_key(tok)) return false;
    struct join_token *jt = &r->tokens[slot];
    memset(jt, 0, sizeof *jt);
    COPY(jt->token, tok);
    jt->expires_at = now + ttl_seconds;
    jt->max_uses = max_uses;
    jt->uses = 0;
    jt->active = true;
    if (out) copy_text(out, 65, tok);
    changed(a);
    return true;
}

bool room_revoke_token(struct app *a, const char *token) {
    if (!room_active(a) || !token) return false;
    struct room *r = a->room;
    for (int i = 0; i < ROOM_TOKEN_MAX; i++) {
        if (r->tokens[i].active && matches(r->tokens[i].token, token)) {
            memset(&r->tokens[i], 0, sizeof r->tokens[i]);
            changed(a);
            return true;
        }
    }
    return false;
}

int room_peer_count(const struct app *a) {
    if (!room_active(a)) return 0;
    int n = 0;
    for (int i = 0; i < ROOM_PEER_MAX; i++)
        if (a->room->peers[i].info.active) ++n;
    return n;
}

const struct room_peer *room_peer_at(const struct app *a, int index) {
    if (!room_active(a) || index < 0) return NULL;
    int n = 0;
    for (int i = 0; i < ROOM_PEER_MAX; i++) {
        if (!a->room->peers[i].info.active) continue;
        if (n == index) return &a->room->peers[i].info;
        ++n;
    }
    return NULL;
}

static struct peer_entry *find_peer_by_id(struct room *r, const char *peer_id) {
    if (!peer_id || !*peer_id) return NULL;
    for (int i = 0; i < ROOM_PEER_MAX; i++)
        if (r->peers[i].info.active && !strcmp(r->peers[i].info.peer_id, peer_id))
            return &r->peers[i];
    return NULL;
}

static struct peer_entry *find_peer_by_token(struct room *r, const char *token) {
    if (!token) return NULL;
    for (int i = 0; i < ROOM_PEER_MAX; i++)
        if (r->peers[i].info.active && matches(r->peers[i].session_token, token))
            return &r->peers[i];
    return NULL;
}

static bool remove_peer(struct app *a, struct peer_entry *p, int skip_client) {
    struct room *r = a->room;
    if (matches(r->token, p->session_token)) memset(r->token, 0, sizeof r->token);
    uint32_t addr = p->info.addr;
    memset(p, 0, sizeof *p);
    if (addr && addr != htonl(INADDR_LOOPBACK)) {
        bool still_used = false;
        for (int i = 0; i < ROOM_PEER_MAX; i++)
            if (r->peers[i].info.active && r->peers[i].info.addr == addr) still_used = true;
        if (!still_used) {
            for (int i = 0; i < CLIENTS; i++)
                if (i != skip_client && r->clients[i].fd >= 0 && r->clients[i].peer == addr)
                    release(a, i);
        }
    }
    ++r->revision;
    changed(a);
    return true;
}

bool room_kick(struct app *a, const char *peer_id) {
    if (!room_active(a)) return false;
    struct peer_entry *p = find_peer_by_id(a->room, peer_id);
    if (!p) return false;
    return remove_peer(a, p, -1);
}

bool room_ban(struct app *a, const char *peer_id) {
    if (!room_active(a) || !peer_id || !*peer_id || strlen(peer_id) > 32) return false;
    struct room *r = a->room;
    struct peer_entry *p = find_peer_by_id(r, peer_id);
    uint32_t addr = p ? p->info.addr : 0;
    int slot = -1;
    for (int i = 0; i < ROOM_BAN_MAX; i++) {
        if (r->bans[i].active && !strcmp(r->bans[i].peer_id, peer_id)) {
            slot = i;
            break;
        }
        if (!r->bans[i].active && slot < 0) slot = i;
    }
    if (slot < 0) return false;
    struct ban_entry *b = &r->bans[slot];
    memset(b, 0, sizeof *b);
    COPY(b->peer_id, peer_id);
    if (addr && addr != htonl(INADDR_LOOPBACK)) {
        b->addr = addr;
        b->has_addr = true;
    }
    b->active = true;
    if (p) remove_peer(a, p, -1);
    else changed(a);
    return true;
}

bool room_unban(struct app *a, const char *peer_id) {
    if (!room_active(a) || !peer_id || !*peer_id) return false;
    struct room *r = a->room;
    for (int i = 0; i < ROOM_BAN_MAX; i++) {
        if (r->bans[i].active && !strcmp(r->bans[i].peer_id, peer_id)) {
            memset(&r->bans[i], 0, sizeof r->bans[i]);
            changed(a);
            return true;
        }
    }
    return false;
}

int room_ban_count(const struct app *a) {
    if (!room_active(a)) return 0;
    int n = 0;
    for (int i = 0; i < ROOM_BAN_MAX; i++)
        if (a->room->bans[i].active) ++n;
    return n;
}

bool room_leave(struct app *a, const char *peer_id) { return room_kick(a, peer_id); }

void room_get_settings(const struct app *a, struct room_settings *out) {
    if (!out) return;
    if (a && a->room) *out = a->room->settings;
    else default_settings(out);
}

bool room_set_settings(struct app *a, const struct room_settings *in) {
    if (!a || !in) return false;
    struct room *r = ensure_room(a);
    if (!r) return false;
    if (in->max_listeners < 1 || in->max_listeners > ROOM_PEER_MAX) return false;
    struct room_settings next = *in;
    sanitize_label(in->title, next.title, sizeof next.title, "Pear Listening Room");
    if (next.auto_approve) next.require_approval = false;
    r->settings = next;
    ++r->revision;
    changed(a);
    return true;
}

bool room_relay_url_valid(const char *url) {
    if (!url || !*url) return true; // Empty disables relay (local/LAN zero-config mode).
    size_t len = strlen(url);
    if (len >= 256) return false;
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p)
        if (*p <= 32 || *p >= 127 || *p == '#' || *p == '\\') return false;
    const char *rest = NULL;
    bool allow_loopback_plain = false;
    if (!strncmp(url, "https://", 8)) rest = url + 8;
    else if (!strncmp(url, "wss://", 6)) rest = url + 6;
    else if (!strncmp(url, "http://", 7)) {
        rest = url + 7;
        allow_loopback_plain = true;
    } else if (!strncmp(url, "ws://", 5)) {
        rest = url + 5;
        allow_loopback_plain = true;
    } else return false;
    if (!*rest || *rest == '/') return false;
    const char *slash = strchr(rest, '/');
    size_t auth_len = slash ? (size_t)(slash - rest) : strlen(rest);
    if (!auth_len || auth_len > 128 || memchr(rest, '@', auth_len)) return false;
    char host[129];
    memcpy(host, rest, auth_len);
    host[auth_len] = 0;
    char *colon = strrchr(host, ':');
    if (colon) {
        *colon++ = 0;
        if (!*colon || strlen(colon) > 5 || strspn(colon, "0123456789") != strlen(colon))
            return false;
        unsigned long port = strtoul(colon, NULL, 10);
        if (port < 1 || port > 65535) return false;
    }
    if (!*host) return false;
    if (allow_loopback_plain && strcmp(host, "127.0.0.1") && strcmp(host, "localhost"))
        return false;
    for (const char *p = host; *p; ++p) {
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '-') return false;
    }
    return true;
}

bool room_set_relay_url(struct app *a, const char *url) {
    if (!a || !room_relay_url_valid(url)) return false;
    struct room *r = ensure_room(a);
    if (!r) return false;
    COPY(r->relay_url, url ? url : "");
    changed(a);
    return true;
}

const char *room_relay_url(const struct app *a) {
    return a && a->room ? a->room->relay_url : "";
}

static bool valid_id_slug(const char *s, size_t min_len, size_t max_len) {
    if (!s) return false;
    size_t n = strlen(s);
    if (n < min_len || n > max_len) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!isalnum(c) && c != '-' && c != '_') return false;
    }
    return true;
}

static bool hex_token_valid(const char *s) {
    if (!s) return false;
    size_t n = strlen(s);
    if (n < 16 || n > 64) return false;
    return strspn(s, "0123456789abcdefABCDEF") == n;
}

bool room_format_invite(const struct app *a, bool cider_scheme, const char *token, char *out,
                        size_t cap) {
    if (!room_active(a) || !out || cap < 64) return false;
    const struct room *r = a->room;
    const char *use_tok = token && *token ? token : (!r->claimed ? r->invitation : "");
    if (!hex_token_valid(use_tok)) return false;
    const char *scheme = cider_scheme ? "cider://party" : "pear://room";
    const char *host_port = r->origin + 7; // strip "http://"
    int n;
    if (*r->relay_url) {
        n = snprintf(out, cap, "%s/%s?host=%s&token=%s&relay=%s", scheme, r->room_id, host_port,
                     use_tok, r->relay_url);
    } else {
        n = snprintf(out, cap, "%s/%s?host=%s&token=%s", scheme, r->room_id, host_port, use_tok);
    }
    return n > 0 && (size_t)n < cap;
}

bool room_parse_invite(const char *uri, struct room_invite *out) {
    if (!uri || !out) return false;
    memset(out, 0, sizeof *out);
    size_t len = strlen(uri);
    if (len < 16 || len >= 600) return false;
    for (const unsigned char *p = (const unsigned char *)uri; *p; ++p)
        if (*p <= 32 || *p >= 127 || *p == '\\') return false;
    const char *rest = NULL;
    if (!strncmp(uri, "pear://room/", 12)) {
        rest = uri + 12;
        out->is_cider = false;
    } else if (!strncmp(uri, "cider://party/", 14)) {
        rest = uri + 14;
        out->is_cider = true;
    } else return false;
    char buf[600];
    COPY(buf, rest);
    char *query = strchr(buf, '?');
    if (query) *query++ = 0;
    if (!valid_id_slug(buf, 4, 64)) return false;
    COPY(out->room_id, buf);
    while (query && *query) {
        char *pair = strsep(&query, "&");
        char *val = strchr(pair, '=');
        if (!val) return false;
        *val++ = 0;
        if (!strcmp(pair, "token")) {
            if (!hex_token_valid(val)) return false;
            COPY(out->token, val);
        } else if (!strcmp(pair, "host")) {
            char *colon = strrchr(val, ':');
            if (colon) {
                *colon++ = 0;
                if (!*colon || strlen(colon) > 5 || strspn(colon, "0123456789") != strlen(colon))
                    return false;
                unsigned long p = strtoul(colon, NULL, 10);
                if (p < 1 || p > 65535) return false;
                out->port = (uint16_t)p;
            }
            if (!*val || strlen(val) >= sizeof out->host) return false;
            for (const char *c = val; *c; ++c)
                if (!isalnum((unsigned char)*c) && *c != '.' && *c != '-') return false;
            COPY(out->host, val);
        } else if (!strcmp(pair, "relay")) {
            if (!*val || !room_relay_url_valid(val)) return false;
            COPY(out->relay_url, val);
        }
    }
    return (*out->host || *out->relay_url) && *out->token;
}

static json_t *settings_json(const struct room_settings *s) {
    return json_pack("{s:s,s:i,s:b,s:b,s:b,s:b,s:b}", "title", s->title, "maxListeners",
                     s->max_listeners, "allowRequests", s->allow_requests, "autoApprove",
                     s->auto_approve, "requireApproval", s->require_approval, "private",
                     s->is_private, "unlisted", s->unlisted);
}

static json_t *participants_json(const struct room *r) {
    json_t *arr = json_array();
    if (!arr) return NULL;
    for (int i = 0; i < ROOM_PEER_MAX; i++) {
        if (!r->peers[i].info.active) continue;
        const struct room_peer *p = &r->peers[i].info;
        json_t *item = json_pack("{s:s,s:s,s:I,s:I}", "peerId", p->peer_id, "name", p->name,
                                 "joinedAt", (json_int_t)p->joined_at, "lastSeen",
                                 (json_int_t)p->last_seen);
        if (!item || json_array_append_new(arr, item)) {
            json_decref(arr);
            return NULL;
        }
    }
    return arr;
}

int room_build_relay_payload(const struct app *a, char *out, size_t cap) {
    if (!room_active(a) || !out || cap < 64) return -1;
    const struct room *r = a->room;
    const struct song *s = &a->current;
    double p = a->duration > 0 ? a->position / a->duration : 0.0;
    if (p < 0.0 || p > 1.0) p = 0.0;
    json_t *obj =
        json_pack("{s:s,s:s,s:i,s:b,s:f,s:o,s:o,s:{s:s,s:s,s:s,s:f,s:f}}", "roomId", r->room_id,
                  "relayUrl", r->relay_url, "listeners", room_peer_count(a), "playing", a->playing,
                  "progress", p, "settings", settings_json(&r->settings), "participants",
                  participants_json(r), "track", "title", a->have_song ? s->name : "", "artist",
                  a->have_song ? s->artist : "", "album", a->have_song ? s->album : "", "position",
                  a->position, "duration", a->duration);
    if (!obj) return -1;
    size_t n = json_dumpb(obj, out, cap - 1, JSON_COMPACT);
    json_decref(obj);
    if (!n || n >= cap) return -1;
    out[n] = 0;
    return (int)n;
}

static bool send_next(struct app *a, int i) {
    struct client *c = &a->room->clients[i];
    unsigned left = c->size - c->sent;
    return left &&
           ring_send(a->ring, c->fd, c->output + c->sent, left > 4096 ? 4096 : left, SENT + i, false);
}

static const char *status_text(int code) {
    switch (code) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 409: return "Conflict";
    case 429: return "Too Many Requests";
    default: return "Denied";
    }
}

static bool respond(struct app *a, int i, int code, const char *body) {
    struct client *c = &a->room->clients[i];
    size_t len = strlen(body);
    int n = snprintf(
        c->output, sizeof c->output,
        "HTTP/1.1 %d %s\r\nConnection: close\r\nCache-Control: no-store\r\n"
        "Referrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\n"
        "Content-Security-Policy: default-src 'none'; connect-src 'self'; script-src "
        "'unsafe-inline'; "
        "style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n"
        "Content-Type: %s; charset=utf-8\r\nContent-Length: %zu\r\n\r\n",
        code, status_text(code), body == page ? "text/html" : "application/json", len);
    if (n < 0 || (size_t)n + len > sizeof c->output) return false;
    memcpy(c->output + n, body, len);
    c->size = (unsigned)(n + len);
    ring_unwatch(a->ring, RECV + i);
    return send_next(a, i);
}

static bool decimal_id(const char *value) {
    return value && *value >= '1' && *value <= '9' && strlen(value) <= 20 &&
           strspn(value, "0123456789") == strlen(value);
}

static bool country(const char *s) {
    return strlen(s) == 2 && strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") == 2;
}

static bool proposed_id(const char *value, char out[21]) {
    if (decimal_id(value)) {
        strcpy(out, value);
        return true;
    }
    static const char prefix[] = "https://music.apple.com/";
    if (!value || strlen(value) > 1024 || strncasecmp(value, prefix, sizeof prefix - 1)) return false;
    for (const unsigned char *p = (const unsigned char *)value; *p; ++p)
        if (*p <= 32 || *p >= 127 || *p == '\\') return false;
    char link[1025];
    strcpy(link, value + sizeof prefix - 1);
    link[strcspn(link, "#")] = 0;
    char *query = link;
    char *path = strsep(&query, "?");
    size_t len = strlen(path);
    if (len && path[len - 1] == '/') path[--len] = 0;
    char *kind = strsep(&path, "/");
    if (country(kind)) kind = strsep(&path, "/");
    if (!kind || !path || !*path) return false;
    bool album = !strcmp(kind, "album");
    if (!album && strcmp(kind, "song")) return false;
    char *last = strsep(&path, "/");
    if (!*last || !strcmp(last, ".") || !strcmp(last, "..")) return false;
    if (path) last = path;
    if (!decimal_id(last)) return false;
    const char *item = NULL;
    while (query) {
        char *arg = strsep(&query, "&"), *name = strsep(&arg, "=");
        if (strcmp(name, "i") && strcmp(name, "%69")) continue;
        if (item || !decimal_id(arg)) return false;
        item = arg;
    }
    if ((album && !item) || (!album && item && strcmp(last, item))) return false;
    strcpy(out, item ? item : last);
    return true;
}

int room_request_count(const struct app *a) { return room_active(a) ? a->room->pending : 0; }
const struct room_request *room_request_at(const struct app *a, int index) {
    return index >= 0 && index < room_request_count(a) ? a->room->requests + index : NULL;
}

static struct room_request *find_ticket(struct app *a, int ticket) {
    for (int i = 0; i < room_request_count(a); ++i)
        if (a->room->requests[i].ticket == ticket) return a->room->requests + i;
    return NULL;
}

static bool suggest(struct app *a, int i, const char *value) {
    struct room *r = a->room;
    if (!r->settings.allow_requests) return respond(a, i, 403, "{}");
    char id[21];
    if (!proposed_id(value, id)) return respond(a, i, 400, "{}");
    for (int j = 0; j < r->pending; ++j)
        if (!strcmp(r->requests[j].id, id)) return respond(a, i, 409, "{}");
    if (r->pending == ROOM_REQUEST_MAX || r->next_ticket == INT_MAX) return respond(a, i, 429, "{}");
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return false;
    int64_t now = (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
    int64_t *last = &r->suggestions[r->cursor % LEN(r->suggestions)];
    if (*last && now - *last < 5000) return respond(a, i, 429, "{}");
    *last = now;
    ++r->cursor;
    struct room_request *request = &r->requests[r->pending++];
    *request = (struct room_request){.ticket = ++r->next_ticket};
    COPY(request->id, id);
    COPY(a->status, "New song request in Listening room.");
    changed(a);
    return respond(a, i, 200, "{}");
}

static bool message(struct app *a, const char *text) {
    COPY(a->status, text);
    a->dirty = true;
    return false;
}

bool room_verify(struct app *a, int ticket, bool (*get)(struct app *, const char *, int, unsigned)) {
    struct room_request *q = find_ticket(a, ticket);
    if (!q || !get || a->offline || a->guest || !country(a->market))
        return message(a, "Check your catalog connection and the request.");
    for (int j = 0; j < a->room->pending; ++j)
        if (a->room->requests[j].checking) return message(a, "Wait for the current catalog check.");
    char url[128];
    snprintf(url, sizeof url, "https://itunes.apple.com/lookup?id=%s&country=%s", q->id, a->market);
    if (!get(a, url, ROOM_LOOKUP, (unsigned)ticket))
        return message(a, "Could not reach the public catalog. Try again.");
    COPY(q->market, a->market);
    q->checking = true;
    q->verified = q->failed = false;
    q->track = (struct song){0};
    changed(a);
    message(a, "Checking this song in the Apple catalog…");
    return true;
}

static const char *metadata(json_t *item, const char *field) {
    const char *s = json_string_value(json_object_get(item, field));
    if (!s) return "";
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
        if (*p < 32 || *p == 127) return "";
    return s;
}

static bool parse_song(struct room_request *q, json_t *data) {
    json_t *items = json_object_get(data, "results");
    if (json_integer_value(json_object_get(data, "resultCount")) != 1 || json_array_size(items) != 1)
        return false;
    json_t *item = json_array_get(items, 0);
    char id[24];
    snprintf(id, sizeof id, "%lld", (long long)json_integer_value(json_object_get(item, "trackId")));
    const char *name = metadata(item, "trackName"), *artist = metadata(item, "artistName");
    if (strcmp(id, q->id) || strcmp(metadata(item, "wrapperType"), "track") ||
        strcmp(metadata(item, "kind"), "song") || !*name || !*artist)
        return false;
    struct song track = {0};
    COPY(track.id, id);
    COPY(track.name, name);
    COPY(track.artist, artist);
    COPY(track.album, metadata(item, "collectionName"));
    const char *art = metadata(item, "artworkUrl100");
    if (!strncmp(art, "https://", 8) && strlen(art) < sizeof track.art) {
        const char *host = art + 8, *path = strchr(host, '/');
        if (path && path - host > 13 && !strncmp(path - 13, ".mzstatic.com", 13) &&
            strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") ==
                (size_t)(path - host))
            COPY(track.art, art);
    }
    json_int_t ms = json_integer_value(json_object_get(item, "trackTimeMillis"));
    if (ms >= 1000 && ms <= 86400000) track.duration = (int)(ms / 1000);
    q->track = track;
    return true;
}

void room_received(struct app *a, unsigned version, const unsigned char *data, size_t size) {
    if (version > INT_MAX) return;
    struct room_request *q = find_ticket(a, (int)version);
    if (!q || !q->checking) return;
    q->checking = false;
    json_t *root = data && size && size <= 256 * 1024
                       ? json_loadb((const char *)data, size, JSON_REJECT_DUPLICATES, NULL)
                       : NULL;
    q->verified = !a->guest && !strcmp(a->market, q->market) && parse_song(q, root);
    q->failed = !q->verified;
    json_decref(root);
    changed(a);
    message(a, q->verified ? "Song verified. Review it in Listening room."
                           : "The catalog could not verify that song in your storefront.");
}

static void discard(struct app *a, struct room_request *q) {
    struct room *r = a->room;
    --r->pending;
    size_t tail = (size_t)((r->requests + r->pending) - q);
    memmove(q, q + 1, tail * sizeof *q);
    r->requests[r->pending] = (struct room_request){0};
    changed(a);
}

bool room_reject(struct app *a, int ticket) {
    struct room_request *q = find_ticket(a, ticket);
    if (!q) return false;
    discard(a, q);
    message(a, "Song request declined.");
    return true;
}

bool room_approve(struct app *a, int ticket, bool (*enqueue)(struct app *, const struct song *)) {
    struct room_request *q = find_ticket(a, ticket);
    if (!q || !q->verified || !enqueue || a->guest) return false;
    if (strcmp(q->market, a->market)) {
        q->verified = false;
        q->failed = true;
        changed(a);
        return message(a, "Storefront changed. Check the song again.");
    }
    if (!enqueue(a, &q->track))
        return message(a, "Could not add this song. Check queue space and try again.");
    discard(a, q);
    message(a, "Approved song added to queue.");
    return true;
}

static unsigned revision(struct app *a) {
    struct room *r = a->room;
    const struct list *q = &a->tabs[QUEUE];
    uint64_t hash = 1469598103934665603ULL;
    for (int i = 0; i < q->n; i++) {
        const struct song *s = &q->songs[i];
        const unsigned char *p = (const unsigned char *)(s->path ? s->path : s->id);
        do
            hash = (hash ^ *p) * 1099511628211ULL;
        while (*p++);
    }
    if (r->hash != hash) {
        r->hash = hash;
        ++r->revision;
    }
    return r->revision;
}

static bool public_song(const struct song *s) {
    return !s->path && !*s->collection && s->id[0] >= '1' && s->id[0] <= '9' && strlen(s->id) <= 20 &&
           strspn(s->id, "0123456789") == strlen(s->id);
}

static int seek_duration(const struct app *a) {
    return a->have_song && a->remote && !a->pending && public_song(&a->current) && a->duration >= 2 &&
                   a->duration <= 604800
               ? (int)a->duration
               : 0;
}

static bool state(struct app *a, int i, int first) {
    struct room *r = a->room;
    const struct song *s = &a->current;
    struct list *q = &a->tabs[QUEUE];
    if (first >= q->n) first = q->n ? (q->n - 1) / ROWS * ROWS : 0;
    double p = a->duration > 0 ? a->position / a->duration : 0;
    bool edit = !room_lan(a) && room_controls(a);
    bool visible = a->have_song && (edit || (a->remote && public_song(s)));
    int duration = room_controls(a) ? seek_duration(a) : 0;
    json_t *obj = json_pack(
        "{s:s,s:s,s:b,s:b,s:s,s:i,s:f,s:i,s:i,s:i,s:[],s:b,s:[],s:s,s:s,s:i,s:o,s:o}", "title",
        visible        ? s->name
        : a->have_song ? "Private track"
                       : "",
        "artist", visible ? s->artist : "", "playing", a->playing, "edit", edit, "seek",
        duration ? s->id : "", "duration", duration, "progress", p >= 0 && p <= 1 ? p : 0.0,
        "count", q->n, "from", first, "revision", (int)revision(a), "queue", "controls",
        room_controls(a), "suggestions", "roomId", r->room_id, "roomTitle", r->settings.title,
        "listeners", room_peer_count(a), "participants", participants_json(r), "settings",
        settings_json(&r->settings));
    if (!obj) return false;
    json_t *suggestions = json_object_get(obj, "suggestions");
    for (int j = 0; j < r->pending; j++) {
        if (json_array_append_new(suggestions, json_string(r->requests[j].id))) {
            json_decref(obj);
            return false;
        }
    }
    json_t *queue = json_object_get(obj, "queue");
    for (int j = first; j < q->n && j < first + ROWS; j++) {
        const struct song *song = &q->songs[j];
        bool show = edit || public_song(song);
        if (json_array_append_new(queue,
                                  json_pack("{s:s,s:s}", "title", show ? song->name : "Private track",
                                            "artist", show ? song->artist : ""))) {
            json_decref(obj);
            return false;
        }
    }
    char text[14000];
    size_t n = json_dumpb(obj, text, sizeof text, JSON_COMPACT);
    json_decref(obj);
    if (!n || n >= sizeof text) return false;
    text[n] = 0;
    return respond(a, i, 200, text);
}

static bool number(const char *s, unsigned *out) {
    if (!s || !*s) return false;
    unsigned n = 0;
    while (*s) {
        if (*s < '0' || *s > '9' || n > 100000000u) return false;
        n = 10 * n + (unsigned)(*s++ - '0');
    }
    *out = n;
    return true;
}

static bool field(const char **target, const char *value) {
    if (*target || !*value) return false;
    *target = value;
    return true;
}

static struct peer_entry *add_peer(struct app *a, uint32_t addr, const char *name_raw,
                                   const char *session_token) {
    struct room *r = a->room;
    int slot = -1;
    for (int i = 0; i < ROOM_PEER_MAX; i++) {
        if (!r->peers[i].info.active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return NULL;
    char pid[33];
    if (!random_hex(pid, 16)) return NULL;
    struct peer_entry *p = &r->peers[slot];
    memset(p, 0, sizeof *p);
    COPY(p->info.peer_id, pid);
    char fallback[32];
    snprintf(fallback, sizeof fallback, "Guest %d", ++r->peer_seq);
    sanitize_label(name_raw, p->info.name, sizeof p->info.name, fallback);
    p->info.addr = addr;
    p->info.joined_at = p->info.last_seen = now_epoch();
    p->info.active = true;
    p->info.is_host = false;
    COPY(p->session_token, session_token);
    return p;
}

static bool handle_join(struct app *a, int i, const char *key, const char *peer_name,
                        const char *body, size_t body_len) {
    struct room *r = a->room;
    if (is_banned(r, r->clients[i].peer, NULL)) return respond(a, i, 403, "{}");
    json_t *j = NULL;
    if (body && body_len > 0) j = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
    const char *name = peer_name;
    if (!name && j) name = json_string_value(json_object_get(j, "name"));
    const char *use_key = key;
    if (!use_key && j) use_key = json_string_value(json_object_get(j, "token"));

    bool ok_legacy = !r->claimed && matches(r->invitation, use_key);
    struct join_token *matched_tok = NULL;
    if (!ok_legacy && use_key) {
        int64_t now = now_epoch();
        for (int t = 0; t < ROOM_TOKEN_MAX; t++) {
            if (r->tokens[t].active && r->tokens[t].uses < r->tokens[t].max_uses &&
                now < r->tokens[t].expires_at && matches(r->tokens[t].token, use_key)) {
                matched_tok = &r->tokens[t];
                break;
            }
        }
    }
    if (!ok_legacy && !matched_tok) {
        json_decref(j);
        return respond(a, i, 403, "{}");
    }
    if (room_peer_count(a) >= r->settings.max_listeners) {
        json_decref(j);
        return respond(a, i, 429, "{\"error\":\"room_full\"}");
    }
    char session[65];
    if (ok_legacy) {
        COPY(session, r->token);
    } else if (!random_key(session)) {
        json_decref(j);
        return respond(a, i, 500, "{}");
    }
    struct peer_entry *pe = add_peer(a, r->clients[i].peer, name, session);
    json_decref(j);
    if (!pe) return respond(a, i, 429, "{}");
    if (ok_legacy) {
        r->peer = r->clients[i].peer;
        r->claimed = true;
        memset(r->invitation, 0, sizeof r->invitation);
        memset(r->url, 0, sizeof r->url);
    } else {
        matched_tok->uses++;
        if (matched_tok->uses >= matched_tok->max_uses) matched_tok->active = false;
        r->claimed = true;
    }
    changed(a);
    char response[256];
    snprintf(response, sizeof response, "{\"key\":\"%s\",\"peerId\":\"%s\",\"roomId\":\"%s\"}",
             pe->session_token, pe->info.peer_id, r->room_id);
    return respond(a, i, 200, response);
}

static bool handle_settings_post(struct app *a, int i, const char *body, size_t body_len) {
    if (!body || !body_len) return respond(a, i, 400, "{}");
    json_t *j = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
    if (!j || !json_is_object(j)) {
        json_decref(j);
        return respond(a, i, 400, "{}");
    }
    struct room_settings next = a->room->settings;
    json_t *v;
    if ((v = json_object_get(j, "title")) && json_is_string(v))
        COPY(next.title, json_string_value(v));
    if ((v = json_object_get(j, "maxListeners")) && json_is_integer(v))
        next.max_listeners = (int)json_integer_value(v);
    if ((v = json_object_get(j, "allowRequests")) && json_is_boolean(v))
        next.allow_requests = json_is_true(v);
    if ((v = json_object_get(j, "autoApprove")) && json_is_boolean(v))
        next.auto_approve = json_is_true(v);
    if ((v = json_object_get(j, "requireApproval")) && json_is_boolean(v))
        next.require_approval = json_is_true(v);
    if ((v = json_object_get(j, "private")) && json_is_boolean(v))
        next.is_private = json_is_true(v);
    if ((v = json_object_get(j, "unlisted")) && json_is_boolean(v))
        next.unlisted = json_is_true(v);
    json_decref(j);
    if (!room_set_settings(a, &next)) return respond(a, i, 400, "{}");
    json_t *out = settings_json(&a->room->settings);
    char text[512];
    size_t n = out ? json_dumpb(out, text, sizeof text - 1, JSON_COMPACT) : 0;
    json_decref(out);
    if (!n) return false;
    text[n] = 0;
    return respond(a, i, 200, text);
}

static bool handle_token_post(struct app *a, int i, const char *body, size_t body_len) {
    int ttl = 3600, max_uses = 1;
    if (body && body_len > 0) {
        json_t *j = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
        if (j && json_is_object(j)) {
            json_t *v = json_object_get(j, "ttl");
            if (json_is_integer(v)) ttl = (int)json_integer_value(v);
            v = json_object_get(j, "maxUses");
            if (json_is_integer(v)) max_uses = (int)json_integer_value(v);
        }
        json_decref(j);
    }
    char tok[65], pear_uri[512], cider_uri[512];
    if (!room_mint_token(a, ttl, max_uses, tok)) return respond(a, i, 400, "{}");
    if (!room_format_invite(a, false, tok, pear_uri, sizeof pear_uri)) pear_uri[0] = 0;
    if (!room_format_invite(a, true, tok, cider_uri, sizeof cider_uri)) cider_uri[0] = 0;
    json_t *out = json_pack("{s:s,s:I,s:s,s:s}", "token", tok, "expiresAt",
                            (json_int_t)(now_epoch() + ttl), "inviteUrl", pear_uri, "ciderUrl",
                            cider_uri);
    char text[1400];
    size_t n = out ? json_dumpb(out, text, sizeof text - 1, JSON_COMPACT) : 0;
    json_decref(out);
    if (!n) return false;
    text[n] = 0;
    return respond(a, i, 200, text);
}

static bool extract_peer_id(const char *hdr_peer, const char *body, size_t body_len,
                            char out[33]) {
    if (hdr_peer && *hdr_peer && strlen(hdr_peer) <= 32) {
        copy_text(out, 33, hdr_peer);
        return true;
    }
    if (!body || !body_len) return false;
    json_t *j = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
    const char *pid = j ? json_string_value(json_object_get(j, "peerId")) : NULL;
    bool ok = pid && *pid && strlen(pid) <= 32;
    if (ok) copy_text(out, 33, pid);
    json_decref(j);
    return ok;
}

// Accept one HTTP/1.1 request per connection. Mutations require a same-origin POST.
static bool request(struct app *a, int i, const char *body, size_t body_len) {
    struct room *r = a->room;
    char *s = r->clients[i].input;
    char *e = strstr(s, "\r\n");
    if (!e) return false;
    *e = 0;
    const char *host = NULL, *origin = NULL, *key = NULL, *site = NULL, *idx = NULL, *rev = NULL,
               *content = NULL, *song = NULL, *auth = NULL, *peer_hdr = NULL, *name_hdr = NULL;
    char *line = e + 2;
    while (*line != '\r') {
        e = strstr(line, "\r\n");
        if (!e) return false;
        *e = 0;
        char *v = strchr(line, ':');
        if (!v || v == line) return false;
        *v++ = 0;
        while (*v == ' ' || *v == '\t')
            v++;
        if (!strcasecmp(line, "Host")) {
            if (!field(&host, v)) return false;
        } else if (!strcasecmp(line, "Origin")) {
            if (!field(&origin, v)) return false;
        } else if (!strcasecmp(line, "Sec-Fetch-Site")) {
            if (!field(&site, v)) return false;
        } else if (!strcasecmp(line, "X-Pear-Key")) {
            if (!field(&key, v)) return false;
        } else if (!strcasecmp(line, "Authorization")) {
            if (!field(&auth, v)) return false;
        } else if (!strcasecmp(line, "X-Pear-Song")) {
            if (!field(&song, v)) return false;
        } else if (!strcasecmp(line, "X-Pear-Index")) {
            if (!field(&idx, v)) return false;
        } else if (!strcasecmp(line, "X-Pear-Revision")) {
            if (!field(&rev, v)) return false;
        } else if (!strcasecmp(line, "X-Pear-Peer")) {
            if (!field(&peer_hdr, v)) return false;
        } else if (!strcasecmp(line, "X-Pear-Name")) {
            if (!field(&name_hdr, v)) return false;
        } else if (!strcasecmp(line, "Transfer-Encoding")) {
            return false;
        } else if (!strcasecmp(line, "Content-Length")) {
            if (!field(&content, v)) return false;
        }
        line = e + 2;
    }
    if (!key && auth && !strncasecmp(auth, "Bearer ", 7)) key = auth + 7;
    if (is_banned(r, r->clients[i].peer, NULL)) return respond(a, i, 403, "{}");
    bool multi = r->settings.max_listeners > 1 || has_active_guest_tokens(r);
    if (!multi && r->claimed && r->clients[i].peer != r->peer) return respond(a, i, 403, "{}");
    if (!host || strcmp(host, r->origin + 7) || (origin && strcmp(origin, r->origin)))
        return respond(a, i, 403, "{}");
    if (!strcmp(s, "GET / HTTP/1.1")) return respond(a, i, 200, page);
    if (site && strcmp(site, "same-origin") && strcmp(site, "none")) return respond(a, i, 403, "{}");
    if (origin && !strcmp(s, "POST /join HTTP/1.1"))
        return handle_join(a, i, key, name_hdr, body, body_len);

    bool is_host_auth = matches(r->host_token, key);
    struct peer_entry *pe = !is_host_auth ? find_peer_by_token(r, key) : NULL;
    if (!is_host_auth && !pe) return respond(a, i, 403, "{}");
    if (pe) {
        if (is_banned(r, r->clients[i].peer, pe->info.peer_id)) return respond(a, i, 403, "{}");
        pe->info.last_seen = now_epoch();
    }

    char *space = strchr(s, ' ');
    if (!space) return false;
    *space = 0;
    char *path = space + 1, *tail = strchr(path, ' ');
    if (!tail || strcmp(tail, " HTTP/1.1")) return false;
    *tail = 0;

    if (!strcmp(s, "GET")) {
        unsigned first = 0;
        if (!strcmp(path, "/state")) return state(a, i, 0);
        if (!strncmp(path, "/state?from=", 12) && number(path + 12, &first) && first < CAP)
            return state(a, i, (int)first);
        if (!strcmp(path, "/settings")) {
            json_t *out = settings_json(&r->settings);
            char text[512];
            size_t n = out ? json_dumpb(out, text, sizeof text - 1, JSON_COMPACT) : 0;
            json_decref(out);
            if (!n) return false;
            text[n] = 0;
            return respond(a, i, 200, text);
        }
        return respond(a, i, 403, "{}");
    }
    if (!origin || strcmp(s, "POST")) return respond(a, i, 403, "{}");

    if (!strcmp(path, "/leave")) {
        if (!pe) return respond(a, i, 403, "{}");
        remove_peer(a, pe, i);
        return respond(a, i, 200, "{\"left\":true}");
    }
    if (!strcmp(path, "/kick")) {
        if (!is_host_auth) return respond(a, i, 403, "{}");
        char pid[33];
        if (!extract_peer_id(peer_hdr, body, body_len, pid)) return respond(a, i, 400, "{}");
        return room_kick(a, pid) ? respond(a, i, 200, "{\"kicked\":true}")
                                 : respond(a, i, 404, "{}");
    }
    if (!strcmp(path, "/ban")) {
        if (!is_host_auth) return respond(a, i, 403, "{}");
        char pid[33];
        if (!extract_peer_id(peer_hdr, body, body_len, pid)) return respond(a, i, 400, "{}");
        return room_ban(a, pid) ? respond(a, i, 200, "{\"banned\":true}")
                                : respond(a, i, 400, "{}");
    }
    if (!strcmp(path, "/settings")) {
        if (!is_host_auth) return respond(a, i, 403, "{}");
        return handle_settings_post(a, i, body, body_len);
    }
    if (!strcmp(path, "/token")) {
        if (!is_host_auth) return respond(a, i, 403, "{}");
        return handle_token_post(a, i, body, body_len);
    }
    if (!strcmp(path, "/suggest")) return suggest(a, i, song);
    if (!r->controls && !is_host_auth) return respond(a, i, 403, "{}");
    enum action act;
    if (!strcmp(path, "/toggle")) act = PLAY;
    else if (!strcmp(path, "/next")) act = NEXT;
    else if (!strcmp(path, "/previous")) act = PREV;
    else if (!strcmp(path, "/stop")) act = STOP;
    else if (!strcmp(path, "/seek")) act = SEEK;
    else if (r->lan && !is_host_auth) return respond(a, i, 403, "{}");
    else if (!strcmp(path, "/up")) act = MOVE_UP;
    else if (!strcmp(path, "/down")) act = MOVE_DOWN;
    else if (!strcmp(path, "/remove")) act = DEQUEUE;
    else return respond(a, i, 403, "{}");
    unsigned index = 0, expected;
    if (act == MOVE_UP || act == MOVE_DOWN || act == DEQUEUE) {
        if (!number(idx, &index) || !number(rev, &expected) || expected != revision(a) ||
            index >= (unsigned)a->tabs[QUEUE].n)
            return respond(a, i, 409, "{}");
    }
    double value = index;
    if (act == SEEK) {
        int duration = seek_duration(a);
        if (!song || !duration || strcmp(song, a->current.id) || !number(idx, &index) ||
            index >= (unsigned)duration)
            return respond(a, i, 409, "{}");
        value = (double)index / a->duration;
    }
    if (r->lan && act == PLAY && !a->have_song && !a->tabs[QUEUE].n) return respond(a, i, 409, "{}");
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return false;
    int64_t now = t.tv_sec * 1000LL + t.tv_nsec / 1000000;
    if (now - r->last_control < 250) return respond(a, i, 429, "{}");
    r->last_control = now;
    player_action(a, act, value);
    return respond(a, i, 200, "{}");
}

static bool parse_content_length(const char *headers, size_t header_len, size_t *out) {
    *out = 0;
    const char *p = headers, *end = headers + header_len;
    while (p < end) {
        const char *eol = strstr(p, "\r\n");
        if (!eol || eol > end) break;
        if ((size_t)(eol - p) > 15 && !strncasecmp(p, "Content-Length:", 15)) {
            const char *v = p + 15;
            while (v < eol && (*v == ' ' || *v == '\t'))
                v++;
            unsigned n = 0;
            if (v == eol) return false;
            while (v < eol) {
                if (*v < '0' || *v > '9' || n > 2048u) return false;
                n = n * 10 + (unsigned)(*v++ - '0');
            }
            if (n > 2048u) return false;
            *out = n;
            return true;
        }
        p = eol + 2;
    }
    return true;
}

void room_event(struct app *a, uint64_t tag, int result, bool more) {
    struct room *r = a->room;
    if (!room_active(a)) {
        if (tag == ACCEPT && result >= 0) close(result);
        return;
    }
    if (tag == EXPIRE) {
        room_stop(a);
        COPY(a->status, "Listening room expired");
        return;
    }
    if (tag == ACCEPT) {
        if (result >= 0) {
            int i = 0;
            while (i < CLIENTS && r->clients[i].fd >= 0)
                ++i;
            if (i == CLIENTS || !allowed_peer(r, result, &r->clients[i].peer)) close(result);
            else {
                r->clients[i].fd = result;
                if (!ring_timeout(a->ring, 5000, LIMIT + i, false) ||
                    !ring_recv(a->ring, result, RECV + i))
                    release(a, i);
            }
        }
        if (!more && (result < 0 || !ring_accept(a->ring, r->fd, ACCEPT))) room_stop(a);
        return;
    }
    if (tag < RECV || tag >= LIMIT + CLIENTS) return;
    int i = (int)((tag - RECV) % 8);
    if (i >= CLIENTS || r->clients[i].fd < 0) return;
    struct client *c = &r->clients[i];
    if (tag >= LIMIT || result <= 0) {
        release(a, i);
        return;
    }
    if (tag >= SENT) {
        if ((unsigned)result > c->size - c->sent) {
            release(a, i);
            return;
        }
        c->sent += (unsigned)result;
        if (!send_next(a, i)) release(a, i);
        return;
    }
    if (c->size) return;
    const char *data = ring_data(a->ring);
    if (!data || (unsigned)result >= sizeof c->input - c->used || memchr(data, 0, (size_t)result)) {
        release(a, i);
        return;
    }
    memcpy(c->input + c->used, data, (size_t)result);
    c->used += (unsigned)result;
    c->input[c->used] = 0;
    const char *end = strstr(c->input, "\r\n\r\n");
    if (end) {
        size_t header_len = (size_t)(end - c->input) + 4;
        size_t content_len = 0;
        if (!parse_content_length(c->input, header_len, &content_len)) {
            release(a, i);
            return;
        }
        if (c->used < header_len + content_len) {
            if (!more && !ring_recv(a->ring, c->fd, tag)) release(a, i);
            return;
        }
        if (c->used != header_len + content_len ||
            !request(a, i, content_len ? c->input + header_len : NULL, content_len))
            release(a, i);
    } else if (!more && !ring_recv(a->ring, c->fd, tag)) release(a, i);
}
