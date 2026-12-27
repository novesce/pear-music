// SPDX-License-Identifier: GPL-3.0-only
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { runInNewContext } from 'node:vm';
import { setImmediate } from 'node:timers/promises';

const setup = readFileSync(new URL('../src/Apple/MusicKit.js', import.meta.url), 'utf8');
function fixture(origin = 'https://music.apple.com') {
    const calls = [];
    const kit = {
        isAuthorized: false,
        isPlaying: false,
        storefrontId: 'us',
        api: { async music(path) {
            assert.equal(path, '/v1/me/storefront');
            return { data: { data: [{id: 'us'}] } };
        } },
        async setQueue(queue) {
            assert.equal(Object.keys(queue).length, 1);
            if (queue.musicVideos) {
                assert.ok(Array.isArray(queue.musicVideos) && queue.musicVideos.length === 1);
                calls.push('video ' + queue.musicVideos[0]);
            } else calls.push(queue.station ? 'station ' + queue.station : 'queue ' + queue.song);
        },
        async play() { calls.push('play'); this.isPlaying = true; },
        async pause() { calls.push('pause'); this.isPlaying = false; },
        async stop() { calls.push('stop'); this.isPlaying = false; }
    };
    const page = { location: { origin }, performance: { timeOrigin: 1000, now: () => 25 }, MusicKit: { getInstance: () => kit } };
    runInNewContext(setup, page);
    return { api: page.pearKit, kit, calls, page };
}

test('only Apple Music can host the queue, never a sign-in page', () => {
    assert.equal(fixture('https://idmsa.apple.com').api, undefined);
    assert.equal(fixture('https://music.apple.com.example.com').api, undefined);
});

test('wait for authorization, then play by ID on the same instance exactly once', async () => {
    const { api, kit, calls } = fixture();
    assert.equal(api.read(1, '12', false).phase, 'guest');
    assert.deepEqual(calls, []);
    kit.isAuthorized = true;
    api.read(2, '12', false);
    await setImmediate();
    const status = api.read(2, '12', false);
    assert.equal(status.phase, 'started');
    assert.equal(status.authorized, true);
    assert.deepEqual(calls, ['queue 12', 'play']);
    api.read(3, '34', false);
    await setImmediate();
    assert.deepEqual(calls, ['queue 12', 'play', 'pause', 'queue 34', 'play']);
});

test('guest playback needs explicit preview permission', async () => {
    const { api, calls } = fixture();
    api.read(1, '12', true);
    await setImmediate();
    assert.deepEqual(calls, ['queue 12', 'play']);
});

async function playingCatalog(upcoming = []) {
    const player = fixture();
    const { api, kit, calls } = player;
    const track = id => ({ type: 'song', id });
    kit.isAuthorized = true;
    api.read(1, '11', false);
    await setImmediate();
    calls.length = 0;
    kit.isPlaying = true;
    kit.queue = { items: ['10', '11', ...upcoming].map(track), position: 1 };
    kit.nowPlayingItem = kit.queue.items[kit.queue.position];
    const setQueue = kit.setQueue.bind(kit);
    kit.setQueue = async queue => {
        await setQueue(queue);
        if (queue.song) {
            kit.nowPlayingItem = track(queue.song);
            kit.queue = { items: [kit.nowPlayingItem], position: 0 };
        }
    };
    kit.playNext = async request => {
        assert.deepEqual(Object.keys(request), ['song']);
        calls.push('insert ' + request.song);
        kit.queue.items.splice(kit.queue.position + 1, 0, track(request.song));
    };
    kit.skipToNextItem = async () => {
        kit.nowPlayingItem = kit.queue.items[++kit.queue.position];
        calls.push('skip ' + kit.nowPlayingItem.id);
    };
    return player;
}

test('switch catalog songs without interrupting a matching queue or an insertion at its end', async () => {
    for (const adjacent of [true, false]) {
        const { api, kit, calls } = await playingCatalog(adjacent ? ['22', '33'] : []);
        api.read(2, '22', false);
        await setImmediate();
        const result = api.read(2, '22', false);
        assert.equal(result.phase, 'started');
        assert.equal(result.catalogId, '22');
        assert.equal(kit.isPlaying, true);
        assert.deepEqual(calls, adjacent ? ['skip 22'] : ['insert 22', 'skip 22']);
    }
});

