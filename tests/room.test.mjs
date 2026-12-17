// SPDX-License-Identifier: GPL-3.0-only
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const source = readFileSync(new URL('../src/ListeningRoom.cs', import.meta.url), 'utf8');
const script = source.split('<script>')[1].split('</script>')[0];
const invite = 'A'.repeat(64);
const setup = (key = invite, data = {}) => {
    const nodes = {}, requests = [];
    const element = () => ({
        children: [], value: '',
        append(...items) { this.children.push(...items); },
        replaceChildren() { this.children = []; },
        removeAttribute(name) { delete this[name]; },
        setAttribute(name, value) { this[name] = value; }
    });
    const get = id => nodes[id] ??= element();
    let path = '';
    vm.runInNewContext(script, {
        location: { hash: '#' + key },
        history: { replaceState: (_, __, to) => path = to },
        document: { getElementById: get, createElement: element }, setTimeout() {},
        fetch: async (route, options) => {
            requests.push([route, options]);
            return { ok: true, json: async () => data[route] ?? data.state ?? ({
                title: '<img>', artist: 'Music', controls: false, playing: true, seconds: 124, suggestions: ['42']
            }) };
        }
    });
    return { get, requests, path };
};
test('room invitation stays out of request URLs and visible history', async () => {
    const { get, requests, path } = setup();
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(path, '/');
    assert.equal(requests[0][0], '/state');
    assert.equal(requests[0][1].headers['X-Pear-Key'], invite);
    assert.equal(requests[0][1].credentials, 'omit');
    assert.equal(get('controls').hidden, true);
    assert.equal(get('clock').textContent, 'Playing · 2:04');
    assert.equal(get('title').textContent, '<img>');
    assert.equal(get('title').innerHTML, undefined);
    get('song').value = ' https://music.apple.com/th/song/เพลง/42 ';
    await get('send').onclick();
    assert.equal(requests[1][0], '/suggest');
    assert.equal(requests[1][1].method, 'POST');
    assert.equal(requests[1][1].headers['X-Pear-Song'], encodeURI('https://music.apple.com/th/song/เพลง/42'));
    assert.equal(get('song').value, '');
});
test('no room metadata requested without an invitation', () => {
    const { requests, get } = setup('');
    assert.equal(requests.length, 0);
    assert.match(get('title').textContent, /invitation/);
});
const tick = () => new Promise(resolve => setImmediate(resolve));
const room = () => ({
    state: {
        title: 'Track', artist: 'Person', controls: true, playing: true, seconds: 3, suggestions: [],
        remote: { duration: 201, seek: '88', volume: 35, cover: 'a', queue: 'b', edit: true, lyric: '<script>alert' }
    },
    '/cover': { version: 'a', png: 'abc' },
    '/queue': { version: 'b', songs: [{ title: 'First', artist: 'A' }, { title: '<img>', artist: 'B' }] }
});
test('art, lyrics and filtered queue use authenticated host data and original indices', async () => {
    const data = room(), { get, requests } = setup(invite, data);
    await tick();
    assert.equal(get('cover').src, 'data:image/png;base64,abc');
    assert.equal(get('lyric').textContent, '<script>alert');
    assert.equal(get('clock').textContent, 'Playing · 0:03 / 3:21');
    for (const [url, options] of requests) {
        assert.ok(['/state', '/queue', '/cover'].includes(url));
        assert.equal(options.headers['X-Pear-Key'], invite);
        assert.equal(options.redirect, 'error');
        assert.equal(options.method, 'GET');
    }
    get('filter').value = 'B';
    get('filter').oninput();
    const rows = get('entries').children;
    assert.equal(rows.length, 1);
    const [play, label, up, down, remove] = rows[0].children;
    assert.equal(label.children[0].textContent, '2. <img>');
    assert.equal(down.disabled, true);
    for (const [button, cmd] of [[up, 'up'], [play, 'play-queued'], [remove, 'remove']]) {
        await button.onclick();
        const [url, opts] = requests.at(-1);
        assert.equal(url, '/' + cmd);
        assert.equal(opts.headers['X-Pear-Value'], 'b:1');
    }
    data.state = { ...data.state, remote: { ...data.state.remote, edit: false } };
    await get('toggle').onclick();
    assert.equal(get('entries').children[0].children.length, 1);
    data.state = { ...data.state, controls: false, remote: {} };
    await get('toggle').onclick();
    for (const id of ['controls','cover','lyric','queue','sound','seek']) assert.equal(get(id).hidden, true);
    assert.equal(get('cover').src, undefined);
    assert.equal(get('entries').children.length, 0);
});
test('volume and seek commit once per gesture, keeping the original song id', async () => {
    const data = room(), { get, requests } = setup(invite, data);
    await tick();
    get('volume').value = '44';get('volume').oninput();
    assert.equal(get('level').textContent, '44%');
    assert.ok(!requests.some(([route]) => route === '/volume'));
    await get('volume').onchange();
    assert.equal(requests.at(-1)[1].headers['X-Pear-Value'], '44');
    get('seek').value = '61';get('seek').oninput();
    data.state.remote.seek = '77';
    await get('toggle').onclick();
    assert.equal(get('clock').textContent, '1:01 / 3:21');
    await get('seek').onchange();
    assert.equal(requests.at(-1)[1].headers['X-Pear-Value'], '88:61');
});
test('a full queue renders in pages and search reaches songs outside the first page', async () => {
    const data = room();
    data['/queue'].songs = Array.from({length: 80}, (_, i) => ({title: 'Track ' + i, artist: 'Someone'}));
    const { get, requests } = setup(invite, data);
    await tick();
    assert.equal(get('entries').children.length, 25);
    assert.equal(get('more').hidden, false);
    get('more').onclick();
    assert.equal(get('entries').children.length, 50);
    get('filter').value = 'Track 73';get('filter').oninput();
    assert.equal(get('entries').children.length, 1);
    assert.equal(get('more').hidden, true);
    await get('entries').children[0].children[0].onclick();
    assert.equal(requests.at(-1)[1].headers['X-Pear-Value'], 'b:73');
});
