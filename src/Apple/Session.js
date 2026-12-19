// SPDX-License-Identifier: GPL-3.0-only
// Evaluate in the dedicated Apple player. The page owns authorization. Only
// the projections consumed by Apple's collection readers in C# leave it.
(async (method, path, body = null) => {
    const fail = status => ({ok:false, status});
    if (location.origin !== 'https://music.apple.com' || window !== window.top) return fail(403);
    if (typeof path !== 'string' || path.length > 2048 || /[^!-~]/.test(path)) return fail(400);
    const [route, query = '', extra] = path.split('?');
    if (extra !== undefined || path.endsWith('?')) return fail(400);
    const number = /^[1-9][0-9]{0,19}$/;
    const libSong = /^i\.[\w-]{1,126}$/;
    const privatePlaylistRoute = /^\/v1\/me\/library\/playlists\/p\.[\w-]{1,126}$/;
    const playlistTracks = /^\/v1\/me\/library\/playlists\/p\.[\w-]{1,126}\/tracks$/;
    const playlists = '/v1/me/library/playlists';
    const favorites = '/v1/me/favorites';
    const storefront = '/v1/me/storefront';
    const flags = /^\/v1\/catalog\/[a-z]{2}\/songs$/.test(route);
    const variants = flags && /^ids=[1-9][0-9]{0,19}&extend=audioVariants$/.test(query);
    const detail = /^\/v1\/catalog\/([a-z]{2})\/(songs|albums|artists)\/([1-9][0-9]{0,19})$/.exec(route);
    const artistAlbums = query === 'limit=25&offset=0' &&
        /^\/v1\/catalog\/([a-z]{2})\/artists\/[1-9][0-9]{0,19}\/albums$/.exec(route);
    const membership = /^\/v1\/catalog\/[a-z]{2}\/(songs|albums|music-videos)\/[1-9][0-9]{0,19}\/library$/.test(route);
    // Timed lyrics for the playing song, word by word where Apple has them.
    const lyrics = /^\/v1\/catalog\/([a-z]{2})\/songs\/[1-9][0-9]{0,19}\/(syllable-lyrics|lyrics)$/.exec(route);
    // Match the exact routes emitted by AppleApi. Reject unknown query fields,
    // duplicate IDs in writes, unrelated operations and untrusted next URLs.
    function readable() {
        if (artistAlbums) return true;
        if (lyrics) return !query;
        if (route === storefront || membership || detail) return !query;
        if (flags) return variants || /^ids=[1-9][0-9]{0,19}(,[1-9][0-9]{0,19}){0,49}&extend=inFavorites$/.test(query);
        if (/^\/v1\/catalog\/[a-z]{2}\/stations$/.test(route))
            return query === 'filter%5Bfeatured%5D=apple-music-live-radio';
        if (route === playlists && /^limit=100&offset=[0-9]{1,10}(&l=en-US)?$/.test(query)) return true;
        if (playlistTracks.test(route) ||
            /^\/v1\/me\/library\/(songs|playlists|albums|artists|albums\/l\.[\w-]{1,126}\/tracks|artists\/r\.[\w-]{1,126}\/albums)$/.test(route))
            return /^limit=50&offset=[0-9]{1,10}&include=catalog(&extend=inFavorites)?$/.test(query);
        return /^\/v1\/catalog\/[a-z]{2}\/(playlists\/pl\.[\w-]{1,125}\/tracks|albums\/[1-9][0-9]{0,19}\/tracks|artists\/[1-9][0-9]{0,19}\/albums)$/.test(route)
            && /^limit=50&offset=[0-9]{1,10}$/.test(query);
    }
    const only = (obj, ...keys) => !!obj && typeof obj === 'object' && !Array.isArray(obj) &&
        Object.keys(obj).length === keys.length && keys.every(k => Object.hasOwn(obj, k));
    const tracks = list => only(list, 'data') && Array.isArray(list.data) && list.data.length > 0 &&
        list.data.every(t => only(t, 'type', 'id') && t.type === 'songs' && typeof t.id === 'string' && number.test(t.id));
    const editableTracks = list => only(list, 'data') && Array.isArray(list.data) && list.data.length > 0 &&
        list.data.length <= 100 && list.data.every(t => only(t, 'type', 'id') && typeof t.id === 'string' &&
            ((t.type === 'songs' && number.test(t.id)) || (t.type === 'library-songs' && libSong.test(t.id))));
    function renamePayload(obj) {
        if (!only(obj, 'attributes')) return false;
        const a = obj.attributes;
        return only(a, 'name') && typeof a.name === 'string' && a.name.trim().length > 0 &&
            a.name.length <= 120 && !/[\x00-\x1f\x7f-\x9f]/.test(a.name);
    }
    function privatePlaylist(obj) {
        if (!only(obj, 'attributes') && !(only(obj, 'attributes', 'relationships') &&
            only(obj.relationships, 'tracks') && tracks(obj.relationships.tracks))) return false;
        const a = obj.attributes;
        return only(a, 'name', 'isPublic') && a.isPublic === false && typeof a.name === 'string' &&
            a.name.trim().length > 0 && !/[\x00-\x1f\x7f-\x9f]/.test(a.name);
    }
    const fetchOptions = {method, cache:'no-store'};
    if (method === 'GET') {
        if (body !== null || !readable()) return fail(400);
    } else if (route === favorites) {
        if ((method !== 'POST' && method !== 'DELETE') || body !== null ||
            !/^ids%5Bsongs%5D=[1-9][0-9]{0,19}$/.test(query)) return fail(400);
    } else if (route === '/v1/me/library') {
        if (method !== 'POST' || body !== null ||
            !/^ids%5B(songs|albums|music-videos)%5D=[1-9][0-9]{0,19}$/.test(query)) return fail(400);
    } else if (method === 'PATCH' && privatePlaylistRoute.test(route)) {
        if (query || typeof body !== 'string' || body.length > 4096) return fail(400);
        let data;
        try { data = JSON.parse(body); } catch { return fail(400); }
        if (!renamePayload(data)) return fail(400);
        fetchOptions.body = JSON.stringify(data);
        fetchOptions.headers = {'Content-Type':'application/json'};
    } else if (method === 'PUT' && playlistTracks.test(route)) {
        if (query || typeof body !== 'string' || body.length > 1048576) return fail(400);
        let data;
        try { data = JSON.parse(body); } catch { return fail(400); }
        if (!editableTracks(data)) return fail(400);
        fetchOptions.body = JSON.stringify(data);
        fetchOptions.headers = {'Content-Type':'application/json'};
    } else if (method === 'DELETE' && playlistTracks.test(route)) {
        if (body !== null ||
            !(/^ids%5Bsongs%5D=[1-9][0-9]{0,19}$/.test(query) ||
              /^ids%5Blibrary-songs%5D=i\.[\w-]{1,126}$/.test(query))) return fail(400);
    } else {
        if (method !== 'POST' || query || typeof body !== 'string' || body.length > 1048576) return fail(400);
        let data;
        try { data = JSON.parse(body); } catch { return fail(400); }
        if (!(route === playlists ? privatePlaylist(data) : playlistTracks.test(route) && tracks(data))) return fail(400);
        fetchOptions.body = JSON.stringify(data);
        fetchOptions.headers = {'Content-Type':'application/json'};
    }
    const params = Object.fromEntries(new URLSearchParams(query));
    if (Number(params.offset) > 2147483647) return fail(400);

    function link(raw, id, artwork = false) {
        if (typeof raw !== 'string' || raw.length > 2048 || /[\\\x00-\x1f]/.test(raw)) return '';
        try {
            const u = new URL(raw.replaceAll('{w}', '320').replaceAll('{h}', '320'));
            if (u.protocol !== 'https:' || u.username || u.password || u.port) return '';
            const path = u.origin + u.pathname;
            if (artwork) return /^([a-z0-9-]+\.)+mzstatic\.com$/.test(u.hostname) ? path : '';
            if (u.origin !== location.origin || !id) return '';
            if (/^\/[a-z]{2}\/(song|station)\//.test(u.pathname) && u.pathname.endsWith('/' + id)) return path;
            if (/^\/[a-z]{2}\/album\//.test(u.pathname) && u.searchParams.get('i') === id) return path + '?i=' + id;
        } catch {}
        return '';
    }
    function item(row, nested = false) {
        const type = row?.type;
        if (typeof type !== 'string' || !/^((library-)?(songs|playlists|albums|artists|music-videos)|stations)$/.test(type))
            return null;
        const id = typeof row.id === 'string' && /^[\w.-]{1,128}$/.test(row.id) ? row.id : '';
        const out = {type, id};
        if (membership || method !== 'GET') return out;
        const a = row.attributes;
        const attrs = {};
        if (typeof a?.inFavorites === 'boolean') attrs.inFavorites = a.inFavorites;
        if (flags) return {...out, attributes:attrs};
        for (const k of ['name','artistName','albumName','curatorName','stationProviderName'])
            if (typeof a?.[k] === 'string') attrs[k] = a[k].slice(0,512);
        for (const k of ['canEdit','isLive'])
            if (typeof a?.[k] === 'boolean') attrs[k] = a[k];
        if (typeof a?.editorialNotes?.tagline === 'string') attrs.editorialNotes = {tagline:a.editorialNotes.tagline.slice(0,512)};
        if (Number.isFinite(a?.durationInMillis)) attrs.durationInMillis = a.durationInMillis;
        const catalogId = String(a?.playParams?.catalogId);
        if (number.test(catalogId)) attrs.playParams = {catalogId};
        const art = link(a?.artwork?.url, id, true);
        if (art) attrs.artwork = {url:art};
        const url = link(a?.url, id);
        if (url) attrs.url = url;
        out.attributes = attrs;
        const relations = {};
        const album = String(row.relationships?.albums?.data?.[0]?.id);
        if (number.test(album)) relations.albums = {data:[{id:album}]};
        const catalog = !nested && item(row.relationships?.catalog?.data?.[0], true);
        if (catalog) relations.catalog = {data:[catalog]};
        if (relations.albums || catalog) out.relationships = relations;
        return out;
    }
    const statusOf = result => result?.response?.status ?? result?.status;
    const failed = status => fail(Number.isInteger(status) && status >= 400 && status < 600 ? status : 502);
    try {
        const kit = globalThis.MusicKit?.getInstance?.();
        const country = kit?.storefrontId;
        const current = () => kit?.isAuthorized === true && kit === globalThis.MusicKit?.getInstance?.() &&
            kit.storefrontId === country;
        if (!current()) return fail(401);
        if (variants && route !== '/v1/catalog/' + country + '/songs') return fail(400);
        const publicRegion = detail?.[1] || artistAlbums?.[1];
        if (publicRegion && publicRegion !== country) return fail(400);
        if (lyrics && lyrics[1] !== country) return fail(400);
        // MusicKit v3 takes URL parameters separately from fetch options.
        // Never retry a mutation or follow an arbitrary response link.
        // The Apple Music page reads the HTTP method directly from options.
        // Keep the SDK's nested options too, without issuing a second write.
        const options = (route === favorites || method === 'PATCH' || method === 'PUT' || method === 'DELETE')
            ? {method, fetchOptions} : {fetchOptions};
        const result = await kit.api.music(route, params, options);
        if (!current()) return fail(401);
        const page = result?.data;
        const status = statusOf(result);
        if (status !== undefined && !(status >= 200 && status < 300) || page?.errors?.length) return failed(status);
        if (method !== 'GET' && route !== playlists)
            return status >= 200 && status < 300 ? {ok:true, data:{}} : fail(502);
        if (!Array.isArray(page?.data) || page.data.length > Number(params.limit ?? 100)) return fail(502);
        function publicItem(row) {
            const type = detail ? detail[2] : 'albums';
            const id = row?.id, a = row?.attributes;
            if (row?.type !== type || typeof id !== 'string' || !number.test(id) || (detail && id !== detail[3]) ||
                !a || typeof a !== 'object' || Array.isArray(a)) return null;
            const attributes = {url:location.origin + '/' + country + '/' + type.slice(0, -1) + '/' + id};
            function text(key) {
                const s = a[key];
                if (typeof s === 'string' && s.length <= 512 && s.trim() &&
                    !/[\x00-\x1f\x7f-\x9f\u2028-\u202e\u2066-\u2069]/.test(s)) attributes[key] = s.trim();
            }
            text('name');
            if (!attributes.name) return null;
            if (type !== 'artists') text('artistName');
            if (type === 'albums' && typeof a.upc === 'string' && /^[0-9]{8,14}$/.test(a.upc))
                attributes.upc = a.upc;
            if (type === 'songs') {
                text('albumName');
                if (Number.isInteger(a.durationInMillis) && a.durationInMillis > 0 && a.durationInMillis <= 86400000)
                    attributes.durationInMillis = a.durationInMillis;
                if (typeof a.isrc === 'string' && /^[A-Z]{2}[A-Z0-9]{3}[0-9]{7}$/.test(a.isrc))
                    attributes.isrc = a.isrc;
            }
            return {type, id, attributes};
        }
        if (lyrics) {
            // Only the TTML document leaves the page.
            const a = page.data[0]?.attributes;
            const ttml = typeof a?.ttml === 'string' ? a.ttml : a?.ttmlLocalizations;
            if (page.data.length !== 1 || typeof ttml !== 'string' || !ttml.startsWith('<') || ttml.length > 262144)
                return fail(404);
            return {ok:true, data:{ttml}};
        }
        if (publicRegion) {
            // Public plugin reads exclude the library projection and any pagination.
            if (detail && (page.next != null || page.data.length !== 1)) return fail(502);
            const rows = Array.from(page.data, publicItem);
            if (rows.includes(null)) return fail(502);
            return {ok:true, data:{data:rows}};
        }
        if (variants) {
            if (page.next != null || page.data.length > 1) return fail(502);
            if (!page.data.length) return {ok:true, data:{data:[]}};
            const row = page.data[0];
            if (row?.type !== 'songs' || row.id !== params.ids) return fail(502);
            const values = row.attributes?.audioVariants ?? [];
            if (!Array.isArray(values) || values.length > 32) return fail(502);
            const audioVariants = ['dolby-atmos','dolby-audio','hi-res-lossless','lossless','lossy-stereo']
                .filter(key => values.includes(key));
            return {ok:true, data:{data:[{type:'songs', id:params.ids, attributes:{audioVariants}}]}};
        }
        if (route === storefront) {
            const region = page.data[0]?.id;
            if (page.data.length !== 1 || typeof region !== 'string' || !/^[a-z]{2}$/.test(region)) return fail(502);
            return {ok:true, data:{data:[{id:region}]}};
        }
        const data = {data:page.data.map(row => item(row)).filter(Boolean)};
        if (membership && data.data.length !== page.data.length) return fail(502);
        if (page.next != null) {
            if (typeof page.next !== 'string' || page.next.length > 4096) return fail(502);
            const offsets = new URL(page.next, location.origin).searchParams.getAll('offset');
            if (offsets.length !== 1 || !/^[0-9]{1,10}$/.test(offsets[0]) ||
                Number(offsets[0]) <= Number(params.offset ?? 0) || Number(offsets[0]) > 2147483647) return fail(502);
            data.next = '?offset=' + offsets[0];
        }
        return {ok:true, data};
    } catch (error) { return failed(statusOf(error) ?? statusOf(error?.data)); }
})
