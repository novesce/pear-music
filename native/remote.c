// SPDX-License-Identifier: GPL-3.0-only
// The phone remote and the read-only now listening page. Both are off by
// default and served only while the user has them on, from one private LAN
// address chosen in Pear (rpc.c owns that socket). Reading the now listening
// page needs nothing; control needs a phone paired with the 6-digit code
// shown in Pear. Pages are static and run under a strict
// Content-Security-Policy.
#include "remote.h"
#include "app.h"
#include "controls.h"
#include "http.h"
#include "panels.h"
#include "plugins.h"
#include "room.h"
#include "rpc.h"
#include <jansson.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <time.h>

static const char security_headers[] =
    "Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'self'; "
    "img-src https://*.mzstatic.com; connect-src 'self'; base-uri 'none'; form-action 'none'; "
    "frame-ancestors 'none'\r\n"
    "Referrer-Policy: no-referrer\r\n"
    "X-Frame-Options: DENY\r\n"
    "Cross-Origin-Resource-Policy: same-origin\r\n";

static const char css[] =
    "*{box-sizing:border-box}html{color-scheme:dark}"
    "body{margin:0;min-height:100vh;background:linear-gradient(160deg,#1b3029,#12141e 58%,#302039);"
    "color:#fafaff;font:16px system-ui,sans-serif;-webkit-tap-highlight-color:transparent}"
    "main{max-width:460px;margin:0 auto;padding:max(22px,env(safe-area-inset-top)) 22px 32px;"
    "display:flex;flex-direction:column;align-items:center;text-align:center}"
    "header{align-self:stretch;color:#dafa67;font-weight:700;letter-spacing:2px;font-size:13px;"
    "text-align:left;margin-bottom:20px}"
    "section{width:100%;display:flex;flex-direction:column;align-items:center}[hidden]{display:none!important}"
    "#resume{padding:14px;color:#dafa67;font-weight:600;text-underline-offset:4px}"
    ".cover{width:min(78vw,340px);aspect-ratio:1;border-radius:18px;background:#ffffff12;overflow:hidden;"
    "box-shadow:0 18px 50px #0008}.cover img{width:100%;height:100%;object-fit:cover;display:block}"
    "h1{font-size:24px;line-height:1.2;margin:22px 0 6px;letter-spacing:-.3px;overflow-wrap:anywhere}"
    ".sub{color:#bfc3cb;margin:0 0 18px;overflow-wrap:anywhere;min-height:1.2em}"
    "input[type=range]{width:100%;accent-color:#dafa67;margin:0;height:30px}"
    ".times{display:flex;justify-content:space-between;width:100%;color:#9aa0aa;font-size:13px;"
    "font-variant-numeric:tabular-nums;margin-bottom:14px;min-height:1.2em}"
    ".controls{display:flex;align-items:center;justify-content:center;gap:24px;margin:4px 0 24px}"
    "button{cursor:pointer;border:0;color:inherit;background:#ffffff17;border-radius:50%;width:60px;"
    "height:60px;display:grid;place-items:center;font:inherit;padding:0}"
    "button svg{width:28px;height:28px;fill:currentColor}"
    "button.main{width:78px;height:78px;background:#dafa67;color:#151817}button.main svg{width:36px;height:36px}"
    "button:active{transform:scale(.94)}"
    "button:focus-visible,input:focus-visible{outline:2px solid #dafa67;outline-offset:3px}"
    ".volume{display:flex;align-items:center;gap:12px;width:100%;color:#bfc3cb}"
    ".volume svg{width:22px;height:22px;fill:currentColor;flex:none}"
    ".status{min-height:22px;color:#bfc3cb;font-size:14px}"
    ".pair{margin-top:10vh}.pair p{color:#bfc3cb;margin:0}"
    ".pair input{width:100%;font:600 32px/1 ui-monospace,monospace;letter-spacing:10px;text-align:center;"
    "padding:14px;background:#10141b;color:inherit;border:1px solid #ffffff33;border-radius:14px;margin:22px 0 14px}"
    ".pair form{width:100%}.pair button{width:100%;height:52px;border-radius:14px;background:#dafa67;"
    "color:#151817;font-weight:700;margin-bottom:14px}"
    ".bar{width:100%;height:6px;border-radius:3px;background:#ffffff1f;overflow:hidden;margin:4px 0 6px}"
    ".bar div{height:100%;width:0;background:#dafa67}"
    ".label{color:#dafa67;font-weight:600;font-size:14px;margin:0 0 18px;letter-spacing:.5px}";