test('an unrelated next song or a failed queue operation falls back to the requested song', async () => {
    for (const mode of ['occupied', 'rejected', 'mismatch', 'skip failed']) {
        const { api, kit, calls } = await playingCatalog(mode === 'occupied' ? ['33', '22'] : []);
        if (mode === 'rejected' || mode === 'mismatch') kit.playNext = async ({ song }) => {
            calls.push('insert ' + song);
            if (mode === 'rejected') throw new Error('unsupported');
            kit.queue.items.push({ type: 'song', id: '33' });
        };
        if (mode === 'skip failed') kit.skipToNextItem = async () => { throw new Error('unsupported'); };
        api.read(2, '22', false);
        await setImmediate();
        assert.equal(api.read(2, '22', false).phase, 'started', mode);
        assert.equal(kit.nowPlayingItem.id, '22', mode);
        const fallback = ['pause', 'queue 22', 'play'];
        assert.deepEqual(calls, mode === 'occupied' ? fallback : ['insert 22', ...fallback], mode);
    }
});

test('recheck the selected media after a skip or a natural advance during insertion', async () => {
    for (const mode of ['preview', 'video']) {
        const { api, kit, calls } = await playingCatalog();
        if (mode === 'preview') kit.skipToNextItem = async () => {
            kit.nowPlayingItem = kit.queue.items[++kit.queue.position];
            kit.previewOnly = true;
            kit.isPlaying = false;
        };
        else kit.playNext = async () => { kit.nowPlayingItem = { id: '22', type: 'musicVideo' }; };
        api.read(2, '22', false);
        await setImmediate();
        assert.deepEqual(calls, mode === 'preview' ? ['insert 22', 'queue 22', 'play'] : ['pause', 'queue 22', 'play']);
    }
});

test('previews, radio and videos cannot use the uninterrupted catalog song switch', async () => {
    for (const mode of ['previewOnly', 'preview item', 'guest', 'from video', 'to video', 'to radio', 'from radio']) {
        const { api, kit, calls } = await playingCatalog(['22']);
        if (mode === 'from radio') {
            api.read(2, '', false, 'ra.11');
            await setImmediate();
            calls.length = 0;
            // A station may expose a numeric song ID for the current segment.
            api.read(3, '22', false);
            await setImmediate();
            assert.deepEqual(calls, ['stop', 'queue 22', 'play']);
            continue;
        }
        if (mode === 'previewOnly') kit.previewOnly = true;
        if (mode === 'preview item') kit.nowPlayingItem.isPreview = true;
        if (mode === 'guest') kit.isAuthorized = false;
        if (mode === 'from video') kit.nowPlayingItem.type = 'musicVideo';
        if (mode === 'to video') api.read(2, '', false, '', '22');
        else if (mode === 'to radio') api.read(2, '', false, 'ra.22');
        else api.read(2, '22', mode === 'guest');
        await setImmediate();
        const expected = mode === 'to video' ? 'video 22' : mode === 'to radio' ? 'station ra.22' : 'queue 22';
        assert.deepEqual(calls, ['pause', expected, 'play'], mode);
    }
});

test('a delayed playNext cannot skip to a superseded song, even after several quick selections', async () => {
    const { api, kit, calls } = await playingCatalog();
    const inserted = Promise.withResolvers();
    const insert = kit.playNext;
    kit.playNext = async request => { await insert(request); await inserted.promise; };
    api.read(2, '22', false);
    await setImmediate();
    assert.deepEqual(calls, ['insert 22']);
    api.read(3, '33', false);
    api.read(4, '44', false);
    inserted.resolve();
    await setImmediate();
    assert.equal(api.read(4, '44', false).phase, 'started');
    assert.equal(kit.nowPlayingItem.id, '44');
    assert.deepEqual(calls, ['insert 22', 'pause', 'queue 44', 'play']);
});

