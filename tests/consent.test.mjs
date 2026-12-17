// SPDX-License-Identifier: GPL-3.0-only
// Exercise the actual page script using only a simulated document and SDK.
import test from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {webcrypto} from 'node:crypto';
import {runInNewContext} from 'node:vm';

const html = readFileSync(new URL('../src/AppleConsent.cs', import.meta.url), 'utf8');
const script = html.match(/<script nonce="__NONCE__">([\s\S]*?)<\/script>/)[1];
const developer = 'fixture-developer', user = 'fixture-user', first = 'A'.repeat(64), second = 'B'.repeat(64);

async function fixture(options = {}) {
    const key = webcrypto.getRandomValues(new Uint8Array(32));
    const calls = [], events = new Map();
    const status = {textContent:''};
    const button = {disabled:true, addEventListener(type, fn) { events.set(type, fn); }};
    const document = {
        getElementById(id) { return id === 'connect' ? button : status; },
        addEventListener(type, fn) { events.set(type, fn); },
        createElement(tag) { assert.equal(tag, 'script'); return {}; },
        head:{ append(tag) {
            calls.push(tag.src);
            if (options.blocked) tag.onerror();
            else events.get('musickitloaded')();
        }}
    };
    let grant;
    const window = {
        async fetch(path, options) {
            calls.push(path);
            assert.equal(options.mode, 'same-origin');
            assert.equal(options.redirect, 'error');
            assert.equal(options.credentials, 'omit');
            assert.equal(options.method, 'POST');
            assert.equal(options.cache, 'no-store');
            assert.equal(options.headers['X-Pear-Session'], path === '/begin' ? first : second);
            if (path === '/finish') {
                const encrypted = options.body;
                assert.equal(Buffer.from(encrypted).includes(user), false);
                const secret = await webcrypto.subtle.importKey('raw', key, 'AES-GCM', false, ['decrypt']);
                const data = await webcrypto.subtle.decrypt({name:'AES-GCM', iv:encrypted.slice(0, 12)},
                    secret, encrypted.slice(12));
                grant = new TextDecoder().decode(data);
            } else assert.equal(options.body, null);
            return {ok:true, json:async () => ({developer, proof:second, key:Buffer.from(key).toString('base64')})};
        }
    };
    window.top = options.framed ? {} : window;
    const MusicKit = {
        async configure(config) {
            calls.push('configure');
            assert.equal(config.developerToken, developer);
            assert.equal(config.persist, 'none');
            assert.equal(config.app.name, 'Pear Music');
        },
        getInstance: () => options.unsupported ? {} : {
            authorize: async () => {
                calls.push('authorize');
                if (options.denied) throw Error(user);
                return options.result ? options.result() : user;
            }
        }
    };
    const history = {replaceState(_state, _title, path) { calls.push('clean ' + path); }};
    const location = {hostname:options.host || '127.0.0.1', hash:'#' + (options.fragment ?? first)};
    const navigator = {serviceWorker:{controller:options.worker}};
    await runInNewContext(script, {window, document, history, location, navigator, MusicKit,
        crypto:webcrypto, atob, TextEncoder, setTimeout:() => {}});
    return {calls, button, status, grant:() => grant, click:trusted => events.get('click')({isTrusted:trusted})};
}

test('the fragment disappears before loading MusicKit and only an explicit click authorizes and completes once', async () => {
    const flow = await fixture();
    assert.deepEqual(flow.calls, ['clean /', '/begin', 'https://js-cdn.music.apple.com/musickit/v3/musickit.js', 'configure']);
    assert.equal(flow.button.disabled, false);
    await flow.click(false);
    assert.equal(flow.calls.includes('authorize'), false);
    await Promise.all([flow.click(true), flow.click(true)]);
    assert.deepEqual(flow.calls.slice(4), ['authorize', '/finish']);
    assert.equal(flow.grant(), user);
    assert.equal(flow.button.disabled, true);
    assert.equal(flow.status.textContent.includes(user), false);
    assert.equal(flow.status.textContent.includes(developer), false);
});

test('untrusted contexts and a missing launch secret never request a developer token', async () => {
    for (const options of [{host:'example.org'}, {framed:true}, {fragment:''}, {worker:{}}]) {
        const flow = await fixture(options);
        assert.deepEqual(flow.calls, ['clean /']);
        assert.equal(flow.button.disabled, true);
    }
});

test('no credentials, raw errors or invented fallback when MusicKit is unsupported or authorization is denied', async () => {
    for (const options of [{blocked:true}, {unsupported:true}, {denied:true}, {result:() => undefined},
        {result:() => ({token:user})}, {result:() => 'bad value'}]) {
        const flow = await fixture(options);
        if (!flow.button.disabled) await flow.click(true);
        assert.equal(flow.button.disabled, true);
        assert.equal(flow.grant(), undefined);
        assert.equal(flow.calls.includes('/finish'), false);
        assert.ok(['/unsupported','/denied'].includes(flow.calls.at(-1)));
        assert.equal(flow.status.textContent.includes(user), false);
    }
});
