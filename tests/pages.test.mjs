// SPDX-License-Identifier: GPL-3.0-only
import {readFileSync} from 'node:fs';
import {runInNewContext} from 'node:vm';
import assert from 'node:assert/strict';
import test from 'node:test';

const script = readFileSync(new URL('../src/Apple/Pages.js', import.meta.url), 'utf8');

function fixture(row) {
    const window = {};
    window.top = window;
    const kit = {isAuthorized:true, storefrontId:'th', api:{
        async music() { return {data:{data:[row]}}; }
    }};
    class DOMParser {
        parseFromString(textContent) { return {body:{textContent}}; }
    }
    return runInNewContext(script, {location:{origin:'https://music.apple.com'}, window,
        MusicKit:{getInstance:() => kit}, URL, DOMParser});
}

test('artist cards preserve long playlist ids and filter malformed ids and artwork', async () => {
    const id = 'pl.0123456789abcdef0123456789abcdef';
    const attributes = {name:'Essentials', artwork:{url:'https://example.org/bad.jpg'}};
    const page = fixture({id:'123', type:'artists', attributes:{genreNames:['Pop'], artwork:{url:'https://is1.mzstatic.com/a/{w}x{h}bb.jpg'}, artistBio:'First\u2028line<br>Second'},
        views:{playlists:{data:[{id, type:'playlists', attributes},
            {id:'pl.bad/../', type:'playlists', attributes}]}}});
    const result = await page('th', 'artist', '123');
    assert.equal(result.data.about, 'First line\nSecond');
    assert.equal(result.data.genre, 'Pop');
    assert.equal(result.data.portrait, 'https://is1.mzstatic.com/a/320x320bb.jpg');
    assert.equal(result.data.playlists.length, 1);
    assert.equal(result.data.playlists[0].id, id);
    assert.equal(result.data.playlists[0].art, '');
    assert.equal((await page('th', 'artist', '123/')).status, 400);
    assert.equal((await page('us', 'artist', '123')).status, 401);
});

test('artist credits only expose a verified artist ID and optional favorite state', async () => {
    const page = fixture({id:'123', type:'artists', attributes:{name:'Blue',inFavorites:false}});
    const result = await page('th', 'credit', '456');
    assert.equal(result.data.artist, '123');
    assert.equal(result.data.name, 'Blue');
    assert.equal(result.data.song, '456');
    assert.equal(result.data.favorite, false);
    assert.equal((await page('th','credit','0')).ok, false);
    const other = fixture({type:'songs',id:'123'});
    assert.equal((await other('th','credit','456')).ok, false);
});
test('album notes and versions belong to the requested album', async () => {
    const page = fixture({id:'54', type:'albums', attributes:{editorialNotes:{standard:'Notes'}},
        relationships:{credits:{data:[{type:'role-categories', attributes:{kind:'production-and-engineering'},
            relationships:{'credit-artists':{data:[{type:'credit-artists',
                attributes:{name:'Lee', roleNames:['Mixing Engineer']}}]}}}]},
            tracks:{data:[{attributes:{composerName:' A '}}, {attributes:{composerName:'A'}},
            {}, {attributes:{composerName:'B'}}]}},
        views:{'other-versions':{data:[{id:'55', type:'albums', attributes:{
            name:'Expanded', releaseDate:'2025-06-01', artwork:{url:'https://is1.mzstatic.com/a/{w}x{h}bb.jpg'}
        }}]}}});
    const result = await page('th', 'album', '54');
    assert.equal(result.data.notes, 'Notes');
    assert.equal(result.data.composers, 'A · B');
    assert.equal(result.data.production, 'Lee (Mixing Engineer)');
    assert.equal(result.data.versions[0].caption, '2025');
    assert.equal(result.data.versions[0].art, 'https://is1.mzstatic.com/a/320x320bb.jpg');
    assert.equal((await page('th', 'album', '56')).status, 502);
});
