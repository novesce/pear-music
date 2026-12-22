// SPDX-License-Identifier: GPL-3.0-only
// Offline fixture shaped like Apple's replies. Names and values are invented.
import {readFileSync} from 'node:fs';
import {runInNewContext} from 'node:vm';
import assert from 'node:assert/strict';
import test from 'node:test';

const script = readFileSync(new URL('../src/Apple/SongInfo.js', import.meta.url), 'utf8');
const json = v => JSON.parse(JSON.stringify(v));
const person = (name, roleNames) => ({type:'credit-artists', id:'x-' + name, attributes:{name, roleNames,
    artwork:{url:'https://is1-ssl.mzstatic.com/secret/{w}x{h}.jpg'}}});
function song(extra = {}) {
    return {type:'songs', id:'11', attributes:{
        name:'Paper Lantern', artistName:'The Example Band', albumName:'Night Market', composerName:'A. Writer',
        genreNames:['Pop', 'Music', 'Pop', 'Dance'], releaseDate:'1999-04-01', isrc:'USAAA9900001',
        durationInMillis:201000, trackNumber:3, discNumber:1, audioTraits:['lossy-stereo', 'lossless', 'atmos'],
        isAppleDigitalMaster:true, popularity:1, url:'https://music.apple.com/th/album/x/22?i=11',
        previews:[{url:'https://audio.invalid/secret.m4a'}], ...extra},
        relationships:{
            albums:{data:[{type:'albums', id:'22'}]},
            artists:{data:[{type:'artists', id:'33'}]},
            credits:{data:[
                {type:'role-categories', id:'11-4', attributes:{kind:'performer', title:'PERFORMING ARTISTS'},
                    relationships:{'credit-artists':{data:[person('Lead Singer', ['Lead Vocals', 'Guitar']), person('Drummer', ['Drums'])]}}},
                {type:'role-categories', id:'11-5', attributes:{kind:'production-and-engineering', title:'PRODUCTION & ENGINEERING'},
                    relationships:{'credit-artists':{data:[person('Desk Person', ['Mixing Engineer'])]}}},
                {type:'role-categories', id:'11-6', attributes:{kind:'empty', title:'NOBODY'},
                    relationships:{'credit-artists':{data:[]}}}]},
            'audio-analysis':{data:[{type:'audio-analysis', id:'11', attributes:{
                bpm:{main:117.4, beginning:116, ending:117, percentDeviation:0},
                key:{main:{tonic:'F#', mode:'minor'}}, energy:{main:0.75}, danceability:{main:0.92},
                acousticness:{main:0.5}, valence:{main:0.9}, loudness:{main:{value:-9.7}},
                beats:{beatsInMilliseconds:[1, 2]}, vocalActivity:[{startInMilliseconds:1, endInMilliseconds:2}]}}]}}};
}
function album(extra = {}) {
    return {type:'albums', id:'22', attributes:{name:'Night Market', recordLabel:'Example Records', copyright:'secret'},
        relationships:{tracks:{data:[['10', 0.4], ['11', 0.75], ['12', 1], ['13', 0.1]].map(([id, popularity]) =>
            ({type:'songs', id, meta:{popularity}}))}}, ...extra};
}
function fixture() {
    const calls = [];
    const window = {};
    window.top = window;
    const kit = {isAuthorized:true, storefrontId:'th', replies:{}, api:{
        async music(route, params, options) {
            calls.push(json({route, params, options}));
            const reply = kit.replies[route];
            if (typeof reply === 'function') return reply();
            if (!reply) throw {response:{status:404}};
            return reply;
        }
    }};
    const context = {location:{origin:'https://music.apple.com'}, window, MusicKit:{getInstance:() => kit}};
    const request = runInNewContext(script, context);
    return {kit, calls, send:async (...args) => json(await request(...args))};
}