static const char remote_html[] =
    "<!doctype html><html lang=en><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1,viewport-fit=cover'>"
    "<title>Pear remote</title><link rel=stylesheet href=/pear.css>"
    "<main><header>PEAR MUSIC</header>"
    "<section id=pair class=pair hidden><h1>Pair this phone</h1>"
    "<p>Enter the pairing code shown in Pear under Remote control.</p>"
    "<form id=pairing><input id=code inputmode=numeric autocomplete=one-time-code maxlength=7 "
    "aria-label='Pairing code' placeholder=000000 required><button type=submit>Pair</button></form>"
    "<p id=pairmsg class=status role=status></p></section>"
    "<section id=player hidden><div class=cover><img id=art alt='' hidden></div>"
    "<h1 id=title>Nothing playing</h1><p id=sub class=sub></p>"
    "<input type=range id=seek min=0 max=0 value=0 step=1 aria-label='Position in song'>"
    "<div class=times><span id=pos>0:00</span><span id=dur>0:00</span></div>"
    "<div class=controls>"
    "<button id=previous aria-label='Previous song'><svg viewBox='0 0 24 24'>"
    "<path d='M6 5h2v14H6zM9.5 12 19 5v14z'/></svg></button>"
    "<button id=toggle class=main aria-label=Play><svg viewBox='0 0 24 24'>"
    "<path id=glyph d='M8 5v14l11-7z'/></svg></button>"
    "<button id=next aria-label='Next song'><svg viewBox='0 0 24 24'>"
    "<path d='M16 5h2v14h-2zM14.5 12 5 19V5z'/></svg></button></div>"
    "<label class=volume><svg viewBox='0 0 24 24' aria-hidden=true><path d='M4 9v6h4l5 5V4L8 9z'/></svg>"
    "<input type=range id=volume min=0 max=100 step=1 aria-label=Volume></label>"
    "<a id=resume hidden rel=noreferrer>Continue in Pear on this device</a>"
    "<p id=msg class=status role=status></p></section></main>"
    "<script src=/remote.js></script></html>";

static const char remote_js[] =
    "'use strict';const $=id=>document.getElementById(id);"
    "let key='',busy=false,seeking=false;try{key=sessionStorage.getItem('pear-remote')||''}catch{}"
    "const time=s=>{s=Math.max(0,Math.floor(s||0));return Math.floor(s/60)+':'+String(s%60).padStart(2,'0')};"
    "function view(paired){$('pair').hidden=paired;$('player').hidden=!paired}"
    "function unpair(){key='';try{sessionStorage.removeItem('pear-remote')}catch{}view(false)}"
    "async function call(path,body){const init={method:body?'POST':'GET',cache:'no-store',"
    "headers:{'X-Pear-Key':key},redirect:'error'};if(body){init.headers['Content-Type']='application/json';"
    "init.body=JSON.stringify(body)}const r=await fetch(path,init);"
    "if(r.status===401){unpair();throw Error('unpaired')}"
    "if(!r.ok)throw Error(r.status===429?'busy':'failed');return r.json()}"
    "function paint(s){$('title').textContent=s.title||'Nothing playing';"
    "$('sub').textContent=[s.artist,s.album].filter(Boolean).join(' \\u00b7 ');"
    "const art=$('art');if(s.art){if(art.getAttribute('src')!==s.art)art.src=s.art;art.hidden=false}"
    "else art.hidden=true;$('toggle').setAttribute('aria-label',s.playing?'Pause':'Play');"
    "$('glyph').setAttribute('d',s.playing?'M7 5h4v14H7zm6 0h4v14h-4z':'M8 5v14l11-7z');"
    "const resume=$('resume');resume.hidden=!s.resume;"
    "if(s.resume){resume.href=s.resume;resume.textContent='Continue in Pear here at '+time(s.position)}"
    "else resume.removeAttribute('href');"
    "const seek=$('seek');seek.disabled=!s.duration;if(!seeking){seek.max=Math.floor(s.duration||0);"
    "seek.value=Math.floor(s.position||0);$('pos').textContent=time(s.position)}"
    "$('dur').textContent=time(s.duration);"
    "if(document.activeElement!==$('volume'))$('volume').value=Math.round((s.volume||0)*100)}"
    "async function refresh(){if(!key||busy)return;busy=true;try{paint(await call('/state'));"
    "$('msg').textContent=''}catch(e){if(e.message!=='unpaired')$('msg').textContent='Pear is not reachable.'}"
    "finally{busy=false}}"
    "async function act(path,body){try{await call(path,body||{})}catch(e){if(e.message==='busy')"
    "$('msg').textContent='Too many taps. Wait a moment.'}refresh()}"
    "$('pairing').onsubmit=async e=>{e.preventDefault();const code=$('code').value.replace(/\\D/g,'');"
    "if(code.length!==6){$('pairmsg').textContent='The code has 6 digits.';return}"
    "try{const r=await fetch('/pair',{method:'POST',cache:'no-store',redirect:'error',"
    "headers:{'Content-Type':'application/json'},body:JSON.stringify({code})});"
    "if(r.ok){key=(await r.json()).key;try{sessionStorage.setItem('pear-remote',key)}catch{}$('code').value='';"
    "$('pairmsg').textContent='';view(true);refresh();return}"
    "$('pairmsg').textContent=r.status===429?'Too many tries. Wait a minute and try again.':"
    "r.status===409?'Pear has too many paired phones. Forget them in Pear first.':"
    "'That code did not match. Check Pear for the current code.'}"
    "catch{$('pairmsg').textContent='Pear is not reachable.'}};"
    "$('previous').onclick=()=>act('/previous');$('next').onclick=()=>act('/next');"
    "$('toggle').onclick=()=>act('/toggle');"
    "$('seek').oninput=()=>{seeking=true;$('pos').textContent=time(+$('seek').value)};"
    "$('seek').onchange=()=>{seeking=false;act('/seek',{position:+$('seek').value})};"
    "$('volume').onchange=()=>act('/volume',{volume:$('volume').value/100});"
    "view(!!key);refresh();setInterval(()=>{if(!document.hidden)refresh()},1000);";

