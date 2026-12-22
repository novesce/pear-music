// SPDX-License-Identifier: GPL-3.0-only
// Preload in Pear's audio-only tab, after Spatial.js. Apple's stream states
// each song's measured loudness in its init segment, the small container
// header MusicKit loads before any audio: an ISO BMFF ludt box holding tlou
// (the track) and alou (the album). For Pear's Sound Check volume this
// keeps a copy of those two boxes per song as MusicKit loads them.
//
// It reads only responses MusicKit asked for, through clones, and changes
// nothing. The encrypted audio samples are never read.
() => {
    if (location.origin !== 'https://music.apple.com' || window !== window.top || window.opener) return;
    if (globalThis.pearLoudness) return;
    const playlists = new Map(); // media playlist URL → catalog ID
    const inits = new Map();     // file URL of an init → {song, offset}
    const songs = new Map();     // catalog ID → {track, album}: box payloads in hex
    const strip = url => String(url).split('?')[0];
    const keep = (map, key, value) => {
        map.delete(key);
        map.set(key, value);
        if (map.size > 100) map.delete(map.keys().next().value);
    };
    const hex = bytes => Array.from(bytes, x => x.toString(16).padStart(2, '0')).join('');
    const u32 = (b, o) => (b[o] << 24 | b[o + 1] << 16 | b[o + 2] << 8 | b[o + 3]) >>> 0;
    const type = (b, o) => String.fromCharCode(b[o], b[o + 1], b[o + 2], b[o + 3]);

    // The tlou and alou payloads under moov/trak/udta/ludt or moov/udta/ludt.
    function loudness(b) {
        const found = {};
        const walk = (start, end, depth) => {
            for (let o = start; o + 8 <= end && depth < 5;) {
                const size = u32(b, o), name = type(b, o + 4);
                if (size < 8 || o + size > end) return;
                if (name === 'tlou' || name === 'alou') {
                    if (size <= 128 && !found[name]) found[name] = hex(b.subarray(o + 8, o + size));
                } else if (['moov', 'trak', 'udta', 'ludt'].includes(name)) walk(o + 8, o + size, depth + 1);
                o += size;
            }
        };
        walk(0, b.length, 0);
        return found.tlou ? {track: found.tlou, album: found.alou ?? ''} : null;
    }
    // The first bytes of a response, without waiting for the rest of it.
    async function head(response, limit) {
        const reader = response.body?.getReader();
        if (!reader) return new Uint8Array(await response.arrayBuffer()).subarray(0, limit);
        const out = new Uint8Array(limit);
        let size = 0;
        try {
            while (size < limit) {
                const {done, value} = await reader.read();
                if (done) break;
                const n = Math.min(value.length, limit - size);
                out.set(value.subarray(0, n), size);
                size += n;
            }
        } finally {
            reader.cancel().catch(() => {});
        }
        return out.subarray(0, size);
    }

    // MusicKit asks for a song's streams, then a stream's playlist, then the
    // init it names. Each step tells which song the next belongs to.
    async function readPlayback(response) {
        const body = await response.json();
        for (const song of body?.songList ?? []) {
            const id = String(song?.songId ?? '');
            if (!/^[1-9][0-9]{0,19}$/.test(id)) continue;
            for (const asset of song.assets ?? [])
                if (typeof asset?.URL === 'string') keep(playlists, strip(asset.URL), id);
        }
    }
    async function readPlaylist(response, url, song) {
        const map = (await response.text()).match(/#EXT-X-MAP:URI="([^"]+)"(?:,BYTERANGE="\d+@(\d+)")?/);
        if (map) keep(inits, strip(new URL(map[1], url).href), {song, offset: Number(map[2] ?? 0)});
    }
    async function readInit(response, file) {
        const b = await head(response, 65536);
        const found = b.length >= 8 && ['ftyp', 'moov', 'styp'].includes(type(b, 4)) && loudness(b);
        if (found) keep(songs, file.song, found);
    }

    const realFetch = globalThis.fetch;
    globalThis.fetch = async function (input, options) {
        const response = await realFetch.apply(this, arguments);
        try {
            const url = strip(input?.url ?? input);
            const file = inits.get(url);
            if (!response.ok) return response;
            if (url.endsWith('/WebObjects/MZPlay.woa/wa/webPlayback'))
                readPlayback(response.clone()).catch(() => {});
            else if (playlists.has(url))
                readPlaylist(response.clone(), url, playlists.get(url)).catch(() => {});
            else if (file) {
                const range = new Headers(options?.headers ?? input?.headers).get('range') ?? '';
                if (Number(range.match(/bytes=(\d+)-/)?.[1] ?? 0) === file.offset)
                    readInit(response.clone(), file).catch(() => {});
            }
        } catch { /* The song keeps the previous level. */ }
        return response;
    };
    Object.defineProperty(globalThis, 'pearLoudness',
        {value: Object.freeze({get: id => songs.get(String(id)) ?? null})});
}