test('song details, credits, analysis and album rank leave the player as plain text and numbers', async () => {
    const {send, calls, kit} = fixture();
    kit.replies['/v1/catalog/th/songs/11'] = {data:{data:[song()]}, response:{status:200, headers:{private:'x'}}};
    kit.replies['/v1/catalog/th/albums/22'] = {data:{data:[album()]}};
    const reply = await send('th', '11');
    assert.deepEqual(calls, [
        {route:'/v1/catalog/th/songs/11', params:{include:'albums,artists,credits,audio-analysis'},
            options:{fetchOptions:{method:'GET', cache:'no-store'}}},
        {route:'/v1/catalog/th/albums/22', params:{include:'tracks', 'meta[albums:tracks]':'popularity'},
            options:{fetchOptions:{method:'GET', cache:'no-store'}}}]);
    assert.deepEqual(reply, {ok:true, data:{
        id:'11', name:'Paper Lantern', artist:'The Example Band', album:'Night Market', composer:'A. Writer',
        genres:['Pop', 'Dance'], released:'1999-04-01', isrc:'USAAA9900001', durationInMillis:201000,
        track:3, disc:1, audioTraits:['atmos', 'lossless'], digitalMaster:true, artistId:'33',
        credits:[
            {kind:'performer', title:'PERFORMING ARTISTS', people:[
                {name:'Lead Singer', roles:['Lead Vocals', 'Guitar']}, {name:'Drummer', roles:['Drums']}]},
            {kind:'production-and-engineering', title:'PRODUCTION & ENGINEERING', people:[
                {name:'Desk Person', roles:['Mixing Engineer']}]}],
        tempo:117, key:{tonic:'F#', mode:'minor'}, energy:0.75, danceability:0.92, acousticness:0.5,
        label:'Example Records', albumRank:{rank:2, of:4}}});
    // A single song's own popularity is relative to itself and never leaves.
    assert.equal(JSON.stringify(reply).includes('popularity'), false);
    assert.equal(JSON.stringify(reply).includes('mzstatic'), false);
});

test('missing credits, analysis or album keep the details Apple did send', async () => {
    const {send, kit} = fixture();
    const bare = song({composerName:undefined, genreNames:['Music'], audioTraits:'lossless', isrc:'bad'});
    bare.relationships = {albums:{data:[{type:'albums', id:'22'}]}};
    kit.replies['/v1/catalog/th/songs/11'] = {data:{data:[bare]}};
    const reply = await send('th', '11');
    assert.equal(reply.ok, true);
    assert.deepEqual(reply.data.credits, []);
    assert.deepEqual(reply.data.audioTraits, []);
    for (const key of ['composer', 'genres', 'isrc', 'tempo', 'key', 'energy', 'label', 'albumRank', 'artistId'])
        assert.equal(key in reply.data, false, key);
});

test('analysis and ranks outside their ranges are dropped, never clamped', async () => {
    const {send, kit} = fixture();
    const odd = song();
    odd.relationships['audio-analysis'].data[0].attributes = {bpm:{main:9000}, key:{main:{tonic:'H', mode:'minor'}},
        energy:{main:1.5}, danceability:{main:'0.5'}, acousticness:{main:-0.1}};
    kit.replies['/v1/catalog/th/songs/11'] = {data:{data:[odd]}};
    kit.replies['/v1/catalog/th/albums/22'] = {data:{data:[album({relationships:{tracks:{data:[{id:'11', meta:{popularity:1}}, {id:'12'}]}}})]}};
    const reply = await send('th', '11');
    for (const key of ['tempo', 'key', 'energy', 'danceability', 'acousticness', 'albumRank'])
        assert.equal(key in reply.data, false, key);
    assert.equal(reply.data.label, 'Example Records');
});

