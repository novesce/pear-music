// SPDX-License-Identifier: GPL-3.0-only
import {readFileSync} from 'node:fs';
import {runInNewContext} from 'node:vm';
import assert from 'node:assert/strict';
import test from 'node:test';

const script = readFileSync(new URL('../src/Apple/Session.js', import.meta.url), 'utf8');
const json = v => JSON.parse(JSON.stringify(v));
const market = '/v1/me/storefront';
const library = '/v1/me/library';
const page = '?limit=50&offset=0&include=catalog';
const playlists = library + '/playlists';
const favorite = '/v1/me/favorites?ids%5Bsongs%5D=11';
const privateList = {attributes:{name:'เพลงโปรด', isPublic:false}};
const tracks = {data:['11','22','11'].map(id => ({id,type:'songs'}))};
function fixture() {
    const calls = [];
    const window = {};
    window.top = window;
    const kit = {isAuthorized:true, storefrontId:'th', api:{
        async music(route, params, options) {
            calls.push(json({route, params, options}));
            if (typeof kit.reply === 'function') return kit.reply();
            return kit.reply;
        }
    }};
    const context = {location:{origin:'https://music.apple.com'}, window, MusicKit:{getInstance:() => kit}, URL, URLSearchParams};
    const request = runInNewContext(script, context);
    return {context, kit, calls, send:async (...args) => json(await request(...args))};
}

test('signed-in MusicKit supplies the subscriber region without returning account or request details', async () => {
    const {send, calls, kit} = fixture();
    kit.reply = {data:{data:[{id:'th', attributes:{private:'redact'}}]}, response:{status:200, headers:{private:'redact'}},
        request:{private:'redact'}};
    assert.deepEqual(await send('GET', market), {ok:true, data:{data:[{id:'th'}]}});
    assert.deepEqual(calls,[{route:market, params:{}, options:{fetchOptions:{method:'GET',cache:'no-store'}}}]);
    kit.reply = {data:{data:[{id:'TH'}]}};
    assert.deepEqual(await send('GET', market), {ok:false,status:502});
});

test('only display fields, safe links, playable IDs and a forward offset leave the player', async () => {
    const {send, calls, kit} = fixture();
    kit.reply = {data:{data:[{
        type:'library-songs', id:'i.abc', attributes:{name:'Song', artistName:'Artist', albumName:'Album', genreNames:[null,'','  Rock  ','secret'],
            artwork:{url:'https://is1.mzstatic.com/image/{w}x{h}.jpg?secret'}, durationInMillis:180000,
            playParams:{catalogId:11,private:'secret'},inFavorites:false},
        relationships:{catalog:{data:[{type:'songs',id:'11',attributes:{
            url:'https://music.apple.com/th/album/title/22?i=11&secret', private:'secret',
            artwork:{url:'https://mzstatic.com.invalid/secret'}
        }, relationships:{albums:{data:[{id:'22',private:'secret'}]}}}]}}
    }], next:'https://bad.invalid/secret?offset=50&extra=secret', private:'secret'}};
    const reply = await send('GET',library + '/songs' + page + '&extend=inFavorites',null);
    assert.equal(reply.ok,true);
    assert.equal(reply.data.next,'?offset=50');
    assert.deepEqual(calls[0].params,{limit:'50',offset:'0',include:'catalog',extend:'inFavorites'});
    const row = reply.data.data[0];
    assert.equal(row.id,'i.abc');
    assert.equal(row.attributes.inFavorites,false);
    assert.deepEqual(row.attributes.genreNames,['Rock']);
    assert.equal(row.attributes.playParams.catalogId,'11');
    assert.equal(row.attributes.artwork.url,'https://is1.mzstatic.com/image/320x320.jpg');
    const catalog = row.relationships.catalog.data[0];
    assert.equal(catalog.attributes.url,'https://music.apple.com/th/album/title/22?i=11');
    assert.equal(catalog.relationships.albums.data[0].id,'22');
    assert.equal(JSON.stringify(reply).includes('secret'),false);
    for (const next of ['?offset=0','?offset=1&offset=2','?secret','?offset=2147483648']) {
        kit.reply.data.next = next;
        assert.deepEqual(await send('GET',library + '/songs' + page),{ok:false,status:502});
    }
    assert.equal(calls.every(c => c.route === library + '/songs'),true);
});

