// SPDX-License-Identifier: GPL-3.0-only
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { runInNewContext } from 'node:vm';

const preload = readFileSync(new URL('../src/Apple/HiddenMedia.js', import.meta.url), 'utf8');
const origin = 'https://music.apple.com';
const run = context => runInNewContext('(' + preload + '\n)()', context);

test('never install in a popup, iframe, account page or lookalike origin', () => {
    for (const domain of ['https://idmsa.apple.com', 'https://music.apple.com.invalid',
        'http://music.apple.com', 'https://music.apple.com:8080']) {
        const window = {};
        window.top = window;
        run({ location: { origin: domain }, window });
    }
    const popup = { opener: {} };
    popup.top = popup;
    run({ location: { origin }, window: popup });
    run({ location: { origin }, window: { top: {} } });
});

function page() {
    const observers = new Map();
    class MutationObserver {
        constructor(callback) { this.observe = node => observers.set(node, callback); }
    }
    class Element {
        nodeType = 1;
        children = [];
        attributes = new Map();
        listeners = {};
        constructor(name) { this.localName = name; }
        get childElementCount() { return this.children.length; }
        append(child) { child.parentNode = this; this.children.push(child); return child; }
        setAttribute(name, value) { this.attributes.set(name, value); }
        removeAttribute(name) { this.attributes.delete(name); }
        hasAttribute(name) { return this.attributes.has(name); }
        addEventListener(name, callback) { this.listeners[name] = callback; }
        attachShadow(options) { return Object.assign(new Element('root'), options); }
        querySelectorAll(selector) {
            const match = n => selector === 'source[src]' ? n.localName === 'source' && n.hasAttribute('src')
                : selector.split(',').includes(n.localName);
            return this.children.flatMap(n => [n, ...n.querySelectorAll(selector)]).filter(match);
        }
    }
    class HTMLMediaElement extends Element {
        paused = true;
        loads = 0;
        get src() { return this.attributes.get('src') || ''; }
        set src(url) { this.attributes.set('src', url); }
        get srcObject() { return this.stream ?? null; }
        set srcObject(value) { this.stream = value; }
        get autoplay() { return this.hasAttribute('autoplay'); }
        set autoplay(value) { if (value) this.attributes.set('autoplay', ''); }
        async play() { this.paused = false; }
        pause() { this.paused = true; }
        load() { this.loads++; this.currentSrc = ''; this.readyState = 0; }
    }
    class HTMLVideoElement extends HTMLMediaElement {
        constructor() { super('video'); }
        set poster(url) { this.attributes.set('poster', url); }
    }
    const document = new Element('document');
    document.head = {prepend(policy) { document.policy = policy; }};
    document.createElement = name => new Element(name);
    const window = {};
    window.top = window;
    const install = () => run({ location: { origin }, window, document,
        MutationObserver, HTMLVideoElement, HTMLMediaElement, Element });
    const attr = (target, attributeName) => ({ type: 'attributes', target, attributeName });
    const added = (...addedNodes) => ({ type: 'childList', addedNodes });
    const nativePlay = HTMLMediaElement.prototype.play;
    install();
    return { document, observers, install, HTMLMediaElement, Element, Video: HTMLVideoElement, attr, added, nativePlay };
}

test('block detached video assignments and repeated autoplay before the first load', async () => {
    const { Video, install } = page();
    const play = Video.prototype.play;
    install();
    assert.equal(Video.prototype.play, play);
    const v = new Video();
    v.src = 'cover.mp4';
    v.srcObject = {};
    v.autoplay = true;
    v.poster = 'poster.webp';
    v.setAttribute('SRC', 'animated.mp4');
    v.setAttribute('class', 'hero');
    v.load();
    await v.play();
    await v.play();
    assert.equal(v.paused, true);
    assert.equal(v.loads, 0);
    assert.equal(v.srcObject, null);
    assert.equal(v.preload, 'none');
    assert.deepEqual([...v.attributes], [['class', 'hero']]);
});

test('parser videos, source changes and native play events release decoder state once', () => {
    const { document, observers, Element, Video, attr, added } = page();
    const deliver = observers.get(document);
    const wrapper = new Element('div');
    const v = wrapper.append(new Video());
    const source = v.append(new Element('source'));
    source.setAttribute('src', 'cover.mp4');
    v.attributes.set('autoplay', '');
    Object.assign(v, { currentSrc: 'cover.mp4', paused: false, readyState: 3, stream: {} });
    deliver([added(wrapper), attr(source, 'src'), attr(v, 'autoplay')]);
    assert.ok(v.paused);
    assert.equal(v.srcObject, null);
    assert.equal(v.autoplay, false);
    assert.equal(source.hasAttribute('src'), false);
    assert.equal(v.loads, 1);
    deliver([attr(source, 'src'), attr(v, 'autoplay')]);
    document.listeners.loadstart({ target: v });
    assert.equal(v.loads, 1);
    source.setAttribute('src', 'another.mp4');
    deliver([attr(source, 'src')]);
    assert.equal(v.loads, 2);
    v.paused = false;
    document.listeners.play({ target: v });
    assert.ok(v.paused);
});

test('observe new closed shadow roots without changing protected audio, sources or transport', async () => {
    const { observers, Element, Video, HTMLMediaElement, added, nativePlay } = page();
    const root = new Element('artwork').attachShadow({ mode: 'closed' });
    assert.equal(root.mode, 'closed');
    const v = root.append(new Video());
    v.attributes.set('src', 'artwork.mp4');
    const a = root.append(new HTMLMediaElement('audio'));
    const source = a.append(new Element('source'));
    source.setAttribute('src', 'song.m4a');
    a.src = 'blob:song';
    const keys = a.mediaKeys = {};
    await a.play();
    observers.get(root)([added(a, v)]);
    root.listeners.play({ target: a });
    assert.equal(v.src, '');
    assert.equal(a.src, 'blob:song');
    assert.equal(a.play, nativePlay);
    assert.equal(a.mediaKeys, keys);
    assert.ok(source.hasAttribute('src'));
    assert.equal(a.paused, false);
    assert.equal(a.loads, 0);
});

test('only block artwork and web fonts in the audio document', () => {
    const { document } = page();
    assert.equal(document.policy.httpEquiv, 'Content-Security-Policy');
    assert.equal(document.policy.content, 'img-src data: blob:; font-src data:');
});
