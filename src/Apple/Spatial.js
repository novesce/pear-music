// SPDX-License-Identifier: GPL-3.0-only
// Preload in Pear's audio-only tab. Apple mixes some songs in Dolby Atmos and
// also publishes a headphone render of each of those mixes: plain stereo AAC
// in the "binaural" renditions of its enhanced HLS stream. Firefox cannot
// decode Atmos itself (E-AC-3), but it can play that render, so this swaps it
// in for MusicKit's ordinary stereo stream whenever a song has one.
//
// Decryption stays inside Firefox's Widevine CDM, with licences Apple issues
// to the signed-in account. This only relabels which key each part of the
// stream uses, in the form MusicKit and Firefox understand:
// - The headphone stream lists a Widevine key per segment group. MusicKit
//   reads the first key of a playlist only, so the others are licensed here,
//   on MusicKit's own MediaKeys, with MusicKit's own licence request.
// - Its init segment leaves the key IDs blank and holds one sample entry per
//   key, each with its own IV. Firefox decrypts with the first entry only, so
//   before a fragment that uses another entry the matching init is appended.
() => {
    if (location.origin !== 'https://music.apple.com' || window !== window.top || window.opener) return;
    if (globalThis.pearSpatial) return;
    // enabled follows Pear's setting. songs holds the catalog IDs that got the
    // headphone mix, for the player's quality label.
    const state = {enabled: true, songs: new Set()};
    Object.defineProperty(globalThis, 'pearSpatial', {value: state});

    const WIDEVINE = /KEYFORMAT="urn:uuid:edef8ba9-79d6-4ace-a3c8-27dcd51d21ed"/i;
    const realFetch = globalThis.fetch;
    const mixes = new Map();     // catalog ID → promise of {rate: playlist URL} or null
    const playlists = new Map(); // headphone playlist URL → stream
    const files = new Map();     // media file URL → stream
    const keys = new Map();      // 'data:;base64,<key ID>' as MusicKit sees it → {stream, uri}
    const inits = new Map();     // first tenc box of an init we built → {stream, entry}
    const streams = [];          // newest last; older ones release their sessions
    let mediaKeys = null;        // the MediaKeys MusicKit created its last session on

    const b64 = bytes => {
        let s = '';
        for (const x of bytes) s += String.fromCharCode(x);
        return btoa(s);
    };
    const unb64 = s => Uint8Array.from(atob(s), c => c.charCodeAt(0));
    const hex = bytes => Array.from(bytes, x => x.toString(16).padStart(2, '0')).join('');
    const strip = url => String(url).split('?')[0];
    const u32 = (b, o) => (b[o] << 24 | b[o + 1] << 16 | b[o + 2] << 8 | b[o + 3]) >>> 0;
    const type = (b, o) => String.fromCharCode(b[o], b[o + 1], b[o + 2], b[o + 3]);
    // Child boxes of b[start, end) as [type, start, end].
    function* boxes(b, start, end) {
        for (let o = start; o + 8 <= end;) {
            let size = u32(b, o);
            if (size === 1) size = o + 16 <= end ? u32(b, o + 12) + u32(b, o + 8) * 2 ** 32 : 0;
            else if (size === 0) size = end - o;
            if (size < 8 || o + size > end) return;
            yield [type(b, o + 4), o, o + size];
            o += size;
        }
    }
    const child = (b, start, end, name) => {
        for (const [t, s, e] of boxes(b, start, end)) if (t === name) return [s, e];
        return null;
    };
    // Every tenc box inside a moov, in sample-entry order.
    function tencs(b, start, end) {
        const found = [];
        for (let o = start; o + 8 <= end - 4; o++)
            if (b[o + 4] === 0x74 && b[o + 5] === 0x65 && b[o + 6] === 0x6e && b[o + 7] === 0x63 && u32(b, o) >= 32)
                found.push(o);
        return found;
    }
    // A Widevine PSSH box names its key either in its v1 key list or in the
    // protobuf's key_id field (tag 0x12, 16 bytes).
    function keyId(box) {
        if (box.length < 32 || type(box, 4) !== 'pssh') return null;
        if (box[8] >= 1 && u32(box, 28) >= 1) return box.slice(32, 48);
        for (let o = 32; o + 18 <= box.length; o++)
            if (box[o] === 0x12 && box[o + 1] === 0x10) return box.slice(o + 2, o + 18);
        return null;
    }

    // Apple's enhanced stream for a song, when it has headphone renditions.
    async function headphoneMix(id) {
        const kit = globalThis.MusicKit?.getInstance?.();
        if (!kit?.api?.music) return null;
        const item = kit.queue?.items?.find?.(i => String(i?.id) === id || String(i?.attributes?.playParams?.id) === id);
        const traits = item?.attributes?.audioTraits;
        if (Array.isArray(traits) && !traits.includes('atmos') && !traits.includes('spatial')) return null;
        const reply = await kit.api.music('/v1/play/assets', {
            id, kind: 'song', includeLicenseUrls: true, hlsEncryption: 'CBC', hlsProfile: 'enhancedHls'});
        const master = reply?.data?.results?.assets?.[0]?.url;
        if (!master) return null;
        const response = await realFetch(master);
        if (!response.ok) return null;
        const lines = (await response.text()).split('\n');
        const pick = {};
        for (let i = 0; i + 1 < lines.length; i++) {
            const line = lines[i];
            if (!line.startsWith('#EXT-X-STREAM-INF') || !/CODECS="mp4a\.40\.[25]"/.test(line)) continue;
            const rate = (line.match(/AUDIO="([^"]+)"/)?.[1] ?? '').match(/-(\d+)-binaural$/)?.[1];
            if (rate && !pick[rate]) pick[rate] = new URL(lines[i + 1].trim(), master).href;
        }
        // Keep the renditions MusicKit can ask for (256 and 64 kbps) whose
        // playlists have the layout handled below; any other song stays stereo.
        const usable = {};
        await Promise.all(['256', '64'].filter(rate => pick[rate]).map(async rate => {
            const reply = await realFetch(pick[rate]);
            const text = reply.ok ? await reply.text() : '';
            if (parse(text)) usable[rate] = {url: pick[rate], text};
        }));
        return Object.keys(usable).length ? usable : null;
    }
    function mixFor(id) {
        if (!mixes.has(id)) {
            // A slow lookup falls back to stereo rather than delay the song.
            const timeout = new Promise(done => setTimeout(done, 5000, null));
            mixes.set(id, Promise.race([headphoneMix(id), timeout]).catch(() => null).then(pick => {
                if (!pick) mixes.delete(id);
                return pick;
            }));
            if (mixes.size > 200) mixes.delete(mixes.keys().next().value);
        }
        return mixes.get(id);
    }

    async function webPlayback(response) {
        let body;
        try {
            body = await response.clone().json();
        } catch {
            return response;
        }
        let changed = false;
        for (const song of body?.songList ?? []) {
            const id = String(song?.songId ?? '');
            if (!/^\d+$/.test(id)) continue;
            state.songs.delete(id);
            const pick = state.enabled ? await mixFor(id) : null;
            if (!pick) continue;
            for (const asset of song.assets ?? []) {
                const rate = asset?.flavor?.match(/:(?:ctrp|cbcp)(\d+)$/)?.[1];
                if (!rate || !pick[rate]) continue;
                const {url, text} = pick[rate];
                asset.URL = url;
                if (!playlists.has(strip(url))) playlists.set(strip(url), {song: id, sessions: [], text});
                state.songs.add(id);
                changed = true;
            }
        }
        if (!changed) return response;
        return new Response(JSON.stringify(body), {status: response.status, statusText: response.statusText,
            headers: response.headers});
    }

    // MusicKit's buffer assumes ten-second segments: it finds the segment for a
    // seek as floor(time / 10). Apple's headphone streams use 15-second
    // fragments. So the playlist given to MusicKit lists ten-second slots, at
    // byte offsets no file has, and the fetch for slot n returns every
    // fragment that overlaps [10n, 10n + 10). It names only the first key,
    // in the key-ID form of MusicKit's own streams.
    const SLOT = 2 ** 40, SLOT_SECONDS = 10;
    // The init, the byte range and length of each fragment, and the Widevine
    // keys in order of use, or null for a layout this script doesn't handle.
    function parse(text) {
        const found = {map: null, fragments: [], kids: [], uris: [], seconds: 0};
        let length = 0;
        for (const line of text.split('\n')) {
            const tag = line.match(/^#EXT-X-MAP:URI="([^"]+)",BYTERANGE="\d+@0"/);
            if (tag) found.map = {line: line.trim(), uri: tag[1]};
            const duration = line.match(/^#EXTINF:([\d.]+)/);
            if (duration) length = Number(duration[1]);
            const range = line.match(/^#EXT-X-BYTERANGE:(\d+)@(\d+)/);
            if (range && length > 0) {
                found.fragments.push({size: Number(range[1]), at: Number(range[2]),
                    from: found.seconds, to: found.seconds + length});
                found.seconds += length;
                length = 0;
            }
            if (!line.startsWith('#EXT-X-KEY') || !WIDEVINE.test(line)) continue;
            const uri = line.match(/URI="([^"]+)"/)?.[1] ?? '';
            const kid = uri.startsWith('data:') && keyId(unb64(uri.slice(uri.indexOf(',') + 1)));
            if (!kid || found.uris.includes(uri)) continue;
            found.kids.push(kid);
            found.uris.push(uri);
        }
        return found.map && found.kids.length && found.fragments.length ? found : null;
    }
    function playlist(text, url, stream) {
        const found = parse(text);
        if (!found) return null;
        const {map, seconds} = found;
        Object.assign(stream, {kids: found.kids, uris: found.uris, fragments: found.fragments, cache: new Map()});
        found.kids.forEach((kid, i) => keys.set('data:;base64,' + b64(kid), {stream, uri: found.uris[i]}));
        stream.file = new URL(map.uri, url).href;
        files.set(strip(stream.file), stream);
        const lines = ['#EXTM3U', `#EXT-X-TARGETDURATION:${SLOT_SECONDS}`, '#EXT-X-VERSION:7', '#EXT-X-MEDIA-SEQUENCE:0',
            '#EXT-X-PLAYLIST-TYPE:VOD', '#EXT-X-INDEPENDENT-SEGMENTS',
            `#EXT-X-KEY:METHOD=ISO-23001-7,URI="data:;base64,${b64(stream.kids[0])}"`, map.line];
        for (let slot = 0; slot * SLOT_SECONDS < seconds; slot++) {
            const span = Math.min(SLOT_SECONDS, seconds - slot * SLOT_SECONDS);
            lines.push(`#EXTINF:${span.toFixed(5)},`, `#EXT-X-BYTERANGE:1@${SLOT + slot}`, map.uri);
        }
        lines.push('#EXT-X-ENDLIST', '');
        if (!streams.includes(stream)) streams.push(stream);
        return lines.join('\n');
    }
    // The fragments of one slot, fetched once each while the song plays.
    async function slot(stream, n) {
        const from = n * SLOT_SECONDS, to = from + SLOT_SECONDS;
        const parts = await Promise.all(stream.fragments.map((f, i) => [f, i])
            .filter(([f]) => f.from < to - 0.001 && f.to > from + 0.001)
            .map(([f, i]) => {
                if (!stream.cache.has(i)) {
                    const bytes = realFetch(stream.file, {headers: {Range: `bytes=${f.at}-${f.at + f.size - 1}`}})
                        .then(r => r.ok ? r.arrayBuffer() : Promise.reject(new Error(r.status)))
                        .then(b => new Uint8Array(b));
                    bytes.catch(() => stream.cache.delete(i));
                    stream.cache.set(i, bytes);
                    if (stream.cache.size > 4) stream.cache.delete(stream.cache.keys().next().value);
                }
                return stream.cache.get(i);
            }));
        const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
        parts.reduce((at, p) => (out.set(p, at), at + p.length), 0);
        return out;
    }

    // One init per sample entry: every entry carries that entry's IV and key.
    function splitInit(bytes, stream) {
        const moov = child(bytes, 0, bytes.length, 'moov');
        if (!moov || !stream.kids.length) return null;
        const found = tencs(bytes, moov[0], moov[1]);
        if (!found.length) return null;
        const trex = (() => {
            for (let o = moov[0]; o + 24 <= moov[1]; o++)
                if (type(bytes, o + 4) === 'trex') return u32(bytes, o + 16);
            return 1;
        })();
        stream.entry = Math.max(trex, 1) - 1;
        stream.variants = found.map((at, entry) => {
            const size = u32(bytes, at);
            const box = bytes.slice(at, at + size);
            box.set(stream.kids[Math.min(entry, stream.kids.length - 1)], 16);
            const copy = bytes.slice();
            for (const other of found) if (u32(bytes, other) === size) copy.set(box, other);
            inits.set(hex(box), {stream, entry});
            return copy;
        });
        return stream.variants[0];
    }

    // MusicKit licenses the first key. License the rest on the same MediaKeys,
    // reusing its request with the other key's challenge.
    function release(stream) {
        for (const session of stream.sessions.splice(0)) session.close().catch(() => {});
        stream.target = null;
    }
    function licenseRest(stream, first, request, template) {
        const target = mediaKeys;
        if (!target) return;
        // Keep the previous song's keys for a gapless change; drop older ones.
        for (const older of streams.splice(0, Math.max(streams.indexOf(stream) - 1, 0))) {
            release(older);
            for (const map of [keys, inits, files, playlists])
                for (const [name, value] of map) if (value === older || value.stream === older) map.delete(name);
        }
        if (stream.target !== target) {
            release(stream);
            stream.target = target;
            stream.licensed = new Set();
        }
        stream.licensed.add(first);
        for (const uri of stream.uris) {
            if (stream.licensed.has(uri)) continue;
            stream.licensed.add(uri);
            const session = target.createSession('temporary');
            stream.sessions.push(session);
            session.addEventListener('message', async event => {
                try {
                    const body = {...template, challenge: b64(new Uint8Array(event.message)), uri};
                    const reply = await realFetch(request.url, {method: 'POST', headers: request.headers,
                        credentials: request.credentials, body: JSON.stringify(body)});
                    const answer = await reply.json();
                    if (answer?.license) await session.update(unb64(answer.license));
                } catch {}
            });
            session.generateRequest('cenc', unb64(uri.slice(uri.indexOf(',') + 1))).catch(() => {});
        }
    }

    async function license(input, init) {
        let request, template;
        try {
            request = new Request(input, init);
            template = JSON.parse(await request.clone().text());
        } catch {
            return null;
        }
        const key = keys.get(template?.uri);
        if (!key) return null;
        const first = key.uri;
        template.uri = first;
        const response = await realFetch(new Request(request, {body: JSON.stringify(template)}));
        delete template.challenge;
        delete template.uri;
        try {
            if ((await response.clone().json())?.license) licenseRest(key.stream, first, request, template);
        } catch {}
        return response;
    }

    globalThis.fetch = async function (input, init) {
        const url = strip(input?.url ?? input);
        if (url.endsWith('/acquireWebPlaybackLicense') && keys.size) {
            const response = await license(input, init);
            if (response) return response;
        }
        const stream = playlists.get(url);
        if (stream) {
            // Checked when the song was chosen, so this always parses.
            const text = playlist(stream.text, url, stream);
            if (text !== null) return new Response(text, {headers: {'Content-Type': 'application/vnd.apple.mpegurl'}});
        }
        const file = files.get(url);
        if (file) {
            const range = new Headers(init?.headers ?? input?.headers).get('range') ?? '';
            const n = Number(range.match(/bytes=(\d+)/)?.[1] ?? 0) - SLOT;
            if (n >= 0) return new Response(await slot(file, n), {status: 206, headers: {'Content-Type': 'audio/mp4'}});
            const response = await realFetch.apply(this, arguments);
            const length = Number(response.headers.get('content-length'));
            if (!response.ok || length > 65536) return response;
            const bytes = new Uint8Array(await response.arrayBuffer());
            const patched = bytes.length <= 65536 && splitInit(bytes, file);
            return new Response(patched || bytes,
                {status: response.status, statusText: response.statusText, headers: response.headers});
        }
        const response = await realFetch.apply(this, arguments);
        if (url.endsWith('/WebObjects/MZPlay.woa/wa/webPlayback') && response.ok) return webPlayback(response);
        return response;
    };

    const createSession = MediaKeys.prototype.createSession;
    MediaKeys.prototype.createSession = function () {
        mediaKeys = this;
        return createSession.apply(this, arguments);
    };

    // Switch the init before a fragment that uses another sample entry.
    const appendBuffer = SourceBuffer.prototype.appendBuffer;
    const current = new WeakMap();
    SourceBuffer.prototype.appendBuffer = function (data) {
        try {
            if (inits.size) {
                const bytes = data instanceof ArrayBuffer ? new Uint8Array(data)
                    : new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
                const parts = [];
                let last = 0;
                for (const [name, start, end] of boxes(bytes, 0, bytes.length)) {
                    if (name === 'moov') {
                        const at = tencs(bytes, start, end)[0];
                        const known = at === undefined ? null : inits.get(hex(bytes.subarray(at, at + u32(bytes, at))));
                        if (known) current.set(this, {...known});
                        else current.delete(this);
                        continue;
                    }
                    const now = current.get(this);
                    if (name !== 'moof' || !now) continue;
                    const traf = child(bytes, start + 8, end, 'traf');
                    const tfhd = traf && child(bytes, traf[0] + 8, traf[1], 'tfhd');
                    if (!tfhd) continue;
                    const flags = u32(bytes, tfhd[0] + 8) & 0xffffff;
                    const entry = flags & 2 ? u32(bytes, tfhd[0] + 16 + (flags & 1 ? 8 : 0)) - 1 : now.stream.entry;
                    const variant = now.stream.variants[entry];
                    if (entry === now.entry || !variant) continue;
                    now.entry = entry;
                    parts.push(bytes.subarray(last, start), variant);
                    last = start;
                }
                if (parts.length) {
                    parts.push(bytes.subarray(last));
                    const joined = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
                    parts.reduce((at, p) => (joined.set(p, at), at + p.length), 0);
                    return appendBuffer.call(this, joined);
                }
            }
        } catch {}
        return appendBuffer.apply(this, arguments);
    };
}
