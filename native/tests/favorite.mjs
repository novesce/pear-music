// SPDX-License-Identifier: GPL-3.0-only
// Offline fixture. No network, Firefox, profile or Apple account.
import {strict as assert} from 'node:assert';
import {readFileSync} from 'node:fs';
import {runInNewContext} from 'node:vm';
import test from 'node:test';
const source = readFileSync(new URL('../favorite.js', import.meta.url), 'utf8');

function setup(opts = {}) {
    const writes = [], toggles = [];
    let on = !!opts.on, delay = 0;
    const button = {
        getAttribute: name => name === 'aria-pressed' ? String(on) : null,
        click() { toggles.push(true); on = !on; }
    };
    const kit = {
        isAuthorized:true, storefrontId:'us', nowPlayingItem:{id:opts.current},
        api:{async music(path, query, options) {
            const request = opts.sdk ? options.fetchOptions : options;
            assert.deepEqual([options.method, options.body], [options.fetchOptions.method, options.fetchOptions.body]);
            if (request.method === 'GET') {
                if (path === '/v1/me/storefront') return {data:{data:[{id:'jp'}]}};
                if (path === '/v1/me/ratings/songs') return {data:{data:opts.rated ? [{}] : []}};
                assert.equal(path,'/v1/catalog/jp/songs');
                assert.equal(query.extend,'inFavorites');
                assert.equal(query.ids,'123');
                if (opts.logout) kit.isAuthorized = false;
                const flag = delay-- > 0 ? !on : on;
                return {data:{data:[{id:opts.other ? '999':'123', type:'songs',
                    attributes:{inFavorites:opts.noFlag ? undefined : flag}}]}};
            }
            writes.push({path, ...request});
            if (opts.denied) throw {response:{status:403}};
            if (opts.lost) throw new Error('unknown completion');
            if (opts.unsupported && path.includes('/ratings/')) throw {status:405};
            if (!opts.ignored) on = request.method !== 'DELETE';
            delay = opts.delay ?? 0;
            return {}; // some successful responses omit a status
        }}
    };
    const window = {};
    window.top = window;
    const op = runInNewContext(source, {location:{origin:'https://music.apple.com'},
        window, MusicKit:{getInstance:()=>kit}, document:{querySelectorAll:()=>[button]},
        setTimeout:fn=>fn()});
    return {op,writes,toggles};
}
test('use only a matching now-playing button', async () => {
    const {op,writes,toggles} = setup({current:'123'});
    assert.equal((await op('123',true,'jp')).on,true);
    assert.equal((await op('123',true,'jp')).on,true);
    assert.equal(toggles.length,1);
    assert.equal(writes.length,0);
});
test('scoped rating write and removal, wait for Apple flag, no duplicate changes', async () => {
    const {op,writes,toggles} = setup({current:'456',delay:2});
    assert.equal((await op('123',true,'')).on,true);
    assert.equal((await op('123',false,'jp')).on,false);
    assert.equal(toggles.length,0);
    assert.equal(writes.length,2);
    assert.equal(writes[0].path,'/v1/me/ratings/songs/123');
    assert.equal(writes[0].method,'PUT');
    assert.equal(JSON.parse(writes[0].body).attributes.value,1);
    assert.equal(writes[1].method,'DELETE');
});
test('do not mark success or retry on lost, refused or unconfirmed changes', async () => {
    for(const option of ['ignored','denied','lost','logout','other','noFlag']) {
        const {op,writes} = setup({[option]:true});
        assert.equal((await op('123',true,'jp')).ok,false,option);
        assert.equal(writes.length,['ignored','denied','lost'].includes(option) ? 1 : 0);
    }
});
test('no writes on invalid targets or eligibility checks', async () => {
    const {op,writes} = setup({rated:true});
    for (const id of [null,123,'ra.123',"12'3",'123?new','0001']) assert.equal((await op(id,true,'jp')).ok,false);
    assert.equal((await op('123',null,'jp',true)).neutral,false);
    assert.equal((await op('123',null,'jp')).on,false);
    assert.equal(writes.length,0);
});
test('explicit unsupported rating operation can use Apple favorites', async () => {
    const {op,writes} = setup({unsupported:true,sdk:true});
    assert.equal((await op('123',true,'jp')).on,true);
    assert.equal(writes[1].path,'/v1/me/favorites');
});
