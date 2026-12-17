// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "room.h"
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <jansson.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

// A single controller, independent of Pear's login clients.
// A one-use URL fragment is exchanged for a session key held by the web page.
// The capability does not appear in the HTTP request target or server logs.
enum { ACCEPT = 720, EXPIRE, RECV = 724, SENT = 732, LIMIT = 740, CLIENTS = 4, ROWS = 8 };
struct client {
    int fd;
    uint32_t peer;
    unsigned used, size, sent;
    char input[4097], output[12288];
};
struct room {
    int fd;
    bool claimed, lan, controls;
    uint32_t address, mask, peer;
    char origin[48], invitation[65], token[65], url[128];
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
    // Never send a pasted URL or tracking query across the LAN. The server
    // independently validates IDs and also understands desktop song links.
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

static bool random_key(char *out) {
    unsigned char bytes[32];
    if (getrandom(bytes, sizeof bytes, GRND_NONBLOCK) != sizeof bytes) return false;
    const char *digits = "0123456789abcdef";
    for (size_t i = 0; i < sizeof bytes; i++) {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 15];
    }
    out[64] = 0;
    return true;
}
static bool matches(const char *key, const char *candidate) {
    if (!candidate || strlen(candidate) != 64) return false;
    volatile unsigned difference = 0;
    for (unsigned i = 0; i < 64; i++)
        difference |= (unsigned)(key[i] ^ candidate[i]);
    return difference == 0;
}
bool room_active(const struct app *a) { return a->room && a->room->fd >= 0; }
uint32_t room_revision(const struct app *a) { return a->room ? a->room->changes : 0; }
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
    struct room *r = a->room;
    if (!r) return;
    if (r->fd >= 0) {
        ring_unwatch(a->ring, ACCEPT);
        ring_unwatch(a->ring, EXPIRE);
        close(r->fd);
        for (int i = 0; i < CLIENTS; i++)
            release(a, i);
    }
    // A response for a closed room cannot complete a new room's request.
    uint32_t changes = r->changes;
    int ticket = r->next_ticket;
    memset(r, 0, sizeof *r);
    r->changes = changes;
    r->next_ticket = ticket;
    r->fd = -1;
    changed(a);
}
bool room_lan(const struct app *a) { return room_active(a) && a->room->lan; }
static bool private_ipv4(uint32_t addr) {
    uint32_t n = ntohl(addr);
    return (n >> 24) == 10 || (n >> 20) == 0xac1 || (n >> 16) == 0xc0a8;
}
static int addresses(char list[ROOM_LAN_MAX][16], uint32_t masks[ROOM_LAN_MAX]) {
    struct ifaddrs *first;
    if (getifaddrs(&first)) return 0;
    int n = 0;
    for (const struct ifaddrs *it = first; it && n < ROOM_LAN_MAX; it = it->ifa_next) {
        if (!(it->ifa_flags & IFF_UP) || (it->ifa_flags & (IFF_LOOPBACK | IFF_POINTOPOINT)) ||
            !it->ifa_addr || it->ifa_addr->sa_family != AF_INET || !it->ifa_netmask ||
            it->ifa_netmask->sa_family != AF_INET)
            continue;
        struct in_addr ip = ((struct sockaddr_in *)it->ifa_addr)->sin_addr;
        uint32_t mask = ((struct sockaddr_in *)it->ifa_netmask)->sin_addr.s_addr;
        uint32_t hosts = ~ntohl(mask);
        if (!mask || !hosts || (hosts & (hosts + 1)) || !private_ipv4(ip.s_addr) ||
            !inet_ntop(AF_INET, &ip, list[n], 16))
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
static bool start(struct app *a, const char *address, uint32_t mask) {
    if (room_active(a) || a->guest) return false;
    struct sockaddr_in addr = {.sin_family = AF_INET};
    if (inet_pton(AF_INET, address, &addr.sin_addr) != 1) return false;
    if (!a->room) a->room = take(&a->storage, sizeof(struct room));
    struct room *r = a->room;
    if (!r) return false;
    r->fd = -1;
    for (int i = 0; i < CLIENTS; i++)
        r->clients[i].fd = -1;
    if (!random_key(r->invitation) || !random_key(r->token)) goto error;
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
    snprintf(r->origin, sizeof r->origin, "http://%s:%u", address, ntohs(addr.sin_port));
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
static bool allowed_peer(const struct room *r, int fd, uint32_t *out) {
    struct sockaddr_in from;
    socklen_t len = sizeof from;
    if (getpeername(fd, (struct sockaddr *)&from, &len) || len != sizeof from ||
        from.sin_family != AF_INET)
        return false;
    *out = from.sin_addr.s_addr;
    if (!r->lan) return *out == htonl(INADDR_LOOPBACK);
    return private_ipv4(*out) && ((*out ^ r->address) & r->mask) == 0 &&
           (!r->claimed || *out == r->peer);
}

static bool send_next(struct app *a, int i) {
    struct client *c = &a->room->clients[i];
    unsigned left = c->size - c->sent;
    // The ring copies small writes so a cancelled slot can immediately be reused.
    return left &&
           ring_send(a->ring, c->fd, c->output + c->sent, left > 4096 ? 4096 : left, SENT + i, false);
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
        code, code == 200 ? "OK" : "Denied", body == page ? "text/html" : "application/json", len);
    if (n < 0 || (size_t)n + len > sizeof c->output) return false;
    memcpy(c->output + n, body, len);
    c->size = (unsigned)(n + len);
    ring_unwatch(a->ring, RECV + i);
    return send_next(a, i);
}

// Parse the same subset of Apple links as CatalogLink.Parse. Neither the
// submitted URL nor any guest-provided display text is kept or fetched.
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
    char id[21];
    if (!proposed_id(value, id)) return respond(a, i, 400, "{}");
    for (int j = 0; j < r->pending; ++j)
        if (!strcmp(r->requests[j].id, id)) return respond(a, i, 409, "{}");
    if (r->pending == ROOM_REQUEST_MAX || r->next_ticket == INT_MAX) return respond(a, i, 429, "{}");
    // Guest requests never perform network I/O or run a player action.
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
    // The hash is internal. Return only a monotonic generation, never a path.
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
    const struct song *s = &a->current;
    struct list *q = &a->tabs[QUEUE];
    if (first >= q->n) first = q->n ? (q->n - 1) / ROWS * ROWS : 0;
    double p = a->duration > 0 ? a->position / a->duration : 0;
    bool edit = !room_lan(a) && room_controls(a);
    bool visible = a->have_song && (edit || (a->remote && public_song(s)));
    int duration = room_controls(a) ? seek_duration(a) : 0;
    json_t *obj = json_pack("{s:s,s:s,s:b,s:b,s:s,s:i,s:f,s:i,s:i,s:i,s:[],s:b,s:[]}", "title",
                            visible        ? s->name
                            : a->have_song ? "Private track"
                                           : "",
                            "artist", visible ? s->artist : "", "playing", a->playing, "edit", edit,
                            "seek", duration ? s->id : "", "duration", duration, "progress",
                            p >= 0 && p <= 1 ? p : 0.0, "count", q->n, "from", first, "revision",
                            (int)revision(a), "queue", "controls", room_controls(a), "suggestions");
    if (!obj) return false;
    json_t *suggestions = json_object_get(obj, "suggestions");
    for (int j = 0; j < a->room->pending; j++) {
        if (json_array_append_new(suggestions, json_string(a->room->requests[j].id))) {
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
    char text[11000];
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
// Accept exactly one bodyless HTTP/1.1 request per connection. The page
// itself contains no session data. Mutations require a same-origin POST.
static bool request(struct app *a, int i) {
    struct room *r = a->room;
    char *s = r->clients[i].input;
    char *e = strstr(s, "\r\n");
    if (!e) return false;
    *e = 0;
    const char *host = NULL, *origin = NULL, *key = NULL, *site = NULL, *idx = NULL, *rev = NULL,
               *content = NULL, *song = NULL;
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
        } else if (!strcasecmp(line, "X-Pear-Song")) {
            if (!field(&song, v)) return false;
        } else if (!strcasecmp(line, "X-Pear-Index")) {
            if (!field(&idx, v)) return false;
        } else if (!strcasecmp(line, "X-Pear-Revision")) {
            if (!field(&rev, v)) return false;
        } else if (!strcasecmp(line, "Transfer-Encoding")) return false;
        else if (!strcasecmp(line, "Content-Length") && (!field(&content, v) || strcmp(v, "0")))
            return false;
        line = e + 2;
    }
    // Peer checks also apply to connections accepted just before redemption.
    if (r->claimed && r->clients[i].peer != r->peer) return respond(a, i, 403, "{}");
    if (!host || strcmp(host, r->origin + 7) || (origin && strcmp(origin, r->origin)))
        return respond(a, i, 403, "{}");
    if (!strcmp(s, "GET / HTTP/1.1")) return respond(a, i, 200, page);
    if (site && strcmp(site, "same-origin") && strcmp(site, "none")) return respond(a, i, 403, "{}");
    if (origin && !r->claimed && !strcmp(s, "POST /join HTTP/1.1") && matches(r->invitation, key)) {
        char response[96];
        snprintf(response, sizeof response, "{\"key\":\"%s\"}", r->token);
        r->peer = r->clients[i].peer;
        r->claimed = true;
        memset(r->invitation, 0, sizeof r->invitation);
        memset(r->url, 0, sizeof r->url);
        changed(a);
        return respond(a, i, 200, response);
    }
    if (!r->claimed || !matches(r->token, key)) return respond(a, i, 403, "{}");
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
        return respond(a, i, 403, "{}");
    }
    if (!origin || strcmp(s, "POST")) return respond(a, i, 403, "{}");
    if (!strcmp(path, "/suggest")) return suggest(a, i, song);
    if (!r->controls) return respond(a, i, 403, "{}");
    enum action act;
    if (!strcmp(path, "/toggle")) act = PLAY;
    else if (!strcmp(path, "/next")) act = NEXT;
    else if (!strcmp(path, "/previous")) act = PREV;
    else if (!strcmp(path, "/stop")) act = STOP;
    else if (!strcmp(path, "/seek")) act = SEEK;
    else if (r->lan) return respond(a, i, 403, "{}");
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
        if (end[4] || !request(a, i)) release(a, i);
    } else if (!more && !ring_recv(a->ring, c->fd, tag)) release(a, i);
}