test('music videos require sign-in, a single catalog ID and the subscription storefront', async () => {
    const { api, kit, calls } = fixture();
    let serial = 0;
    for (const id of ['0', '012', '-1', ['123'], '1234\n', 'ra.123', '123456789012345678901'])
        assert.equal(api.read(++serial, '', true, '', id).phase, 'failed');
    assert.equal(api.read(++serial, '123', false, '', '456').phase, 'failed');
    assert.equal(api.read(++serial, '', false, 'ra.123', '456').phase, 'failed');
    assert.equal(api.read(++serial, '', true, '', '456').phase, 'guest');
    kit.isAuthorized = true;
    kit.storefrontId = 'th';
    api.read(++serial, '', false, '', '456');
    await setImmediate();
    assert.equal(api.read(serial, '', false).phase, 'storefront');
    assert.deepEqual(calls, []);
});

test('read and control only the selected MusicKit video, including a detached end event', async () => {
    const { api, kit, calls } = fixture();
    kit.isAuthorized = true;
    const video = Object.assign(new EventTarget(), {
        paused: false, readyState: 4, videoWidth: 1280, videoHeight: 720,
        currentTime: 4, duration: 273, mediaKeys: { private: true }, playbackRate: 1, preservesPitch: false,
        pause() { this.paused = true; }, async play() { this.paused = false; }
    });
    kit.videoContainerElement = { querySelector: selector => selector === 'video' ? video : null };
    kit.nowPlayingItem = { id: '456', type: 'song', attributes: {
        name: 'Film', artistName: 'Artist', artwork: { url: 'https://is1.mzstatic.com/{w}x{h}.jpg?ignore=true' }
    } };
    api.read(1, '', true, '', '456', 0);
    await setImmediate();
    assert.equal(kit.volume, 0);
    assert.equal(api.read(1, '', false).video, undefined);
    assert.equal(api.videoControl('pause'), false);
    kit.nowPlayingItem.type = 'musicVideo';
    kit.nowPlayingItem.id = '123';
    assert.equal(api.read(1, '', false, '', '', null, .75).video, undefined);
    assert.equal(video.playbackRate, 1);
    assert.equal(api.videoControl('pause'), false);
    kit.nowPlayingItem.id = '456';
    const result = api.read(1, '', false, '', '456', .25, .75).video;
    assert.deepEqual(JSON.parse(JSON.stringify(result)), {
        title: 'Film', artist: 'Artist', album: '', videoWidth: 1280, videoHeight: 720, duration: 273,
        playing: true, position: 4, sampled: 1025, protectedAudio: true, preview: false, ended: false, blocked: false,
        artwork: 'https://is1.mzstatic.com/320x180.jpg'
    });
    assert.equal(video.volume, .25);
    assert.equal(video.playbackRate, .75);
    assert.equal(video.preservesPitch, true);
    assert.equal(api.videoControl('pause'), true);
    assert.equal(api.read(1, '', false, '', '', null, 1.5).video.playing, false);
    assert.equal(video.playbackRate, 1.5);
    assert.equal(api.read(1, '', false, '', '', null, Infinity).video.speedUnsupported, true);
    assert.equal(video.playbackRate, 1.5);
    assert.equal(api.read(2, '', false).video.playing, false);
    assert.equal(api.videoControl('toggle'), true);
    assert.equal(api.videoControl('seek', 500), true);
    assert.equal(api.read(2, '', false).video.position, 273);
    assert.equal(api.videoControl('seek', Infinity), false);
    assert.equal(api.videoControl('volume', -1), true);
    assert.equal(video.volume, 0);
    video.paused = true;
    video.play = async () => { throw new Error('blocked'); };
    assert.equal(api.videoControl('toggle'), true);
    await setImmediate();
    assert.equal(api.read(2, '', false).video.blocked, true);
    assert.equal(api.read(2, '', false).video.blocked, false);
    video.dispatchEvent(new Event('ended'));
    kit.nowPlayingItem = null;
    assert.equal(api.read(2, '', false).video.ended, true);
    assert.equal(api.read(2, '', false).video, undefined);
    assert.deepEqual(calls, ['video 456', 'play']);
    api.read(3, '123', false);
    await setImmediate();
    video.dispatchEvent(new Event('ended'));
    assert.equal(api.read(3, '', false).video, undefined);
    assert.deepEqual(calls, ['video 456', 'play', 'pause', 'queue 123', 'play']);
});