test('albums, artists, playlists and live stations use constrained Apple routes', async () => {
    const {send,kit,calls} = fixture();
    kit.reply = {data:{data:[]}};
    for (const path of ['songs','playlists','albums','artists','playlists/p.x-2/tracks','albums/l.z/tracks','artists/r.x/albums'])
        assert.equal((await send('GET', library + '/' + path + page)).ok,true);
    kit.reply = {data:{data:[
        {id:'l.1',type:'library-albums',attributes:{name:'Constant Companions',artistName:'Jamie Paige',releaseDate:'2024-07-10',inFavorites:true}},
        {id:'p.1',type:'library-playlists',attributes:{name:'Favourite Songs'}}
    ]}};
    const recent = await send('GET', library + '/recently-added?limit=25&offset=0&include=catalog&extend=inFavorites');
    assert.equal(recent.ok, true);
    assert.equal(recent.data.data.length, 2);
    assert.equal(recent.data.data[0].attributes.releaseDate, '2024-07-10');
    assert.equal((await send('GET', library + '/recently-added?limit=50&offset=0&include=catalog')).ok, false);
    kit.reply = {data:{data:[]}};
    for (const path of ['playlists/pl.zz/tracks','artists/123/albums','albums/123/tracks'])
        assert.equal((await send('GET', '/v1/catalog/jp/' + path + '?limit=50&offset=50')).ok,true);
    kit.reply = {data:{data:[{id:'p.x',type:'library-playlists',attributes:{canEdit:false,name:'Favorite Songs'}}]}};
    for (const suffix of ['','&l=en-US']) {
        const reply = await send('GET',playlists + '?limit=100&offset=0' + suffix);
        assert.equal(reply.data.data[0].attributes.canEdit,false);
    }
    kit.reply = {data:{data:[{id:'ra.1',type:'stations',attributes:{isLive:true,stationProviderName:'Apple',
        url:'https://music.apple.com/jp/station/ra.1?extra'}}]}};
    const radio = await send('GET','/v1/catalog/jp/stations?filter%5Bfeatured%5D=apple-music-live-radio');
    assert.equal(calls.at(-1).params['filter[featured]'],'apple-music-live-radio');
    assert.equal(radio.data.data[0].attributes.url,'https://music.apple.com/jp/station/ra.1');
});

test('album previews keep track order and fail if the adapter would drop a track', async () => {
    const {kit, send} = fixture();
    const path = '/v1/catalog/th/albums/123/tracks?limit=50&offset=0';
    kit.reply = {data:{data:[{id:'42', type:'songs', attributes:{name:'One', durationInMillis:42100}}],
                       next:'/v1/catalog/th/albums/123/tracks?limit=50&offset=1'}};
    const first = await send('GET', path);
    assert.equal(first.data.next, '?offset=1');
    assert.equal(first.data.data[0].attributes.durationInMillis, 42100);
    kit.reply.data.data.push({id:'43', type:'unknown'});
    assert.equal((await send('GET', path)).ok, false);
    assert.equal((await send('GET', path + '&foo=1')).status, 400);
});