static const char listen_html[] =
    "<!doctype html><html lang=en><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1,viewport-fit=cover'>"
    "<title>Now listening \xc2\xb7 Pear</title><link rel=stylesheet href=/pear.css>"
    "<main><header>PEAR MUSIC</header><p id=state class=label>Now listening</p>"
    "<div class=cover><img id=art alt='' hidden></div>"
    "<h1 id=title>Nothing playing</h1><p id=sub class=sub></p>"
    "<div class=bar id=bar role=progressbar aria-label='Song progress' aria-valuemin=0><div id=fill></div></div>"
    "<div class=times><span id=pos></span><span id=dur></span></div></main>"
    "<script src=/listen.js></script></html>";

static const char listen_js[] =
    "'use strict';const $=id=>document.getElementById(id);let last=null,at=0;"
    "const time=s=>{s=Math.max(0,Math.floor(s||0));return Math.floor(s/60)+':'+String(s%60).padStart(2,'0')};"
    "function paint(){if(!last)return;const s=last,d=s.duration||0,"
    "pos=Math.min(d,(s.position||0)+(s.playing?(Date.now()-at)/1000:0));"
    "$('state').textContent=s.title?(s.playing?'Now listening':'Paused'):'Nothing playing right now';"
    "$('title').textContent=s.title||'Nothing playing';"
    "$('sub').textContent=[s.artist,s.album].filter(Boolean).join(' \\u00b7 ');"
    "const art=$('art');if(s.art){if(art.getAttribute('src')!==s.art)art.src=s.art;art.hidden=false}"
    "else art.hidden=true;$('fill').style.width=(d?Math.min(100,pos/d*100):0)+'%';"
    "$('bar').setAttribute('aria-valuemax',Math.floor(d));$('bar').setAttribute('aria-valuenow',Math.floor(pos));"
    "$('pos').textContent=d?time(pos):'';$('dur').textContent=d?time(d):''}"
    "async function refresh(){try{const r=await fetch('/now.json',{cache:'no-store'});"
    "if(r.ok){last=await r.json();at=Date.now();paint()}}catch{}}"
    "refresh();setInterval(()=>{if(!document.hidden)refresh()},3000);setInterval(paint,500);";

static void hex(const unsigned char *raw, size_t n, char *out) {
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = digits[raw[i] >> 4];
        out[2 * i + 1] = digits[raw[i] & 15];
    }
    out[2 * n] = 0;
}