test('live radio waits for sign-in even with previews enabled and resumes on the correct storefront', async () => {
    const { api, kit, calls } = fixture();
    assert.equal(api.read(1, '', true, 'ra.123').phase, 'guest');
    kit.isAuthorized = true;
    kit.storefrontId = 'th';
    api.read(2, '', true, 'ra.123');
    await setImmediate();
    assert.equal(api.read(2, '', true, 'ra.123').phase, 'storefront');
    assert.deepEqual(calls, []);
    const home = fixture();
    home.kit.isAuthorized = true;
    home.api.read(2, '', false, 'ra.123');
    await setImmediate();
    assert.equal(home.api.read(2, '', false, 'ra.123').phase, 'started');
    assert.deepEqual(home.calls, ['station ra.123', 'play']);
});

test('live radio and songs use distinct queues and polling never restarts the station', async () => {
    const { api, kit, calls } = fixture();
    kit.isAuthorized = true;
    api.read(1, '123', false);
    await setImmediate();
    api.read(2, '', false, 'ra.123');
    await setImmediate();
    kit.nowPlayingItem = { id: '456' };
    assert.equal(api.read(2, '', false, 'ra.123').phase, 'started');
    kit.nowPlayingItem = { id: '789' };
    assert.equal(api.read(2, '', false).phase, 'started');
    api.read(3, '789', false);
    await setImmediate();
    assert.deepEqual(calls, ['queue 123', 'play', 'pause', 'station ra.123', 'play', 'stop', 'queue 789', 'play']);
    assert.equal(await api.stopStation(), false);
    assert.equal(kit.isPlaying, true);
});

const cover = 'https://is1-ssl.mzstatic.com/image/thumb/Music';
function radioEvent(ids, title = 'Single') {
    return {
        title, performer: 'Artist', album: 'Album', blob: 'private',
        links: [{ description: 'artworkURL_390x', url: cover + '/original/390x390bb.jpg?private' }],
        storefrontAdamIds: Object.fromEntries(ids.map((id, i) => [143441 + i, id]))
    };
}
function edition(id, art = 'original', name = 'Single') {
    return { type: 'songs', id, attributes: {
        name, artistName: 'Artist', albumName: 'Album', playParams: { id, kind: 'song' },
        artwork: { url: cover + '/' + art + '/{w}x{h}bb.jpg' }
    } };
}
async function radioFixture(rows) {
    const { api, kit } = fixture();
    const listeners = new Set(), lookups = [];
    kit.isAuthorized = true;
    kit.addEventListener = (type, fn) => { if (type === 'timedMetadataDidChange') listeners.add(fn); };
    kit.removeEventListener = (type, fn) => { if (type === 'timedMetadataDidChange') listeners.delete(fn); };
    kit.setQueue = async ({ station }) => { kit.nowPlayingItem = { type: 'radioStation', id: station }; };
    const storefront = kit.api.music;
    kit.api.music = async (path, params) => {
        if (path !== '/v1/catalog/us/songs') return storefront(path);
        lookups.push(params.ids);
        return { data: { data: await rows(params.ids) } };
    };
    let serial = 0;
    async function tune(station) {
        api.read(++serial, '', false, station);
        await setImmediate();
    }
    await tune('ra.123');
    const emit = event => { for (const fn of listeners) fn(event); };
    const song = () => api.read(serial, '', false).radioSong;
    return { api, tune, emit, song, lookups };
}

test('a player without timed metadata can still tune and stop a station', async () => {
    const { api, kit, calls } = fixture();
    kit.isAuthorized = true;
    kit.addEventListener = () => { throw new Error('Unsupported event'); };
    api.read(1, '', false, 'ra.123');
    await setImmediate();
    assert.equal(api.read(1, '', false).phase, 'started');
    assert.ok(!api.read(1, '', false).radioSong);
    assert.equal(await api.stopStation(), true);
    assert.deepEqual(calls, ['station ra.123', 'play', 'stop']);
});