test('Cider-compatible editorial hubs (Home, New, Radio, Concerts) project safely and redact secrets', async () => {
    const {send, kit, calls} = fixture();
    // 1. Radio groupings
    kit.reply = {data:{data:[{relationships:{tabs:{data:[{relationships:{children:{data:[
        {attributes:{editorialElementKind:'316',name:''},relationships:{children:{data:[
            {attributes:{editorialElementKind:'383'},relationships:{contents:{data:[
                {type:'stations',id:'ra.978194965',attributes:{name:'Apple Music 1',isLive:true,
                    artwork:{url:'https://is1-ssl.mzstatic.com/image/{w}x{h}bb.jpg?secret'},private:'redact'}}
            ]}}}
        ]}}},
        {attributes:{editorialElementKind:'326',name:'Hear Nonstop Music'},relationships:{contents:{data:[
            {type:'stations',id:'ra.6825447412',attributes:{name:'Holiday Hits',
                artwork:{url:'https://is1-ssl.mzstatic.com/image/{w}x{h}bb.jpg'}}}
        ]}}}
    ]}}}]}}}]}};
    const radio = await send('GET', '/v1/editorial/auto/groupings?name=radio');
    assert.equal(radio.ok, true);
    assert.equal(calls.at(-1).route, '/v1/editorial/th/groupings');
    assert.equal(radio.data.shelves.length, 2);
    assert.equal(radio.data.shelves[0].kind, 'live-radio');
    assert.equal(radio.data.shelves[0].items[0].id, 'ra.978194965');
    assert.equal(radio.data.shelves[1].title, 'Hear Nonstop Music');
    assert.equal(JSON.stringify(radio).includes('secret'), false);
    assert.equal(JSON.stringify(radio).includes('redact'), false);

    // 2. Home recommendations
    kit.reply = {data:{data:[{attributes:{display:{kind:'MusicNotesHeroShelf'},
        title:{stringForDisplay:'Top Picks for You'}},relationships:{contents:{data:[
            {type:'stations',id:'ra.u-abc123',attributes:{name:'My Station'}}
        ]}}}]}};
    const home = await send('GET', '/v1/me/recommendations');
    assert.deepEqual(calls.at(-1), {route:'/v1/me/recommendations', params:{},
        options:{fetchOptions:{method:'GET',cache:'no-store'}}});
    const sent = calls.length;
    assert.equal((await send('GET', '/v1/me/recommendations?name=listen-now')).ok, false);
    assert.equal(calls.length, sent);
    assert.equal(home.ok, true);
    assert.equal(home.data.shelves[0].kind, 'hero');
    assert.equal(home.data.shelves[0].items[0].id, 'ra.u-abc123');

    // 3. Concerts hub
    kit.reply = {data:{results:{meta:{containers:{order:['concerts-this-week']}},
        containers:{'concerts-this-week':{name:'This Week',data:[
            {type:'concerts',id:'c.1',attributes:{name:'Live Tour',startDate:'2026-12-25T20:00:00Z'},
                relationships:{venues:{data:[{attributes:{name:'Arena',city:'Bangkok'}}]},
                               artists:{data:[{id:'12345',attributes:{name:'Artist'}}]}}}
        ]}}}}};
    const concerts = await send('GET', '/v1/concerts/auto/hub');
    assert.equal(concerts.ok, true);
    assert.equal(calls.at(-1).route, '/v1/concerts/th/hub');
    assert.equal(concerts.data.shelves[0].kind, 'concerts');
    assert.equal(concerts.data.shelves[0].items[0].subtitle, 'Arena · Bangkok');
    assert.equal(concerts.data.shelves[0].items[0].badge, '2026-12-25');
    assert.equal(concerts.data.shelves[0].items[0].catalogId, '12345');
});

test('return favorite flags and explicitly add or remove one song without retries', async () => {
    const {send,kit,calls} = fixture();
    kit.reply = {data:{data:[{id:'11',type:'songs',attributes:{name:'Private title',inFavorites:true}}]}};
    const flags = await send('GET','/v1/catalog/th/songs?ids=11,12&extend=inFavorites');
    assert.deepEqual(flags.data.data,[{type:'songs',id:'11',attributes:{inFavorites:true}}]);
    kit.reply = {response:{status:202}};
    for (const method of ['POST','DELETE']) {
        assert.deepEqual(await send(method,favorite),{ok:true,data:{}});
        const call = calls.at(-1);
        assert.equal(call.route,'/v1/me/favorites');
        assert.deepEqual(call.params,{'ids[songs]':'11'});
        assert.equal(call.options.method,method);
        assert.equal(call.options.fetchOptions.method,method);
    }
    kit.reply = {response:{status:429}};
    assert.deepEqual(await send('POST',favorite),{ok:false,status:429});
    assert.equal(calls.length,4);
});

test('library membership, adding a track and private playlist writes preserve explicit song order', async () => {
    const {send,kit,calls} = fixture();
    for (const type of ['songs','albums','music-videos']) {
        kit.reply = {data:{data:[{type:'library-'+type,id:'i.1',attributes:{name:'secret'}}]}};
        const check = await send('GET','/v1/catalog/th/' + type + '/11/library');
        assert.deepEqual(check.data.data,[{type:'library-'+type,id:'i.1'}]);
        kit.reply = {response:{status:202}};
        assert.equal((await send('POST',library+'?ids%5B'+type+'%5D=11')).ok,true);
        assert.deepEqual(calls.at(-1).params,{['ids['+type+']']:'11'});
    }
    kit.reply = {response:{status:201}, data:{data:[{type:'library-playlists',id:'p.x',attributes:{name:'secret'}}]}};
    for (const list of [privateList,{...privateList,relationships:{tracks}}]) {
        const saved = await send('POST',playlists,JSON.stringify(list));
        assert.deepEqual(saved.data.data,[{type:'library-playlists',id:'p.x'}]);
        const options = calls.at(-1).options.fetchOptions;
        assert.equal(options.method,'POST');
        assert.equal(options.headers['Content-Type'],'application/json');
        assert.deepEqual(JSON.parse(options.body),list);
    }
    kit.reply = {response:{status:204}};
    assert.equal((await send('POST',playlists+'/p.x/tracks',JSON.stringify(tracks))).ok,true);
    assert.equal(calls.at(-1).options.method, 'POST');
    assert.deepEqual(JSON.parse(calls.at(-1).options.fetchOptions.body),tracks);
});