static int64_t clock_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

void remote_reset(struct remote *rm, const char *ip, uint16_t port) {
    unsigned revision = rm->revision;
    OPENSSL_cleanse(rm, sizeof *rm); // forget every phone key
    rm->revision = revision + 1;
    if (!ip || !*ip || !port) return;
    COPY(rm->ip, ip);
    rm->port = port;
    snprintf(rm->origin, sizeof rm->origin, "https://%s:%u", ip, port);
}

bool remote_new_code(struct remote *rm, int64_t now_ms) {
    rm->revision++;
    char next[8];
    // Uniform over 000000-999999: skip the top of the range that would skew it.
    uint32_t v;
    do {
        if (RAND_bytes((unsigned char *)&v, sizeof v) != 1) {
            rm->code[0] = 0;
            return false;
        }
        snprintf(next, sizeof next, "%06u", v % 1000000u);
    } while (v >= 4294000000u || !strcmp(next, rm->code));
    COPY(rm->code, next);
    rm->expires_ms = now_ms + REMOTE_CODE_MS;
    rm->failures = 0;
    return true;
}

void remote_expire(struct remote *rm, int64_t now_ms) {
    if (rm->code[0] && now_ms >= rm->expires_ms) {
        OPENSSL_cleanse(rm->code, sizeof rm->code);
        rm->revision++;
    }
    for (int i = 0; i < REMOTE_PHONES; ++i) {
        struct remote_phone *ph = &rm->phones[i];
        if (ph->used && now_ms - ph->last_ms >= REMOTE_IDLE_MS) {
            OPENSSL_cleanse(ph, sizeof *ph);
            rm->revision++;
        }
    }
}

int remote_pair(struct remote *rm, const char *code, uint32_t addr, int64_t now_ms, char key[65]) {
    key[0] = 0;
    remote_expire(rm, now_ms);
    if (!rm->control || !rm->code[0]) return 404;
    if (!rm->window_failures || now_ms - rm->window_ms >= 60000) {
        rm->window_ms = now_ms;
        rm->window_failures = 0;
    }
    // While locked even the right code fails, so guesses learn nothing.
    if (rm->window_failures >= REMOTE_TRIES) return 429;
    char digits[8] = {0};
    size_t n = 0;
    for (const char *p = code ? code : ""; *p && n < 7; p++) {
        if (*p >= '0' && *p <= '9')
            digits[n++] = *p;
        else if (*p != ' ' && *p != '-')
            n = 7;
    }
    if (n != 6 || CRYPTO_memcmp(digits, rm->code, 6)) {
        rm->window_failures++;
        if (++rm->failures >= REMOTE_CODE_TRIES) {
            remote_new_code(rm, now_ms);
            COPY(rm->notice, "Pairing code changed after wrong tries");
        }
        return 403;
    }
    int slot = -1;
    for (int i = 0; i < REMOTE_PHONES && slot < 0; i++)
        if (!rm->phones[i].used) slot = i;
    if (slot < 0) return 409;
    unsigned char raw[32];
    if (RAND_bytes(raw, sizeof raw) != 1) return 500;
    struct remote_phone *ph = &rm->phones[slot];
    hex(raw, sizeof raw, ph->key);
    OPENSSL_cleanse(raw, sizeof raw);
    ph->used = true;
    ph->addr = addr;
    ph->last_ms = now_ms;
    memcpy(key, ph->key, 65);
    // One code pairs one phone; the next phone needs the next code.
    remote_new_code(rm, now_ms);
    COPY(rm->notice, "A phone paired with Pear");
    return 200;
}

bool remote_key_ok(struct remote *rm, const char *key, uint32_t peer, int64_t now_ms) {
    remote_expire(rm, now_ms);
    if (!rm->control || !key || strlen(key) != 64) return false;
    for (int i = 0; i < REMOTE_PHONES; i++)
        if (rm->phones[i].used && rm->phones[i].addr == peer && !CRYPTO_memcmp(key, rm->phones[i].key, 64)) {
            rm->phones[i].last_ms = now_ms;
            return true;
        }
    return false;
}

int remote_phone_count(const struct remote *rm) {
    int n = 0;
    for (int i = 0; rm && i < REMOTE_PHONES; i++)
        n += rm->phones[i].used;
    return n;
}