test('control characters and direction overrides never reach the sheet', async () => {
    const {send, kit} = fixture();
    const bad = song({name:'Line\u2028break'});
    kit.replies['/v1/catalog/th/songs/11'] = {data:{data:[bad]}};
    assert.deepEqual(await send('th', '11'), {ok:false, status:502});
    const credit = song();
    credit.relationships.credits.data[0].relationships['credit-artists'].data[0].attributes.name = 'Evil\u202ename';
    kit.replies['/v1/catalog/th/songs/11'] = {data:{data:[credit]}};
    const reply = await send('th', '11');
    assert.deepEqual(reply.data.credits[0].people.map(p => p.name), ['Drummer']);
});

test('only a signed-in player in the same region reads one exact catalog song', async () => {
    const {send, calls, kit} = fixture();
    assert.deepEqual(await send('th', '011'), {ok:false, status:400});
    assert.deepEqual(await send('th', '11/credits'), {ok:false, status:400});
    assert.deepEqual(await send('TH', '11'), {ok:false, status:400});
    assert.deepEqual(await send('us', '11'), {ok:false, status:401});
    kit.isAuthorized = false;
    assert.deepEqual(await send('th', '11'), {ok:false, status:401});
    assert.deepEqual(calls, []);
    kit.isAuthorized = true;
    kit.replies['/v1/catalog/th/songs/11'] = {data:{data:[{...song(), id:'12'}]}};
    assert.deepEqual(await send('th', '11'), {ok:false, status:502});
    kit.replies['/v1/catalog/th/songs/11'] = {data:{data:[song(), song()]}};
    assert.deepEqual(await send('th', '11'), {ok:false, status:502});
    kit.replies['/v1/catalog/th/songs/11'] = {data:{errors:[{status:'404'}]}};
    assert.deepEqual(await send('th', '11'), {ok:false, status:502});
    delete kit.replies['/v1/catalog/th/songs/11'];
    assert.deepEqual(await send('th', '11'), {ok:false, status:404});
});

test('a sign-out during the album read fails the whole request', async () => {
    const {send, kit} = fixture();
    kit.replies['/v1/catalog/th/songs/11'] = {data:{data:[song()]}};
    kit.replies['/v1/catalog/th/albums/22'] = () => { kit.isAuthorized = false; return {data:{data:[album()]}}; };
    assert.deepEqual(await send('th', '11'), {ok:false, status:401});
});

test('a page that is not Apple Music refuses to run', async () => {
    const window = {};
    window.top = {};
    const request = runInNewContext(script, {location:{origin:'https://music.apple.com'}, window, MusicKit:{}});
    assert.deepEqual(json(await request('th', '11')), {ok:false, status:403});
    const other = {};
    other.top = other;
    const elsewhere = runInNewContext(script, {location:{origin:'https://evil.invalid'}, window:other, MusicKit:{}});
    assert.deepEqual(json(await elsewhere('th', '11')), {ok:false, status:403});
});

test('album rank uses complete pages and preserves the precision of close scores', async () => {
    const {send, kit} = fixture();
    const track = song(), release = album();
    track.relationships.artists.data[0].attributes = {name:'One Member'};
    track.relationships.albums.data[0].attributes = {recordLabel:'Night Records'};
    kit.replies['/v1/catalog/th/songs/11'] = {data:{data:[track]}};
    const partial = (await send('th', '11')).data;
    assert.equal(partial.label, 'Night Records');
    assert.equal(partial.artistName, 'One Member');
    kit.replies['/v1/catalog/th/albums/22'] = {data:{data:[release]}};
    const page = release.relationships.tracks;
    page.data[0].meta.popularity = 0.75003;
    assert.deepEqual((await send('th', '11')).data.albumRank, {rank:3, of:4});
    page.data[0].meta.popularity = 0.75;
    assert.deepEqual((await send('th', '11')).data.albumRank, {rank:2, of:4});
    page.next = '/next';
    assert.equal((await send('th', '11')).data.albumRank, undefined);
    delete page.next;
    release.attributes.trackCount = 6;
    assert.equal((await send('th', '11')).data.albumRank, undefined);
    release.attributes.trackCount = 1;
    page.data = [page.data[1]];
    assert.equal((await send('th', '11')).data.albumRank, undefined);
});