test('indicate filtered playlist rows before a client can replace the full track sequence', async () => {
    const {send,kit} = fixture();
    kit.reply = {data:{data:[{type:'songs',id:'11'},{type:'unsupported',id:'bad'}]}};
    const reply = await send('GET',playlists+'/p.x/tracks'+page);
    assert.equal(reply.data.incomplete, true);
    assert.equal(reply.data.data.length, 1);
});

test('a creation receipt must identify exactly one library playlist before any append', async () => {
    const {send,kit} = fixture();
    const row = {type:'library-playlists',id:'p.x'};
    for (const data of [[],[row,row],[{...row,id:'p.x/tracks'}],[{...row,type:'songs'}]]) {
        kit.reply = {response:{status:201},data:{data}};
        assert.equal((await send('POST',playlists,JSON.stringify(privateList))).ok,false);
    }
});

test('malformed inputs never reach MusicKit and cannot broaden writes', async () => {
    const {calls,send} = fixture();
    for (const args of [
        ['GET','https://api.music.apple.com'+market],['GET','//invalid'],['GET',market+'?'],['GET',market+'?x=1'],
        ['GET',market,'{}'],['GET',library+'/songs'+page+'&offset=1'],['GET',playlists+'?limit=100&offset=2147483648'],
        ['GET',playlists+'/p.x%2f../tracks'+page],['GET','/v1/catalog/th/songs?ids=1,02&extend=inFavorites'],
        ['POST',favorite+',22'],['POST',favorite+'&ids%5Bsongs%5D=2'],['PUT',favorite],['POST',favorite,'{}'],
        ['DELETE',library+'?ids%5Bsongs%5D=1'],['POST',library+'?ids%5Bplaylists%5D=1'],
        ['POST',playlists,'{'],['POST',playlists,JSON.stringify({attributes:{name:'Public',isPublic:true}})],
        ['POST',playlists,JSON.stringify({...privateList,extra:'no'})],
        ['POST',playlists+'/p.x/tracks',JSON.stringify({data:Array(101).fill({type:'songs',id:'1'})})],
        ['POST',playlists+'/p.x/tracks',JSON.stringify({data:[]})],
        ['POST',playlists+'/p.x/tracks',JSON.stringify({data:[{type:'songs',id:'11',extra:'no'}]})],
        ['POST',playlists+'/p.x/tracks',JSON.stringify({data:[{type:'songs',id:'x'}]})]
    ]) assert.deepEqual(await send(...args),{ok:false,status:400});
    assert.equal(calls.length,0);
});

test('reject a foreign origin, frames, unsigned sessions, stale results and raw Apple errors', async () => {
    const {kit,send,calls,context} = fixture();
    context.location.origin = 'https://example.org';
    assert.equal((await send('POST',favorite)).status,403);
    context.location.origin = 'https://music.apple.com';
    context.window.top = {};
    assert.equal((await send('POST',favorite)).status,403);
    context.window.top = context.window;
    kit.isAuthorized = false;
    assert.equal((await send('POST',favorite)).status,401);
    assert.equal(calls.length,0);
    kit.isAuthorized = true;
    kit.reply = () => { kit.isAuthorized = false; return {data:{data:[{id:'th'}]}}; };
    assert.deepEqual(await send('GET',market),{ok:false,status:401});
    kit.isAuthorized = true;
    kit.reply = () => { throw new Error('private'); };
    assert.deepEqual(await send('GET',market),{ok:false,status:502});
    kit.reply = () => { throw {data:{response:{status:403}},message:'private'}; };
    assert.deepEqual(await send('GET',market),{ok:false,status:403});
    kit.reply = {data:{errors:[{title:'private'}]}};
    assert.deepEqual(await send('POST',favorite),{ok:false,status:502});
    kit.reply = {data:{data:Array(51).fill({})}};
    assert.deepEqual(await send('GET',library+'/songs'+page),{ok:false,status:502});
});

