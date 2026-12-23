// SPDX-License-Identifier: GPL-3.0-only
// Run the actual isolated-world transport with public page controls only.
// No network, browser profile, credentials or Apple account required.
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { runInNewContext } from 'node:vm';

const script = readFileSync(new URL('../src/Apple/Transport.js', import.meta.url), 'utf8');

function page(origin = 'https://music.apple.com') {
    const elements = new Map();
    const listeners = new Map();
    class Audio {
        constructor(seconds, protectedAudio) {
            this.duration = seconds;
            this.mediaKeys = protectedAudio ? {} : null;
            this.currentTime = 0;
            this.playbackRate = 1;
            this.preservesPitch = false;
            this.paused = true;
            this.readyState = 4;
            this.isConnected = true;
        }
        play() {
            this.paused = false;
            listeners.get('play')({ target: this });
            return Promise.resolve();
        }
        pause() { this.paused = true; }
    }
    const all = selector => selector.split(', ').flatMap(s => elements.get(s) || []);
    const context = {
        location: { origin, pathname: '/th/home' },
        performance: { timeOrigin: 1000, now: () => 25 },
        document: {
            querySelectorAll: all,
            querySelector: s => all(s)[0],
            addEventListener: (event, fn) => listeners.set(event, fn)
        },
        navigator: {}, HTMLAudioElement: Audio,
        getComputedStyle: () => ({ visibility: 'visible' })
    };
    runInNewContext(script, context);
    return { api: context.pear, elements, Audio, listeners };
}

const button = 'button[data-testid="sign-in-button"]';
const modal = 'iframe[src*="/includes/commerce/navigator"]';
const visible = { getClientRects: () => [1] };

test('no transport on account or third-party origins', () => {
    assert.equal(page('https://idmsa.apple.com').api, undefined);
    assert.equal(page('https://music.apple.com.example.org').api, undefined);
});

test('the first read and subsequent tracks use the chosen volume, including mute', () => {
    for (const volume of [1, .7, .03, 0]) {
        const { api, Audio, elements } = page();
        const a = new Audio(180, true);
        a.volume = .45;
        elements.set('audio', [a]);
        api.read(volume, false);
        assert.equal(a.volume, volume);
        assert.equal(a.paused, true);
        const next = new Audio(120, true);
        next.play();
        assert.equal(next.volume, volume);
    }
});

test('speed follows song changes without starting playback, and is released for live radio', () => {
    const { api, Audio, elements } = page();
    const a = new Audio(300, true);
    elements.set('audio', [a]);
    api.read(.7, false, 1.25);
    assert.equal(a.playbackRate, 1.25);
    assert.equal(a.preservesPitch, true);
    assert.equal(a.paused, true);
    const b = new Audio(280, true);
    elements.set('audio', [a, b]);
    b.play();
    assert.equal(b.playbackRate, 1.25);
    api.read(.7, false, .75);
    assert.equal(b.playbackRate, .75);
    for (const rate of [-1, NaN, Infinity, 2.1, '1.2']) {
        assert.equal(api.read(.7, false, rate).speedUnsupported, true);
        assert.equal(b.playbackRate, .75);
    }
    api.read(.7, false, null);
    assert.equal(b.playbackRate, 1);
    const radio = new Audio(Infinity, true);
    radio.play();
    assert.equal(radio.playbackRate, 1);
    assert.equal(radio.preservesPitch, false);
});

test('a blocked rate leaves playback intact without hammering the same media setter', () => {
    const { api, Audio, elements } = page();
    const a = new Audio(300, true);
    elements.set('audio', [a]);
    a.play();
    let writes = 0;
    Object.defineProperty(a, 'playbackRate', {get: () => 1, set: () => { writes++; throw Error(); }});
    assert.equal(api.read(.7, false, 1.25).speedUnsupported, true);
    assert.equal(api.read(.7, false, 1.25).playing, true);
    assert.equal(writes, 1);
    assert.equal(api.read(.7, false, 1).speedUnsupported, undefined);
});