test('a radio heart uses the catalog edition matching the broadcast artwork', async () => {
    const { emit, song, lookups } = await radioFixture(() => [edition('11', 'deluxe'), edition('22')]);
    assert.ok(!song());
    emit(radioEvent(['11', '22', '22']));
    await setImmediate();
    const track = song();
    assert.equal(track.id, '22');
    assert.equal(track.title, 'Single');
    assert.equal(track.artist, 'Artist');
    assert.equal(track.album, 'Album');
    assert.match(track.artwork, /\/original\//);
    assert.match(track.url, /^https:\/\/music\.apple\.com\/(us\/)?song\/22$/);
    assert.doesNotMatch(JSON.stringify(track), /private|blob|storefrontAdamIds|radioStation/);
    assert.deepEqual(lookups, ['11,22']);
    emit({});
    await setImmediate();
    assert.ok(!song());
});

test('ambiguous editions or missing catalog IDs show radio text without a heart', async () => {
    const { emit, song, lookups } = await radioFixture(() => [edition('11'), edition('22')]);
    emit(radioEvent(['11', '22']));
    await setImmediate();
    assert.equal(song().title, 'Single');
    assert.ok(!song().id);
    emit(radioEvent([], 'Acoustic set'));
    await setImmediate();
    assert.equal(song().title, 'Acoustic set');
    assert.ok(!song().id);
    assert.equal(lookups.length, 1);
});

test('late radio lookups cannot attach a previous song to a new segment, station or stopped stream', async () => {
    for (const action of ['song', 'station', 'stop']) {
        const first = Promise.withResolvers();
        const { api, emit, song, tune, lookups } = await radioFixture(ids =>
            ids === '11' ? first.promise : [edition('22', 'original', 'Next')]);
        emit(radioEvent(['11']));
        await setImmediate();
        assert.deepEqual(lookups, ['11']);
        if (action === 'song') emit(radioEvent(['22'], 'Next'));
        if (action === 'station') await tune('ra.456');
        if (action === 'stop') await api.stopStation();
        await setImmediate();
        first.resolve([edition('11')]);
        await setImmediate();
        if (action === 'song') {
            assert.equal(song().title, 'Next');
            assert.equal(song().id, '22');
        } else assert.ok(!song(), action);
    }
});

test('radio pause ends the stream and only a new Play request rejoins it', async () => {
    const { api, kit, calls } = fixture();
    kit.isAuthorized = true;
    api.read(1, '', false, 'ra.123');
    await setImmediate();
    assert.equal(await api.stopStation(), true);
    api.read(2, '', false);
    await setImmediate();
    assert.equal(kit.isPlaying, false);
    api.read(3, '', false, 'ra.123');
    await setImmediate();
    api.read(4, '', false, 'ra.456');
    await setImmediate();
    assert.deepEqual(calls, ['station ra.123', 'play', 'stop', 'station ra.123', 'play', 'stop', 'station ra.456', 'play']);
});

test('a late live start is stopped if the request was cancelled during play', async () => {
    const { api, kit, calls } = fixture();
    const starting = Promise.withResolvers();
    kit.isAuthorized = true;
    kit.play = async () => { await starting.promise; kit.isPlaying = true; };
    api.read(1, '', false, 'ra.123');
    await setImmediate();
    api.cancel();
    starting.resolve();
    await setImmediate();
    assert.equal(kit.isPlaying, false);
    assert.deepEqual(calls, ['station ra.123', 'stop']);
});

test('reject malformed or ambiguous station IDs before contacting the player', async () => {
    const { api, kit, calls } = fixture();
    kit.isAuthorized = true;
    let serial = 0;
    for (const station of ['1', 'ra.', 'ra.0', 'ra.012', 'ra.123/', 'ra.123456789012345678901', 'ra.123\n', ['ra.123']])
        assert.equal(api.read(++serial, '', false, station).phase, 'failed');
    assert.equal(api.read(++serial, '123', false, 'ra.123').phase, 'failed');
    assert.equal(api.read(++serial, 'ra.123', false).phase, 'failed');
    await setImmediate();
    assert.deepEqual(calls, []);
});

test('canceling a station prevents a stale start even when a song replaces it mid-load', async () => {
    for (const action of ['song', 'cancel', 'logout']) {
        const { api, kit, calls } = fixture();
        const loading = Promise.withResolvers();
        kit.isAuthorized = true;
        const setQueue = kit.setQueue;
        kit.setQueue = async queue => {
            await setQueue(queue);
            if (queue.station) await loading.promise;
        };
        api.read(1, '', true, 'ra.123');
        await setImmediate();
        if (action === 'song') api.read(2, '34', false);
        else if (action === 'cancel') api.cancel();
        else kit.isAuthorized = false;
        loading.resolve();
        await setImmediate();
        assert.deepEqual(calls, action === 'song' ? ['station ra.123', 'queue 34', 'play'] : ['station ra.123']);
    }
});

test('a superseded selection, pause or lost authorization prevents a stale start', async () => {
    for (const action of ['skip', 'pause', 'logout']) {
        const { api, kit, calls } = fixture();
        kit.isAuthorized = true;
        const first = Promise.withResolvers();
        kit.setQueue = ({song}) => {
            calls.push('queue ' + song);
            if (song === '1') return first.promise;
        };
        api.read(1, '1', false);
        await setImmediate();
        if (action === 'skip') {
            api.read(2, '2', false);
            api.read(3, '3', false);
        } else if (action === 'pause') api.cancel();
        else kit.isAuthorized = false;
        first.resolve();
        await setImmediate();
        assert.deepEqual(calls, action === 'skip' ? ['queue 1', 'queue 3', 'play'] : ['queue 1']);
    }
});

test('a replaced MusicKit instance cannot start or keep playing an old selection', async () => {
    for (const operation of ['setQueue', 'play']) {
        const { api, kit, calls, page } = fixture();
        kit.isAuthorized = true;
        const next = { ...kit };
        const ready = Promise.withResolvers();
        const original = kit[operation];
        kit[operation] = async (...args) => {
            await ready.promise;
            return original.apply(kit, args);
        };
        api.read(1, '12', false);
        await setImmediate();
        page.MusicKit.getInstance = () => next;
        ready.resolve();
        await setImmediate();
        assert.equal(api.read(1, '', false).phase, 'guest');
        assert.equal(kit.isPlaying, false);
        assert.deepEqual(calls, operation === 'setQueue' ? ['queue 12'] : ['queue 12', 'play', 'pause']);
        api.read(1, '12', false);
        await setImmediate();
        assert.equal(api.read(1, '', false).phase, 'started');
        assert.equal(next.isPlaying, true);
        assert.deepEqual(calls.slice(-2), ['queue 12', 'play']);
    }
});

test('failure never falls back to a preview or returns a raw player error', async () => {
    const { api, kit, calls } = fixture();
    kit.isAuthorized = true;
    kit.setQueue = async () => { throw new Error('private'); };
    api.read(1, '1', false);
    await setImmediate();
    const state = api.read(1, '1', false);
    assert.equal(state.phase, 'failed');
    assert(!JSON.stringify(state).includes('private'));
    assert.deepEqual(calls, []);
});

test('a subscribed listener in a different chart region gets a store change before any playback', async () => {
    const { api, kit, calls } = fixture();
    kit.storefrontId = 'th';
    kit.isAuthorized = true;
    api.read(1, '12', false);
    await setImmediate();
    const status = api.read(1, '12', false);
    assert.equal(status.phase, 'storefront');
    assert.equal(status.storefront, 'us');
    assert.deepEqual(calls, []);
    // A new page creates a new MusicKit instance and replays the pending selection.
    const home = fixture();
    home.kit.isAuthorized = true;
    home.api.read(1, '12', false);
    await setImmediate();
    assert.deepEqual(home.calls, ['queue 12', 'play']);
});

test('storefront checks are cached until sign-out and never navigate to an invalid response', async () => {
    const { api, kit, calls } = fixture();
    let lookups = 0;
    kit.isAuthorized = true;
    kit.api.music = async () => ({ data: { data: [{ id: ++lookups === 1 ? 'us' : 'bad/path' }] } });
    for (const i of [1,2]) {
        api.read(i, String(i), false);
        await setImmediate();
    }
    assert.equal(lookups, 1);
    kit.isAuthorized = false;
    assert.equal(api.read(2, '', false).storefront, '');
    kit.isAuthorized = true;
    api.read(3, '3', false);
    await setImmediate();
    assert.equal(lookups, 2);
    assert.equal(api.read(3, '3', false).phase, 'storeError');
    assert(!calls.includes('queue 3'));
});

test('first authorized idle read warms the store and rapid Play requests share it', async () => {
    const { api, kit, calls } = fixture();
    const waiting = Promise.withResolvers();
    let checks = 0;
    kit.api.music = path => {
        assert.equal(path, '/v1/me/storefront');
        ++checks;
        return waiting.promise;
    };
    api.read(0, '', false);
    assert.equal(checks, 0);
    kit.isAuthorized = true;
    for (let i = 0; i < 5; i++) assert.equal(api.read(0, '', false).phase, 'idle');
    assert.equal(checks, 1);
    api.read(1, '12', false);
    api.read(2, '34', false);
    assert.deepEqual(calls, []);
    waiting.resolve({data: {data: [{id: 'us'}]}});
    await setImmediate();
    assert.equal(checks, 1);
    assert.deepEqual(calls, ['queue 34', 'play']);
});

test('warmed store is compared with the current region before playing even when previews are allowed', async () => {
    const { api, kit, calls } = fixture();
    kit.isAuthorized = true;
    api.read(0, '', false);
    await setImmediate();
    assert.equal(api.read(0, '', false).storefront, 'us');
    kit.storefrontId = 'th';
    api.read(1, '12', true);
    await setImmediate();
    assert.equal(api.read(1, '', false).phase, 'storefront');
    assert.deepEqual(calls, []);
});

test('idle storefront failures are silent, with no retries until the user presses Play', async () => {
    for (const fail of [
        () => { throw new Error('private'); },
        async () => ({data: {data: [{id: ['us']}]}}),
        async () => ({data: {data: [{id: 'us'}], errors: [{}]}})
    ]) {
        const { api, kit, calls } = fixture();
        kit.isAuthorized = true;
        let checks = 0;
        kit.api.music = () => ++checks === 1 ? fail() : {data: {data: [{id: 'us'}]}};
        api.read(0, '', false);
        await setImmediate();
        for (let i = 0; i < 5; i++) assert.equal(api.read(0, '', false).storefront, '');
        assert.equal(checks, 1);
        assert.deepEqual(calls, []);
        api.read(1, '12', false);
        await setImmediate();
        assert.equal(checks, 2);
        assert.deepEqual(calls, ['queue 12', 'play']);
    }
});

test('logout, detached player or a replacement instance release a blocked queue and reject late stores', async () => {
    for (const action of ['logout', 'detach', 'replace']) {
        const { api, kit, calls, page } = fixture();
        const old = Promise.withResolvers();
        kit.isAuthorized = true;
        const lookup = kit.api.music;
        kit.api.music = () => old.promise;
        api.read(0, '', false);
        api.read(1, '12', false);
        if (action === 'logout') {
            kit.isAuthorized = false;
            api.read(1, '', false);
            kit.isAuthorized = true;
        } else if (action === 'detach') {
            page.MusicKit.getInstance = () => null;
            assert.equal(api.read(1, '', false), null);
        }
        const next = action === 'replace' ? {...kit} : kit;
        next.api = {music: lookup};
        page.MusicKit.getInstance = () => next;
        api.read(2, '34', false);
        await setImmediate();
        assert.deepEqual(calls, ['queue 34', 'play'], action);
        old.resolve({data: {data: [{id: 'jp'}]}});
        await setImmediate();
        assert.equal(api.read(2, '', false).storefront, 'us', action);
    }
});

test('reattaching to the same document does not restart an active queue', async () => {
    const kit = {
        isAuthorized: true, storefrontId: 'us',
        api: { music: async () => ({ data: { data: [{ id: 'us' }] } }) },
        setQueue: async () => {}, play: async () => {}
    };
    const page = { location: { origin: 'https://music.apple.com' }, MusicKit: { getInstance: () => kit } };
    assert.equal(runInNewContext(setup, page), true);
    page.pearKit.read(5, '123', false);
    await setImmediate();
    assert.equal(runInNewContext(setup, page), true);
    assert.equal(page.pearKit.read(5, '123', false).phase, 'started');
    const frame = { location: page.location, window: { top: {} } };
    assert.equal(runInNewContext(setup, frame), false);
    assert.equal(frame.pearKit, undefined);
});

test('only the public catalog ID crosses back when titles differ by region', () => {
    const { api, kit } = fixture();
    kit.nowPlayingItem = { id: 'i.library-item', attributes: { playParams: { catalogId: '6816859318' } } };
    assert.equal(api.read(1, '', false).catalogId, '6816859318');
    kit.nowPlayingItem = { id: '123' };
    assert.equal(api.read(1, '', false).catalogId, '123');
    kit.nowPlayingItem = { id: 'i.library-item' };
    assert.equal(api.read(1, '', false).catalogId, '');
});

test('only a signed-in non-preview player provides a fallback song timeline', () => {
    const { api, kit } = fixture();
    const read = () => api.read(0, '', false).songDuration;
    kit.currentPlaybackDuration = 429;
    kit.nowPlayingItem = { id: '123', attributes: { durationInMillis: 500000 } };
    assert.equal(read(), undefined);
    kit.isAuthorized = true;
    assert.equal(read(), 429);
    kit.previewOnly = true;
    assert.equal(read(), undefined);
    kit.previewOnly = false;
    kit.nowPlayingItem.isPreview = true;
    assert.equal(read(), undefined);
    kit.nowPlayingItem.isPreview = false;
    kit.currentPlaybackDuration = Infinity;
    assert.equal(read(), undefined);
});

test('the stated loudness crosses back for the playing catalog song only', () => {
    const { api, kit, page } = fixture();
    const stated = { track: '0100', album: '' };
    page.pearLoudness = { get: id => id === '6816859318' ? stated : null };
    assert.equal(api.read(1, '', false).loudness, undefined);
    kit.nowPlayingItem = { id: 'i.library-item', attributes: { playParams: { catalogId: '6816859318' } } };
    assert.deepEqual(api.read(1, '', false).loudness, stated);
    kit.nowPlayingItem = { id: '123' };
    assert.equal(api.read(1, '', false).loudness, undefined);
});

test('seeded stations follow the song in the matching station container without timed events', async () => {
    const {api, kit, calls} = fixture();
    kit.isAuthorized = true;
    const container = {type:'stations', id:'ra.33'};
    const track = id => ({type:'song', id, container, attributes:{name:'Lantern ' + id,
        artistName:'Night Trio', albumName:'Night Market', artwork:{url:cover + '/{w}x{h}.jpg?secret'}}});
    kit.currentPlaybackDuration = 201;
    kit.skipToNextItem = async () => { kit.nowPlayingItem = track('12'); };
    kit.skipToPreviousItem = async () => { kit.nowPlayingItem = track('11'); };
    api.read(1, '', false, 'ra.33');
    await setImmediate();
    kit.nowPlayingItem = track('11');
    const read = () => api.read(1, '', false);
    assert.equal(read().seeded, true);
    assert.equal(read().songDuration, 201);
    assert.deepEqual({...read().radioSong}, {id:'11', title:'Lantern 11', artist:'Night Trio',
        album:'Night Market', artwork:cover + '/320x320.jpg'});
    assert.equal(await api.controlStation(2, 'next'), false);
    assert.equal(await api.controlStation(1, 'next'), true);
    assert.equal(read().radioSong.id, '12');
    assert.equal(await api.controlStation(1, 'previous'), true);
    assert.equal(read().radioSong.id, '11');
    assert.equal(await api.controlStation(1, 'toggle'), true);
    assert.equal(await api.controlStation(1, 'toggle'), true);
    assert.deepEqual(calls, ['station ra.33', 'play', 'pause', 'play']);
    kit.nowPlayingItem.isPreview = true;
    assert.equal(read().radioSong, undefined);
    kit.nowPlayingItem = track('12');
    delete kit.nowPlayingItem.container;
    kit.queue = {container};
    assert.equal(read().radioSong.id, '12');
    container.id = 'ra.44';
    assert.equal(read().radioSong, undefined);
    assert.equal(await api.controlStation(1, 'next'), false);
    api.cancel();
    assert.equal(read().radioSong, undefined);
});