test('catalog formats use one exact song and return only known audio variants', async () => {
    const {kit, calls, send} = fixture();
    const route = '/v1/catalog/th/songs';
    const path = route + '?ids=11&extend=audioVariants';
    for (const args of [['POST',path], ['DELETE',path], ['GET',path,'{}'], ['GET',path + '&ids=12'],
        ['GET',path.replace('11','11,12')], ['GET',path.replace('11','01')],
        ['GET',path.replace('/th/','/us/')], ['GET',path + ',inFavorites']])
        assert.deepEqual(await send(...args), {ok:false,status:400});
    assert.equal(calls.length,0);

    const attributes = {inFavorites:true, title:'secret', audioVariants:[
        'lossless','unknown','dolby-atmos','lossless',{private:'secret'},'hi-res-lossless','dolby-audio','lossy-stereo']};
    const row = {type:'songs',id:'11',attributes,relationships:{secret:'secret'}};
    kit.reply = {data:{data:[row]}};
    const audioVariants = ['dolby-atmos','dolby-audio','hi-res-lossless','lossless','lossy-stereo'];
    assert.deepEqual(await send('GET',path),{ok:true,data:{data:[{type:'songs',id:'11',attributes:{audioVariants}}]}});
    assert.deepEqual(calls,[{route, params:{ids:'11',extend:'audioVariants'},options:{fetchOptions:{method:'GET',cache:'no-store'}}}]);
    for (const data of [{data:[{...row,id:'12'}]}, {data:[{...row,type:'albums'}]}, {data:[row,row]},
        {data:[row],next:'?offset=1'}, {data:[{...row,attributes:{audioVariants:'lossless'}}]}]) {
        kit.reply = {data};
        assert.deepEqual(await send('GET',path),{ok:false,status:502});
    }
    kit.reply = () => { kit.storefrontId = 'jp'; return {data:{data:[row]}}; };
    assert.deepEqual(await send('GET',path),{ok:false,status:401});
});

test('single catalog items expose only bounded public details in the current storefront', async () => {
    const {kit, calls, send} = fixture();
    const base = '/v1/catalog/th/';
    const attributes = {
        name:'  ดวงจันทร์  ', albumName:'Sky', artistName:'Artist', durationInMillis:123000,
        upc:'012345678905', isrc:'USAB12300001', inFavorites:true, playParams:{secret:'secret'},
        url:'https://music.apple.com/us/song/11?secret', artwork:{url:'private'}
    };
    for (const [type, fields] of [
        ['albums',{artistName:'Artist',upc:'012345678905'}],
        ['songs',{albumName:'Sky',artistName:'Artist',durationInMillis:123000,isrc:'USAB12300001'}],
        ['artists',{}]
    ]) {
        const route = base + type + '/11';
        kit.reply = {data:{data:[{type, id:'11', attributes, relationships:{library:'secret'}}], meta:{account:'private'}}};
        const expected = {name:'ดวงจันทร์',url:'https://music.apple.com/th/' + type.slice(0,-1) + '/11', ...fields};
        assert.deepEqual(await send('GET',route), {ok:true,data:{data:[{type,id:'11',attributes:expected}]}});
        assert.deepEqual(calls.at(-1), {route,params:{},options:{fetchOptions:{method:'GET',cache:'no-store'}}});
    }

    const route = base + 'songs/11';
    const row = {type:'songs',id:'11',attributes:{...attributes,artistName:'x'.repeat(513),
        albumName:'control\u202e',durationInMillis:1.5,isrc:'invalid'}};
    kit.reply = {data:{data:[row]}};
    assert.deepEqual((await send('GET',route)).data.data[0].attributes,
        {name:'ดวงจันทร์',url:'https://music.apple.com/th/song/11'});
    for (const data of [{data:[]},{data:[row,row]},{data:[{...row,id:'12'}]},{data:[{...row,type:'albums'}]},
        {data:[{...row,attributes:{name:'invalid\nname'}}]},{data:[{...row,attributes:[]}]},
        {data:[row],next:'?offset=1'}]) {
        kit.reply = {data};
        assert.deepEqual(await send('GET',route), {ok:false,status:502});
    }
    kit.reply = () => { kit.storefrontId = 'us'; return {data:{data:[row]}}; };
    assert.deepEqual(await send('GET',route), {ok:false,status:401});
});

test('catalog detail requests cannot extend the query, switch storefronts or access library routes', async () => {
    const {send, calls} = fixture();
    const base = '/v1/catalog/th/';
    const song = base + 'songs/11';
    for (const args of [['POST',song,'{}'],['DELETE',song],['GET',song,'{}'],['GET',song + '?include=library'],
        ['GET',song.replace('/th/','/jp/')],['GET',song + '/'],['GET',base + 'songs/1,2'],
        ['GET',base + 'albums/01'],['GET',base + 'artists/i.abc'],['GET',base + 'songs/0'],
        ['GET',base + 'songs/123456789012345678901'],['GET',base + 'playlists/11'],
        ['GET',base + 'songs/11%2flibrary'],['GET',base + 'library-songs/11']])
        assert.deepEqual(await send(...args), {ok:false,status:400});
    assert.equal(calls.length,0);
});