void remote_forget(struct remote *rm) {
    OPENSSL_cleanse(rm->phones, sizeof rm->phones);
    rm->revision++;
}

// Apple artwork only, sized for a phone. The page's CSP allows no other images.
void remote_art_url(const char *art, char *out, size_t cap) {
    if (!cap) return;
    out[0] = 0;
    if (!art || strncmp(art, "https://", 8)) return;
    const char *host = art + 8, *path = strchr(host, '/');
    size_t hl = path ? (size_t)(path - host) : 0;
    if (!path || hl < 14 || strncmp(path - 13, ".mzstatic.com", 13) ||
        strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != hl)
        return;
    size_t n = strlen(art);
    if (n + 16 >= cap || strpbrk(path, "\"'<>\\ ")) return;
    memcpy(out, art, n + 1);
    char *tail = strrchr(out, '/');
    if (tail && (strstr(tail, "{w}") || strstr(tail, "bb."))) strcpy(tail, "/600x600bb.jpg");
}

static json_t *song_json(const struct app *a, bool control) {
    bool on = a && a->have_song;
    char art[800];
    remote_art_url(on ? a->current.art : "", art, sizeof art);
    json_t *o = json_pack("{s:s,s:s,s:s,s:s,s:b,s:f,s:f}", "title", on ? a->current.name : "", "artist",
                          on ? a->current.artist : "", "album", on ? a->current.album : "", "art", art,
                          "playing", on && a->playing, "position", on ? a->position : 0.0, "duration",
                          on && a->duration > 0 ? a->duration : 0.0);
    if (o && control)
        json_object_update_new(o, json_pack("{s:f,s:b,s:i}", "volume", a ? a->volume : 0.0, "shuffle",
                                            a && a->shuffle, "repeat", a ? (int)a->repeat : 0));
    // Only a paired controller sees a resume link. Pausing first makes
    // the position stable and prevents a failed transfer from stopping audio.
    if (o && control && on && a->remote && !a->playing && !a->pending &&
        !a->current.path && !a->current.video && a->duration > 0 &&
        a->position >= 0 && a->position < a->duration && a->position < 86400) {
        const char *id = a->current.id;
        if (*id && *id != '0' && strlen(id) <= 19 && strspn(id, "0123456789") == strlen(id)) {
            char uri[64];
            snprintf(uri, sizeof uri, "pear://resume/%.19s?at=%u", id, (unsigned)a->position);
            json_object_set_new(o, "resume", json_string(uri));
        }
    }
    return o;
}

static bool reply(struct remote_response *out, int status, const char *ctype, const char *body) {
    out->status = status;
    out->ctype = ctype;
    out->body = body;
    out->len = strlen(body);
    return true;
}

static bool reply_json(struct remote_response *out, int status, json_t *obj, char *buf, size_t cap) {
    size_t n = obj ? json_dumpb(obj, buf, cap ? cap - 1 : 0, JSON_COMPACT) : 0;
    json_decref(obj);
    if (!n || n >= cap) return reply(out, 500, "application/json", "{\"error\":\"internal\"}");
    buf[n] = 0;
    return reply(out, status, "application/json", buf);
}

static const char *const json_mime = "application/json";

static bool pair(struct remote *rm, const struct http_request *req, uint32_t peer, int64_t now,
                 char *buf, size_t cap, struct remote_response *out) {
    json_t *j = json_loadb(req->body ? req->body : "", req->body_len, JSON_REJECT_DUPLICATES, NULL);
    char key[65];
    int st = remote_pair(rm, json_string_value(json_object_get(j, "code")), peer, now, key);
    json_decref(j);
    if (st == 200) {
        reply_json(out, 200, json_pack("{s:s}", "key", key), buf, cap);
        OPENSSL_cleanse(key, sizeof key);
        return true;
    }
    return reply(out, st, json_mime,
          st == 429 ? "{\"error\":\"too_many_tries\"}" : st == 409 ? "{\"error\":\"too_many_phones\"}"
                                                                   : "{\"error\":\"wrong_code\"}");
}