test('request sign-in once after the button is ready and leave the dialog to Apple', () => {
    const { api, elements } = page();
    let count = 0;
    assert.equal(api.read(.7, true).status, 'unknown');
    const sign = { ...visible, disabled: true, click: () => count++ };
    elements.set(button, [sign]);
    api.read(.7, true);
    sign.disabled = false;
    assert.equal(api.read(.7, false).status, 'guest');
    assert.equal(count, 0);
    assert.equal(api.read(.7, true).status, 'opening');
    api.read(.7, true);
    // The background sign-in button remains visible beneath the dialog.
    elements.set(modal, [visible]);
    assert.equal(api.read(.7, true).status, 'dialog');
    assert.equal(count, 1);
    elements.delete(modal);
    elements.delete(button);
    assert.equal(api.read(.7, false).status, 'unknown');
    elements.set('a[href*="/library/songs"]', [visible]);
    assert.equal(api.read(.7, true).status, 'account');
    assert.equal(count, 1);
});

test('transport follows the new player after a preview, including seeks beyond 90s', () => {
    const { api, elements, Audio, listeners } = page();
    const demo = new Audio(90, false);
    elements.set('audio', [demo]);
    elements.set(button, [visible]);
    demo.play();
    assert.ok(api.read(.6, false).preview);
    demo.pause();
    elements.delete(button);
    const song = new Audio(241, true);
    elements.set('audio', [demo, song]);
    song.play();
    listeners.get('ended')({ target: demo });
    api.control('seek', 125);
    const result = api.read(.6, false);
    assert.equal(result.position, 125);
    assert.equal(result.duration, 241);
    assert.equal(result.playing, true);
    assert.equal(result.protectedAudio, true);
    assert.equal(result.preview, false);
    assert.equal(result.ended, false);
    assert.equal(demo.currentTime, 0);
    api.control('pause');
    assert.ok(song.paused);
});

test('a child frame cannot host the transport even on the music origin', () => {
    const frame = { location: { origin: 'https://music.apple.com' }, window: { top: {} } };
    assert.equal(runInNewContext(script, frame), false);
    assert.equal(frame.pear, undefined);
});

test('reconnecting does not duplicate event handlers or lose the playing element', () => {
    let listeners = 0;
    const frame = { location: { origin: 'https://music.apple.com' },
        document: { addEventListener: () => ++listeners } };
    assert.equal(runInNewContext(script, frame), true);
    const api = frame.pear;
    assert.equal(runInNewContext(script, frame), true);
    assert.equal(frame.pear, api);
    assert.equal(listeners, 2);
});

test('seeking a protected Gecko stream with an infinite media timeline uses MusicKit bounds', () => {
    const { api, elements, Audio } = page();
    const song = new Audio(Infinity, true);
    elements.set('audio', [song]);
    song.play();
    assert.equal(api.read(.6, false).duration, 0);
    assert.equal(api.control('seek', 102), false);
    assert.equal(api.control('seek', 102, 429), true);
    assert.equal(song.currentTime, 102);
    assert.equal(api.control('seek', 500, 429), true);
    assert.equal(song.currentTime, 429);
    song.mediaKeys = null;
    assert.equal(api.control('seek', 102, 429), false);
    song.duration = 90;
    assert.equal(api.control('seek', 102, 429), true);
    assert.equal(song.currentTime, 90);
});

test('an end notification waiting for C# cannot advance a newly playing track', () => {
    const { api, elements, Audio, listeners } = page();
    const first = new Audio(205, true), second = new Audio(243, true);
    elements.set('audio', [first, second]);
    first.play();
    first.pause();
    listeners.get('ended')({ target: first });
    second.play();
    const state = api.read(.7, false);
    assert.equal(state.ended, false);
    assert.equal(state.playing, true);
    assert.equal(state.duration, 243);
});