test('artist album lookup returns only one fixed page of public album fields', async () => {
    const {send, calls, kit} = fixture();
    const route = '/v1/catalog/th/artists/1244878938/albums';
    const path = route + '?limit=25&offset=0';
    for (const args of [['POST',path,'{}'], ['GET',path,'{}'], ['GET',path + '&extend=editorialNotes'],
        ['GET',path.replace('/th/','/jp/')], ['GET',path.replace('1244878938','r.123')],
        ['GET',path.replace('1244878938','01')], ['GET',path.replace('offset=0','offset=25')]])
        assert.deepEqual(await send(...args), {ok:false,status:400});
    assert.equal(calls.length, 0);
    const row = {type:'albums',id:'42',attributes:{name:'A', artistName:'Singer', upc:'012345678905',
        editorialNotes:{standard:'private'}, inFavorites:true, url:'https://invalid.example/secret'},
        relationships:{catalog:'private'}};
    const second = {type:'albums',id:'8',attributes:{name:'B',upc:'bad'}};
    kit.reply = {data:{data:[row,second],next:'https://invalid.example/secret?offset=25',meta:{private:true}}};
    assert.deepEqual(await send('GET',path), {ok:true, data:{data:[
        {type:'albums',id:'42',attributes:{name:'A',artistName:'Singer',upc:'012345678905',url:'https://music.apple.com/th/album/42'}},
        {type:'albums',id:'8',attributes:{name:'B',url:'https://music.apple.com/th/album/8'}}
    ]}});
    assert.deepEqual(calls,[{route,params:{limit:'25',offset:'0'},options:{fetchOptions:{method:'GET',cache:'no-store'}}}]);
    for (const data of [[row,{...row,id:'l.1'}], [{...row,type:'library-albums'}],
        [{...row,attributes:{}}], Array(26).fill(row)]) {
        kit.reply = {data:{data}};
        assert.deepEqual(await send('GET',path), {ok:false,status:502});
    }
    kit.reply = {data:{data:[]}};
    assert.deepEqual(await send('GET',path), {ok:true,data:{data:[]}});
    kit.reply = () => { kit.storefrontId = 'jp'; return {data:{data:[row]}}; };
    assert.deepEqual(await send('GET',path), {ok:false,status:401});
});

test('cloud playlist rename, remove track, and reorder tracks stay strictly scoped to private playlists', async () => {
    const {send, calls, kit} = fixture();
    kit.reply = {response:{status:204}};

    // Rename private playlist (PATCH)
    const renamed = await send('PATCH', playlists + '/p.my_list', JSON.stringify({attributes:{name:'Late Night'}}));
    assert.deepEqual(renamed, {ok:true, data:{}});
    assert.equal(calls.at(-1).route, playlists + '/p.my_list');
    assert.equal(calls.at(-1).options.method, 'PATCH');
    assert.deepEqual(JSON.parse(calls.at(-1).options.fetchOptions.body), {attributes:{name:'Late Night'}});

    // Reorder tracks (PUT)
    const order = {data:[{type:'library-songs',id:'i.a1'},{type:'songs',id:'42'}], expected:['42','i.a1']};
    const replies = [{data:{data:order.data.slice().reverse()}}, {status:204}, {data:{data:order.data}}];
    kit.reply = () => replies.shift();
    const reordered = await send('PUT', playlists + '/p.my_list/tracks', JSON.stringify(order));
    assert.deepEqual(reordered, {ok:true, data:{}});
    assert.equal(calls.at(-2).options.method, 'PUT');
    assert.deepEqual(JSON.parse(calls.at(-2).options.fetchOptions.body), {data:order.data});
    kit.reply = {response:{status:204}};

    // Remove track (DELETE)
    const removed = await send('DELETE', playlists + '/p.my_list/tracks?ids%5Blibrary-songs%5D=i.a1', null);
    assert.deepEqual(removed, {ok:true, data:{}});
    assert.equal(calls.at(-1).options.method, 'DELETE');
    assert.deepEqual(calls.at(-1).params, {'ids[library-songs]':'i.a1'});

    const before = calls.length;
    for (const bad of [
        ['PATCH', playlists + '/pl.catalog', JSON.stringify({attributes:{name:'No'}})],
        ['PATCH', playlists + '/p.my_list', JSON.stringify({attributes:{name:'   '}})],
        ['PATCH', playlists + '/p.my_list', JSON.stringify({attributes:{name:'x', isPublic:true}})],
        ['PUT', playlists + '/pl.catalog/tracks', JSON.stringify(order)],
        ['PUT', playlists + '/p.my_list/tracks', JSON.stringify({data:[]})],
        ['DELETE', playlists + '/pl.catalog/tracks?ids%5Bsongs%5D=42', null],
        ['DELETE', playlists + '/p.my_list/tracks?ids%5Bsongs%5D=42', '{}']
    ]) assert.deepEqual(await send(...bad), {ok:false, status:400});
    assert.equal(calls.length, before);
});