static bool control(struct app *a, const char *path, const struct http_request *req,
                    struct remote_response *out) {
    json_t *j = req->body_len ? json_loadb(req->body, req->body_len, JSON_REJECT_DUPLICATES, NULL) : NULL;
    bool idle = !a->have_song && !a->tabs[QUEUE].n;
    const char *done = "{\"ok\":true}";
    if (!strcmp(path, "/toggle") || !strcmp(path, "/play")) {
        if (idle) reply(out, 409, json_mime, "{\"error\":\"nothing_to_play\"}");
        else {
            if (path[1] == 't' || !a->playing) player_action(a, PLAY, 0);
            reply(out, 200, json_mime, done);
        }
    } else if (!strcmp(path, "/pause")) {
        if (a->playing) player_action(a, PLAY, 0);
        reply(out, 200, json_mime, done);
    } else if (!strcmp(path, "/next") || !strcmp(path, "/previous")) {
        player_action(a, path[1] == 'n' ? NEXT : PREV, 0);
        reply(out, 200, json_mime, done);
    } else if (!strcmp(path, "/seek")) {
        json_t *v = json_object_get(j, "position");
        if (!json_is_number(v) || !a->have_song || a->duration <= 0)
            reply(out, 409, json_mime, "{\"error\":\"cannot_seek\"}");
        else {
            double s = json_number_value(v);
            s = s < 0 ? 0 : s > a->duration ? a->duration : s;
            player_action(a, SEEK, s / a->duration);
            reply(out, 200, json_mime, done);
        }
    } else { // /volume
        json_t *v = json_object_get(j, "volume");
        double vol = json_is_number(v) ? json_number_value(v) : -1;
        if (vol < 0 || vol > 1)
            reply(out, 400, json_mime, "{\"error\":\"invalid_volume\"}");
        else {
            player_action(a, VOLUME, vol);
            reply(out, 200, json_mime, done);
        }
    }
    json_decref(j);
    return true;
}

static bool is_action(const char *p) {
    static const char *const names[] = {"/play", "/pause", "/toggle", "/next", "/previous", "/seek", "/volume"};
    for (size_t i = 0; i < LEN(names); i++)
        if (!strcmp(p, names[i])) return true;
    return false;
}

static bool handle(struct app *a, struct remote *rm, const struct http_request *req,
                   uint32_t peer, int64_t now, char *buf, size_t cap, struct remote_response *out) {
    // DNS rebinding and other sites' pages: only Pear's own address and origin.
    if (!rm || !rm->port || !http_exact_host(req->host, rm->ip, rm->port) ||
        (req->origin[0] && !http_exact_origin(req->origin, rm->ip, rm->port)))
        return reply(out, 403, json_mime, "{\"error\":\"forbidden\"}");
    const char *path = req->path;
    bool get = !strcmp(req->method, "GET"), post = !strcmp(req->method, "POST");
    if (get) {
        if (!strcmp(path, "/") && rm->control) return reply(out, 200, "text/html; charset=utf-8", remote_html);
        if ((!strcmp(path, "/") || !strcmp(path, "/now")) && rm->listening)
            return reply(out, 200, "text/html; charset=utf-8", listen_html);
        if (!strcmp(path, "/pear.css") && (rm->control || rm->listening))
            return reply(out, 200, "text/css; charset=utf-8", css);
        if (!strcmp(path, "/remote.js") && rm->control)
            return reply(out, 200, "text/javascript; charset=utf-8", remote_js);
        if (!strcmp(path, "/listen.js") && rm->listening)
            return reply(out, 200, "text/javascript; charset=utf-8", listen_js);
    }
    if (http_cross_site(req->fetch_site)) return reply(out, 403, json_mime, "{\"error\":\"forbidden\"}");
    if (!strcmp(path, "/now.json") && rm->listening) {
        if (!get) return reply(out, 405, json_mime, "{\"error\":\"method_not_allowed\"}");
        return reply_json(out, 200, song_json(a, false), buf, cap);
    }
    if (!rm->control) return false;
    bool state = !strcmp(path, "/state"), action = is_action(path);
    if (!state && !action && strcmp(path, "/pair")) return false;
    if ((state && !get) || (!state && !post))
        return reply(out, 405, json_mime, "{\"error\":\"method_not_allowed\"}");
    if (!strcmp(path, "/pair")) {
        if (!a->controls || a->controls->sheet != REMOTE_PANEL)
            return reply(out, 403, json_mime, "{\"error\":\"open_remote_control\"}");
        return pair(rm, req, peer, now, buf, cap, out);
    }
    if (!remote_key_ok(rm, req->key, peer, now))
        return reply(out, 401, json_mime, "{\"error\":\"not_paired\"}");
    if (state) return reply_json(out, 200, song_json(a, true), buf, cap);
    return control(a, path, req, out);
}

