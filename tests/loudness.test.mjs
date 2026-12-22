// SPDX-License-Identifier: GPL-3.0-only
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { runInNewContext } from 'node:vm';

const preload = readFileSync(new URL('../src/Apple/Loudness.js', import.meta.url), 'utf8');
const PLAYBACK = 'https://play.music.apple.com/WebObjects/MZPlay.woa/wa/webPlayback';
const PLAYLIST = 'https://aod.itunes.apple.com/itunes-assets/a/b/P1.m3u8';
const FILE = 'https://aod.itunes.apple.com/itunes-assets/a/b/P1.mp4';
const TLOU = '0100000001000000' + '2a325a23' + '05' + '01be23' + '03c613' + '04cd13' + '05ca13' + '061713';
const ALOU = '010000000100000028225823' + '05' + '01c323' + '03ce13' + '04d713' + '05d413' + '061f13';

const bytes = hex => Uint8Array.from(hex.match(/../g), x => parseInt(x, 16));
const box = (name, ...children) => {
    const body = children.map(c => typeof c === 'string' ? bytes(c) : c);
    const size = 8 + body.reduce((n, b) => n + b.length, 0);
    const out = new Uint8Array(size);
    new DataView(out.buffer).setUint32(0, size);
    out.set([...name].map(c => c.charCodeAt(0)), 4);
    body.reduce((at, b) => (out.set(b, at), at + b.length), 8);
    return out;
};
const initSegment = (ludt = box('ludt', box('tlou', TLOU), box('alou', ALOU))) =>
    box('moov', box('mvhd', '00'.repeat(20)), box('trak', box('tkhd', '00'.repeat(12)), box('udta', ludt)));

function page({ domain = 'https://music.apple.com', init = initSegment(), song = '1193701400', frame = false } = {}) {
    const seen = [];
    const playlist = '#EXTM3U\n#EXT-X-TARGETDURATION:10\n#EXT-X-MAP:URI="P1.mp4",BYTERANGE="' +
        init.length + '@0"\n#EXTINF:9.98,\n#EXT-X-BYTERANGE:318460@' + init.length + '\nP1.mp4\n#EXT-X-ENDLIST\n';
    const fetch = async (input, options) => {
        const url = String(input?.url ?? input);
        const range = new Headers(options?.headers ?? input?.headers).get('range');
        seen.push([url, range]);
        if (url.startsWith(PLAYBACK))
            return Response.json({songList: [{songId: song, assets: [{flavor: '28:ctrp256', URL: PLAYLIST + '?a=1'}]}]});
        if (url.startsWith(PLAYLIST)) return new Response(playlist);
        if (url.startsWith(FILE)) {
            const start = Number(range?.match(/bytes=(\d+)/)?.[1] ?? 0);
            return new Response(start === 0 ? init : new Uint8Array(64).fill(0xaa), {status: 206});
        }
        return new Response('', {status: 404});
    };
    const window = {opener: null};
    window.top = frame ? {} : window;
    const context = {location: {origin: domain}, window, fetch, Headers, Response, URL};
    runInNewContext('(' + preload + '\n)()', context);
    return {context, seen};
}
const settle = () => new Promise(resolve => setTimeout(resolve, 20));
async function load(context, {range = 'bytes=0-'} = {}) {
    const read = async response => { await response.arrayBuffer(); };
    await read(await context.fetch(PLAYBACK, {method: 'POST'}));
    await settle();
    await read(await context.fetch(PLAYLIST + '?a=1'));
    await settle();
    await read(await context.fetch(new Request(FILE, {headers: {Range: range}})));
    await settle();
}

test('copies the track and album loudness boxes of the song MusicKit loads', async () => {
    const {context} = page();
    await load(context);
    assert.deepEqual({...context.pearLoudness.get('1193701400')}, {track: TLOU, album: ALOU});
    assert.equal(context.pearLoudness.get(1193701400).track, TLOU);
    assert.equal(context.pearLoudness.get('42'), null);
});

test('MusicKit still receives every response unchanged', async () => {
    const {context} = page();
    const playback = await (await context.fetch(PLAYBACK, {method: 'POST'})).json();
    assert.equal(playback.songList[0].songId, '1193701400');
    await settle();
    assert.match(await (await context.fetch(PLAYLIST)).text(), /#EXT-X-MAP/);
    await settle();
    const init = new Uint8Array(await (await context.fetch(FILE, {headers: {Range: 'bytes=0-200'}})).arrayBuffer());
    assert.deepEqual(init, initSegment());
});

test('audio fragments and other files are never read as an init', async () => {
    const {context} = page();
    await load(context, {range: 'bytes=400-'});
    assert.equal(context.pearLoudness.get('1193701400'), null);
    const other = page();
    await other.context.fetch(PLAYLIST);
    await other.context.fetch(FILE);
    await settle();
    assert.equal(other.context.pearLoudness.get('1193701400'), null);
});

test('an album box is optional; a stream without loudness states nothing', async () => {
    const one = page({init: initSegment(box('ludt', box('tlou', TLOU)))});
    await load(one.context);
    assert.deepEqual({...one.context.pearLoudness.get('1193701400')}, {track: TLOU, album: ''});
    const none = page({init: box('moov', box('trak', box('udta')))});
    await load(none.context);
    assert.equal(none.context.pearLoudness.get('1193701400'), null);
    const broken = page({init: Uint8Array.of(0, 0, 0, 200, 0x6d, 0x6f, 0x6f, 0x76, 1, 2, 3)});
    await load(broken.context);
    assert.equal(broken.context.pearLoudness.get('1193701400'), null);
});

test('song IDs must be catalog numbers', async () => {
    const {context} = page({song: '1193701400&x'});
    await load(context);
    assert.equal(context.pearLoudness.get('1193701400&x'), null);
});

test('never installs on another origin or in a frame', () => {
    for (const domain of ['https://music.apple.com.invalid', 'http://music.apple.com', 'https://idmsa.apple.com']) {
        const {context} = page({domain});
        assert.equal(context.pearLoudness, undefined);
    }
    assert.equal(page({frame: true}).context.pearLoudness, undefined);
});