test('lyrics ask for translations and transliterations only in the one exact form', async () => {
    const {send, kit, calls} = fixture();
    const words = '/v1/catalog/th/songs/42/syllable-lyrics';
    const localized = '?extend=ttmlLocalizations&l%5Blyrics%5D=pt-BR&l%5Bscript%5D=en-Latn';
    const doc = '<tt><head><translations><translation><text for="L1">Hi</text></translation></translations></head></tt>';
    kit.reply = {data:{data:[{id:'42', type:'syllable-lyrics', attributes:{ttml:'<tt/>', ttmlLocalizations:doc, playParams:{secret:1}}}]}};
    assert.deepEqual(await send('GET', words + localized), {ok:true, data:{ttml:doc}});
    assert.deepEqual(calls.at(-1).params, {extend:'ttmlLocalizations', 'l[lyrics]':'pt-BR', 'l[script]':'en-Latn'});
    for (const lang of ['en', 'ja', 'es-419', 'fil'])
        assert.equal((await send('GET', words + localized.replace('pt-BR', lang))).ok, true);
    kit.reply = {data:{data:[{id:'42', type:'lyrics', attributes:{ttml:doc}}]}};
    assert.equal((await send('GET', '/v1/catalog/th/songs/42/lyrics')).ok, true);
    const before = calls.length;
    for (const bad of [
        '/v1/catalog/th/songs/42/lyrics' + localized,
        words + localized.replace('pt-BR', 'pt-br'),
        words + localized.replace('pt-BR', "en');x"),
        words + localized.replace('en-Latn', 'ja-Jpan'),
        words + '?l%5Blyrics%5D=en&extend=ttmlLocalizations&l%5Bscript%5D=en-Latn',
        words + localized + '&include=catalog',
        words + '?extend=ttmlLocalizations',
        '/v1/catalog/jp/songs/42/syllable-lyrics' + localized
    ]) assert.deepEqual(await send('GET', bad), {ok:false, status:400});
    assert.equal(calls.length, before);
});

test('a lyric document too large for Pear drops its transliterations, then its translations', async () => {
    const {send, kit} = fixture();
    const words = '/v1/catalog/th/songs/42/syllable-lyrics?extend=ttmlLocalizations&l%5Blyrics%5D=en&l%5Bscript%5D=en-Latn';
    // Invented filler: three UTF-8 bytes a character.
    const body = '<body><p>' + 'ก'.repeat(60000) + '</p></body>';
    const roman = '<transliterations><transliteration><text for="L1">' + 'k'.repeat(50000) + '</text></transliteration></transliterations>';
    const trans = '<translations><translation><text for="L1">' + 'h'.repeat(50000) + '</text></translation></translations>';
    const reply = ttml => { kit.reply = {data:{data:[{id:'42', attributes:{ttmlLocalizations:ttml}}]}}; };
    reply('<tt><head>' + trans + roman + '</head>' + body + '</tt>');
    let got = await send('GET', words);
    assert.equal(got.ok, true);
    assert.equal(got.data.ttml.includes('<transliterations>'), false);
    assert.equal(got.data.ttml.includes('<translations>'), true);
    reply('<tt><head>' + trans + roman + trans.replaceAll('h', 'j') + '</head>' + body + '</tt>');
    got = await send('GET', words);
    assert.equal(got.ok, true);
    assert.equal(got.data.ttml.includes('<transliterations>') || got.data.ttml.includes('hhh'), false);
    reply('<tt>' + '<body><p>' + 'ก'.repeat(90000) + '</p></body></tt>');
    assert.deepEqual(await send('GET', words), {ok:false, status:404});
});