void remote_handle(struct app *a, struct remote *rm, const struct http_request *req,
                   uint32_t peer, int64_t now, char *buf, size_t cap, struct remote_response *out) {
    *out = (struct remote_response){.headers = security_headers};
    if (!handle(a, rm, req, peer, now, buf, cap, out))
        reply(out, 404, json_mime, "{\"error\":\"not_found\"}");
}

// Pear's side ---------------------------------------------------------------

static struct remote *demo; // --snapshot only
static int pending;         // 1: phone remote, 2: now listening page

static struct remote *current(const struct app *a) {
    if (demo) return demo;
    return rpc_lan_running(a->rpc) ? rpc_remote(a->rpc) : NULL;
}

bool remote_start(struct app *a, const char *address, bool on_control, bool on_listening) {
    uint32_t addr, mask;
    if ((!on_control && !on_listening) || !a || !address || a->guest || a->native_test || !room_lan_address(address, &addr, &mask)) return false;
    if (!rpc_lan_open(a, address, addr, mask, REMOTE_PORT)) return false;
    struct remote *rm = rpc_remote(a->rpc);
    if (on_control && !remote_new_code(rm, clock_ms())) {
        rpc_lan_close(a);
        return false;
    }
    rm->control = on_control;
    rm->listening = on_listening;
    return true;
}

void remote_set(struct app *a, bool on_control, bool on_listening) {
    struct remote *rm = rpc_lan_running(a->rpc) ? rpc_remote(a->rpc) : NULL;
    if (!rm) return;
    if (!on_control && !on_listening) {
        rpc_lan_close(a); // stop listening on the network at once
        return;
    }
    if (rm->control && !on_control) {
        remote_forget(rm);
        OPENSSL_cleanse(rm->code, sizeof rm->code);
    }
    if (!rm->control && on_control) remote_new_code(rm, clock_ms());
    rm->control = on_control;
    rm->listening = on_listening;
    rm->revision++;
}

void remote_changed(struct app *a) {
    struct remote *rm = current(a);
    if (rm && rm->notice[0]) {
        COPY(a->status, rm->notice);
        rm->notice[0] = 0;
    }
    a->dirty = true;
    struct controls *c = a->controls;
    if (c && c->sheet == REMOTE_PANEL) {
        int top = c->top, cursor = c->cursor;
        open_menu(a, REMOTE_PANEL);
        c->top = top;
        c->cursor = cursor < c->count ? cursor : c->count - 1;
    }
}

void remote_menu(struct app *a, int sheet) {
    struct controls *c = a->controls;
    struct remote *rm = current(a);
    if (sheet == REMOTE_ADDRESS) {
        COPY(c->title, "Choose a network");
        COPY(c->hint, pending == 2 ? "Anyone on this network can see the current song."
                                   : "Choose a trusted network shared with your phone.");
        char list[ROOM_LAN_MAX][16];
        int n = room_addresses(list);
        for (int i = 0; i < n; i++)
            button(a, ICON_RADIO, list[i], REMOTE_PICK, 0);
        if (!n) button(a, ICON_CLOSE, "No private network found", TEXT_ONLY, 0);
        button(a, ICON_LEFT, "Back", OPEN, REMOTE_PANEL);
        return;
    }
    COPY(c->title, "Remote control");
    if (rm)
        COPY(c->hint, "Check the certificate fingerprint on your phone before pairing.");
    else
        COPY(c->hint, "Connect local apps or choose a private network for your phone.");
    bool api = rpc_running(a->rpc);
    option(a, ICON_COMMAND, "AI apps and scripts", api ? "On · this computer only" : "Off", REMOTE_API, 0);
    if (rpc_bridge_running(a->rpc))
        button(a, ICON_LINK, "Copy Claude Code setup command", REMOTE_COPY_MCP, 0);
    else if (api) button(a, ICON_CLOSE, "Stdio bridge unavailable", TEXT_ONLY, 0);
    option(a, ICON_RADIO, "Phone remote", rm && rm->control ? "On" : "Off", REMOTE_TOGGLE, 0);
    if (rm && rm->control) {
        char code[16], phones[24];
        if (rm->code[0]) snprintf(code, sizeof code, "%.3s %.3s", rm->code, rm->code + 3);
        else COPY(code, "Expired");
        option(a, ICON_USER, "Pairing code", code, TEXT_ONLY, 0);
        option(a, ICON_LINK, "Copy phone link", rm->origin, REMOTE_COPY, 0);
        button(a, ICON_RELOAD, "New pairing code", REMOTE_NEW_CODE, 0);
        int n = remote_phone_count(rm);
        snprintf(phones, sizeof phones, "%d paired", n);
        if (n) option(a, ICON_CLOSE, "Forget paired phones", phones, REMOTE_FORGET, 0);
    }
    option(a, ICON_MUSIC, "Share now listening", rm && rm->listening ? "On · everyone on LAN" : "Off · public on LAN",
           REMOTE_LISTEN, 0);
    if (rm && rm->listening) {
        char url[48];
        snprintf(url, sizeof url, "%s/now", rm->origin);
        option(a, ICON_LINK, "Copy listening link", url, REMOTE_COPY, 1);
    }
    if (rm) {
        char half[33];
        snprintf(half, sizeof half, "%.32s", rm->fingerprint);
        option(a, ICON_CHECK, "SHA-256 · first half", half, TEXT_ONLY, 0);
        option(a, ICON_CHECK, "Second half", rm->fingerprint + 32, TEXT_ONLY, 0);
    }
}