test('a rejected lyric locale falls back to plain syllable timing in the same session', async () => {
    const {send, kit, calls} = fixture();
    const route = '/v1/catalog/th/songs/42/syllable-lyrics';
    const url = route + '?extend=ttmlLocalizations&l%5Blyrics%5D=fil&l%5Bscript%5D=en-Latn';
    const ttml = '<tt><body><p><span begin="1" end="2">Pebble</span></p></body></tt>';
    kit.reply = () => {
        if (calls.length === 1) throw {response:{status:400}};
        return {data:{data:[{attributes:{ttml}}]}};
    };
    assert.deepEqual(await send('GET', url), {ok:true, data:{ttml}});
    assert.equal(calls.length, 2);
    assert.equal(calls[1].route, route);
    assert.deepEqual(calls[1].params, {});
    kit.reply = () => { kit.isAuthorized = false; return {status:400}; };
    assert.deepEqual(await send('GET', url), {ok:false, status:401});
    assert.equal(calls.length, 3);
});

function longPlaylist(size, intercept = () => {}) {
    const {kit, calls, send, context} = fixture();
    const route = playlists + '/p.long/tracks';
    const ids = Array.from({length:size}, (_, i) => String(10000 + i));
    const order = {expected:ids, data:[...ids].reverse().map(id => ({id,type:'songs'}))};
    let written;
    kit.reply = () => {
        const call = calls.at(-1);
        assert.equal(call.route, route);
        if (call.options.method === 'PUT') {
            assert.equal(written, undefined);
            written = JSON.parse(call.options.fetchOptions.body);
            assert.deepEqual(written, {data:order.data});
            return intercept({put:true,kit}) ?? {status:204};
        }
        assert.equal(call.options.fetchOptions.cache, 'no-store');
        const start = Number(call.params.offset);
        const source = written ? written.data.map(t => t.id) : ids;
        const end = Math.min(source.length, start + Number(call.params.limit));
        const page = {
            data:source.slice(start,end).map(id => ({
                type:'library-songs', id:'i.' + id,
                relationships:{catalog:{data:[{type:'songs',id}]}}
            })),
            meta:{total:source.length}
        };
        if (end < source.length) page.next = route + '?offset=' + end;
        return intercept({page, start, after:!!written, kit}) ?? {status:200,data:page};
    };
    return {context, calls, order, run:() => send('PUT', route, JSON.stringify(order)),
        writes:() => calls.filter(c => c.options.method === 'PUT').length};
}

test('long playlists validate the entire sequence twice around one replacement', async () => {
    for (const size of [100,101,250,1001]) {
        const p = longPlaylist(size);
        assert.deepEqual(await p.run(), {ok:true,data:{}});
        assert.equal(p.calls.length, 2*Math.ceil(size/100) + 1);
        assert.equal(p.writes(), 1);
    }
});

test('changing any reviewed ID or repeating one is rejected before contacting MusicKit', async () => {
    for (const mutate of [
        o => o.data.pop(), o => o.data[104].id = '4321', o => o.data[90] = o.data[100],
        o => o.expected[17] = o.expected[3], o => o.data[9].type = 'albums'
    ]) {
        const p = longPlaylist(201);
        mutate(p.order);
        assert.deepEqual(await p.run(), {ok:false,status:400});
        assert.equal(p.calls.length,0);
    }
});

test('a changed late page, incomplete relationship or account change cancels without writing', async () => {
    for (const mutate of [
        page => page.data.reverse(), page => page.data.pop(), page => page.meta.total++,
        page => page.incomplete = true, page => page.next = 'https://foreign.invalid' + page.next,
        page => delete page.next, page => page.next = '?offset=100', page => page.data[0].type='music-videos'
    ]) {
        const p = longPlaylist(241, ({page,start}) => { if (start === 100) mutate(page); });
        assert.deepEqual(await p.run(), {ok:false,status:409});
        assert.equal(p.writes(),0);
    }
    const p = longPlaylist(145, ({start,kit}) => { if (start === 100) kit.storefrontId = 'gb'; });
    assert.deepEqual(await p.run(), {ok:false,status:401});
    assert.equal(p.writes(),0);
});

test('a stalled final validation page cannot dispatch after the preflight deadline', async () => {
    let now = 0;
    const p = longPlaylist(121, ({start}) => { if (start === 100) now = 70000; });
    p.context.performance = {now:() => now};
    assert.deepEqual(await p.run(), {ok:false,status:408});
    assert.equal(p.writes(),0);
});

test('partial readback or failed replacement never triggers a second write', async () => {
    for (const err of [false,true]) {
        const p = longPlaylist(201, ({put,page,after,start}) => {
            if (put && err) return {status:413};
            if (after && start === 100) page.data.pop();
        });
        assert.deepEqual(await p.run(), {ok:false,status:err ? 413 : 502});
        assert.equal(p.writes(),1);
    }
});