static void copy_setup(struct app *a) {
    char exe[PATH_MAX], cmd[PATH_MAX + 96];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    exe[n > 0 ? n : 0] = 0;
    if (n <= 0 || (size_t)n >= sizeof exe - 1 || strpbrk(exe, "'\n\r")) COPY(exe, "pear-native");
    snprintf(cmd, sizeof cmd, "claude mcp add --scope user pear -- '%s' --mcp", exe);
    COPY(a->status, clipboard_copy(a, cmd) ? "Copied. Run it in a terminal to add Pear to Claude Code."
                                           : "Clipboard unavailable");
}

void remote_choose(struct app *a, const struct choice *choice, int index) {
    struct remote *rm = demo ? NULL : current(a);
    struct controls *c = a->controls;
    switch (choice->op) {
    case REMOTE_API: {
        bool on = !rpc_running(a->rpc);
        if (rpc_enable(a, on)) {
            c->view.rpc_enabled = on;
            c->changed = true;
            COPY(a->status, on ? "Control API on for this computer" : "Control API off");
        } else {
            COPY(a->status, on ? "Check port 10767 and data folder permissions."
                               : "Control API unavailable");
        }
        break;
    }
    case REMOTE_TOGGLE:
    case REMOTE_LISTEN: {
        bool phone = choice->op == REMOTE_TOGGLE;
        if (rm) {
            bool now_on = phone ? rm->control : rm->listening;
            remote_set(a, phone ? !now_on : rm->control, phone ? rm->listening : !now_on);
            break;
        }
        pending = phone ? 1 : 2;
        open_menu(a, REMOTE_ADDRESS);
        return;
    }
    case REMOTE_PICK:
        if (!remote_start(a, choice->title, pending != 2, pending == 2))
            COPY(a->status, "Pear could not open a page on this address");
        index = 0;
        break;
    case REMOTE_NEW_CODE:
        if (rm) remote_new_code(rm, clock_ms());
        break;
    case REMOTE_FORGET:
        if (rm) {
            remote_forget(rm);
            remote_new_code(rm, clock_ms());
        }
        COPY(a->status, "Paired phones forgotten");
        break;
    case REMOTE_COPY:
        if (rm) {
            char url[48];
            snprintf(url, sizeof url, "%s%s", rm->origin, choice->argument ? "/now" : "/");
            COPY(a->status, clipboard_copy(a, url) ? "Link copied" : "Clipboard unavailable");
        }
        break;
    case REMOTE_COPY_MCP:
        copy_setup(a);
        break;
    default:
        return;
    }
    int top = c->top;
    open_menu(a, REMOTE_PANEL);
    c->top = top;
    move_choice(a, index);
}

void remote_snapshot(struct app *a) {
    static struct remote shown;
    remote_reset(&shown, "192.168.1.20", REMOTE_PORT);
    shown.control = shown.listening = true;
    COPY(shown.code, "482913");
    COPY(shown.fingerprint, "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF");
    shown.phones[0].used = true;
    demo = &shown;
    open_menu(a, REMOTE_PANEL);
}
