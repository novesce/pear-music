// SPDX-License-Identifier: GPL-3.0-only
// Evaluate in the dedicated Apple player. The page owns authorization. Only
// the display data consumed by Pear leaves the page.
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
    const albumTracks = /^\/v1\/catalog\/[a-z]{2}\/albums\/[1-9][0-9]{0,19}\/tracks$/.test(route);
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
    // Cider-compatible Apple Music editorial hubs: Home (recommendations), New (music), Radio (radio), Concerts.
    const editorialHome = route === '/v1/me/recommendations' && !query;
    const editorialGrouping = (query === 'name=music' || query === 'name=radio')
        ? /^\/v1\/editorial\/([a-z]{2}|auto)\/groupings$/.exec(route) : null;
    const editorialConcerts = !query ? /^\/v1\/concerts\/([a-z]{2}|auto)\/hub$/.exec(route) : null;
    const editorialKind = editorialHome ? 'home'
        : editorialGrouping ? (query === 'name=radio' ? 'radio' : 'new')
        : editorialConcerts ? 'concerts' : '';
    // Match the exact routes emitted by AppleApi. Reject unknown query fields,
    // duplicate IDs in writes, unrelated operations and untrusted next URLs.
    function readable() {
        if (editorialKind) return true;
        if (artistAlbums) return true;
        // Word timing may ask for translations into one language and Latin
        // transliterations, in exactly this form.
        if (lyrics) return !query || (lyrics[2] === 'syllable-lyrics' &&
            /^extend=ttmlLocalizations&l%5Blyrics%5D=[a-z]{2,3}(-([A-Z]{2}|[0-9]{3}))?&l%5Bscript%5D=en-Latn$/.test(query));
        if (route === storefront || membership || detail) return !query;
        if (flags) return variants || /^ids=[1-9][0-9]{0,19}(,[1-9][0-9]{0,19}){0,49}&extend=inFavorites$/.test(query);
        if (/^\/v1\/catalog\/[a-z]{2}\/stations$/.test(route))
            return query === 'filter%5Bfeatured%5D=apple-music-live-radio';
        if (route === playlists && /^limit=100&offset=[0-9]{1,10}(&l=en-US)?$/.test(query)) return true;
        if (route === '/v1/me/library/recently-added')
            return /^limit=25&offset=[0-9]{1,10}&include=catalog(&extend=inFavorites)?$/.test(query);
        if (playlistTracks.test(route) ||
            /^\/v1\/me\/library\/(songs|playlists|albums|artists|albums\/l\.[\w-]{1,126}\/tracks|artists\/r\.[\w-]{1,126}\/albums)$/.test(route))
            return /^limit=50&offset=[0-9]{1,10}&include=catalog(&extend=inFavorites)?$/.test(query);
        return (albumTracks || /^\/v1\/catalog\/[a-z]{2}\/(playlists\/pl\.[\w-]{1,125}\/tracks|artists\/[1-9][0-9]{0,19}\/albums)$/.test(route))
            && /^limit=50&offset=[0-9]{1,10}$/.test(query);
    }
    const only = (obj, ...keys) => !!obj && typeof obj === 'object' && !Array.isArray(obj) &&
        Object.keys(obj).length === keys.length && keys.every(k => Object.hasOwn(obj, k));
    const tracks = list => only(list, 'data') && Array.isArray(list.data) && list.data.length > 0 &&
        list.data.length <= 100 && list.data.every(t => only(t, 'type', 'id') && t.type === 'songs' && typeof t.id === 'string' && number.test(t.id));
    // A PUT replaces the complete sequence. The native client supplies the
    // reviewed order separately. Neither the precondition nor any identity
    // outside that order may reach the write endpoint.
    const maxTracks = 262144;
    let reorder;
    function validReorder(list) {
        if (!only(list, 'data', 'expected') || !Array.isArray(list.data) || !Array.isArray(list.expected) ||
            list.data.length < 2 || list.data.length > maxTracks || list.expected.length !== list.data.length)
            return false;
        const remaining = new Set(list.expected);
        if (remaining.size !== list.expected.length) return false;
        for (const t of list.data) {
            if (!only(t, 'type', 'id') || typeof t.id !== 'string' ||
                !((t.type === 'songs' && number.test(t.id)) || (t.type === 'library-songs' && libSong.test(t.id))) ||
                !remaining.delete(t.id)) return false;
        }
        return true;
    }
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
        if (query || typeof body !== 'string' || body.length > 80 * 1024 * 1024) return fail(400);
        try { reorder = JSON.parse(body); } catch { return fail(400); }
        if (!validReorder(reorder)) return fail(400);
        fetchOptions.body = JSON.stringify({data:reorder.data});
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
        for (const k of ['name','artistName','albumName','curatorName','stationProviderName','releaseDate'])
            if (typeof a?.[k] === 'string') attrs[k] = a[k].slice(0,512);
        for (const k of ['canEdit','isLive'])
            if (typeof a?.[k] === 'boolean') attrs[k] = a[k];
        if (Array.isArray(a?.genreNames)) {
            const genre = a.genreNames.find(v => typeof v === 'string' && v.trim());
            if (genre) attrs.genreNames = [genre.trim().slice(0, 96)];
        }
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
        if (editorialGrouping && editorialGrouping[1] !== 'auto' && editorialGrouping[1] !== country) return fail(400);
        if (editorialConcerts && editorialConcerts[1] !== 'auto' && editorialConcerts[1] !== country) return fail(400);
        if (editorialKind) {
            const safeStr = (v, max = 180) => typeof v === 'string'
                ? v.replace(/[\x00-\x1f\x7f-\x9f]/g, '').trim().slice(0, max) : '';
            const pickArt = (a, sz = '320') => {
                const raw = a?.artwork?.url || a?.editorialArtwork?.subscriptionHero?.url ||
                    a?.editorialArtwork?.storeFlowcase?.url || a?.editorialArtwork?.superHeroWide?.url ||
                    a?.editorialArtwork?.bannerUber?.url || a?.editorialArtwork?.staticDetailSquare?.url || '';
                if (!raw) return '';
                return link(raw.replaceAll('{w}', sz).replaceAll('{h}', sz).replaceAll('{f}', 'jpg').replaceAll('{c}', 'cc'), '', true);
            };
            const projectEditorialItem = (row, fallbackBadge = '', fallbackArt = '') => {
                if (!row || typeof row !== 'object') return null;
                const type = typeof row.type === 'string' ? row.type : '';
                if (!/^(songs|albums|playlists|stations|artists|music-videos|uploaded-videos|library-songs|library-albums|library-playlists|editorial-items|concerts)$/.test(type))
                    return null;
                const id = typeof row.id === 'string' && /^[\w.:-]{1,92}$/.test(row.id) ? row.id : '';
                const a = row.attributes || {};
                const cat = row.relationships?.catalog?.data?.[0];
                const catA = cat?.attributes || {};
                const name = safeStr(a.name || catA.name || a.title?.stringForDisplay || a.editorialNotes?.name || fallbackBadge);
                if (!name) return null;
                let subtitle = safeStr(a.artistName || catA.artistName || a.curatorName || a.stationProviderName || a.editorialNotes?.short || a.editorialNotes?.tagline || '');
                let badge = safeStr(fallbackBadge || a.designBadge || a.designTag || '', 60);
                let art = pickArt(a) || pickArt(catA) || fallbackArt;
                let catalogId = String(a.playParams?.catalogId || cat?.id || '');
                if (!number.test(catalogId)) catalogId = '';
                if (type === 'concerts') {
                    const venue = row.relationships?.venues?.data?.[0]?.attributes;
                    const artist = row.relationships?.artists?.data?.[0];
                    if (venue) {
                        const vn = safeStr(venue.name, 90);
                        const vc = safeStr(venue.city || venue.address?.city || '', 60);
                        subtitle = vn && vc ? `${vn} · ${vc}` : (vn || vc || subtitle);
                    }
                    if (!badge && typeof a.startDate === 'string') badge = safeStr(a.startDate.slice(0, 10), 24);
                    if (!art && artist?.attributes) art = pickArt(artist.attributes);
                    if (!catalogId && artist?.id && number.test(String(artist.id))) catalogId = String(artist.id);
                }
                const out = {type, id, name};
                if (catalogId) out.catalogId = catalogId;
                if (subtitle) out.subtitle = subtitle;
                if (badge) out.badge = badge;
                if (art) out.art = art;
                if (a.isLive === true) out.isLive = true;
                return out;
            };
            // Personalized recommendations use the bare endpoint. The web
            // storefront rejects name=listen-now with HTTP 400.
            const reqParams = editorialKind === 'home' ? {} : editorialKind === 'new' ? {
                'art[url]': 'f',
                extend: 'artistUrl,editorialArtwork,plainEditorialNotes',
                'fields[albums]': 'artistName,artistUrl,artwork,contentRating,editorialArtwork,plainEditorialNotes,name,playParams,releaseDate,url,trackCount',
                'fields[artists]': 'name,url,artwork,editorialArtwork',
                'include[albums]': 'artists',
                'include[music-videos]': 'artists',
                'include[songs]': 'artists',
                name: 'music',
                'omit[resource:artists]': 'autos',
                platform: 'web',
                'relate[songs]': 'albums',
                tabs: 'subscriber'
            } : editorialKind === 'radio' ? {
                'art[url]': 'f',
                extend: 'editorialArtwork,artistUrl',
                'fields[artists]': 'name,url,artwork,editorialArtwork,genreNames,editorialNotes',
                'include[albums]': 'artists',
                'include[music-videos]': 'artists',
                'include[songs]': 'artists',
                name: 'radio',
                'omit[resource:artists]': 'relationships',
                platform: 'web'
            } : {
                'art[artists:url]': 'c',
                'art[url]': 'f',
                containers: 'concerts-this-week,concerts-next-week,popular-concerts,favorite-artists-concerts,all-upcoming-concerts,more-upcoming-concerts',
                extend: 'editorialArtwork,hero',
                'include[concerts]': 'venues,artists',
                'limit[concerts-next-week]': '12',
                'limit[concerts-this-week]': '12',
                'omit[resource]': 'autos',
                platform: 'web'
            };
            const actualRoute = editorialKind === 'home' ? '/v1/me/recommendations'
                : editorialKind === 'concerts' ? '/v1/concerts/' + country + '/hub'
                : '/v1/editorial/' + country + '/groupings';
            const res = await kit.api.music(actualRoute, reqParams, {fetchOptions});
            if (!current()) return fail(401);
            const st = statusOf(res);
            const raw = res?.data;
            if (st !== undefined && !(st >= 200 && st < 300) || raw?.errors?.length) return failed(st);
            const shelves = [];
            if (editorialKind === 'home') {
                const list = Array.isArray(raw?.data) ? raw.data : [];
                for (const sh of list) {
                    if (shelves.length >= 14) break;
                    const a = sh?.attributes || {};
                    const disp = a.display?.kind || '';
                    const title = safeStr(a.title?.stringForDisplay || a.titleWithoutName?.stringForDisplay || '');
                    const subtitle = safeStr(a.reason?.stringForDisplay || '');
                    const rawItems = Array.isArray(sh?.relationships?.contents?.data) ? sh.relationships.contents.data : [];
                    const items = [];
                    for (const it of rawItems) {
                        if (items.length >= 20) break;
                        const p = projectEditorialItem(it);
                        if (p) items.push(p);
                    }
                    if (!items.length) continue;
                    const kind = (disp === 'MusicNotesHeroShelf' || disp === 'MusicSuperHeroShelf') ? 'hero' : 'cards';
                    shelves.push({title: title || 'Recommended', subtitle, kind, items});
                }
            } else if (editorialKind === 'new' || editorialKind === 'radio') {
                const children = raw?.data?.[0]?.relationships?.tabs?.data?.[0]?.relationships?.children?.data;
                if (Array.isArray(children)) {
                    for (const ch of children) {
                        if (shelves.length >= 14) break;
                        const a = ch?.attributes || {};
                        const ek = String(a.editorialElementKind || '');
                        if (ek === '322' || ek === '488' || ek === '323') continue;
                        if (ek === '316' || ek === '385') {
                            const sub = Array.isArray(ch?.relationships?.children?.data) ? ch.relationships.children.data : [];
                            const items = [];
                            let liveRadio = false;
                            for (const sc of sub) {
                                if (items.length >= 20) break;
                                const sa = sc?.attributes || {};
                                const c0 = sc?.relationships?.contents?.data?.[0];
                                if (!c0) continue;
                                if (String(sa.editorialElementKind || '') === '383' || c0.type === 'stations') liveRadio = true;
                                const p = projectEditorialItem(c0, sa.designBadge || sa.name || '', pickArt(sa));
                                if (p) items.push(p);
                            }
                            if (!items.length) continue;
                            const kind = (editorialKind === 'radio' && liveRadio) ? 'live-radio' : 'hero';
                            shelves.push({title: safeStr(a.name || a.title || ''), subtitle: '', kind, items});
                        } else if (ek === '326' || ek === '387' || ek === '345' || ek === '327') {
                            const rawItems = Array.isArray(ch?.relationships?.contents?.data) ? ch.relationships.contents.data : [];
                            const items = [];
                            for (const it of rawItems) {
                                if (items.length >= 20) break;
                                const p = projectEditorialItem(it);
                                if (p) items.push(p);
                            }
                            if (!items.length) continue;
                            shelves.push({title: safeStr(a.name || a.title || 'Featured'), subtitle: '', kind: 'cards', items});
                        }
                    }
                }
            } else if (editorialKind === 'concerts') {
                const containers = raw?.results?.containers || {};
                const order = raw?.results?.meta?.containers?.order || Object.keys(containers);
                for (const cid of order) {
                    if (shelves.length >= 10) break;
                    const ct = containers[cid];
                    const rawItems = Array.isArray(ct?.data) ? ct.data : [];
                    const items = [];
                    for (const it of rawItems) {
                        if (items.length >= 20) break;
                        const p = projectEditorialItem(it);
                        if (p) items.push(p);
                    }
                    if (!items.length) continue;
                    shelves.push({title: safeStr(ct?.name || cid), subtitle: '', kind: 'concerts', items});
                }
            }
            return {ok: true, data: {shelves}};
        }
        // Re-read the live relationship, including later pages. Match catalog
        // IDs the same way as catalog.c, even when rows use library IDs.
        // Consume a cursor only as a checked count, never as a URL to fetch.
        // Leave time for dispatch and readback inside the native watchdog.
        // A throttled page must not wake up and write a timed-out edit.
        const clock = () => globalThis.performance?.now?.() ?? Date.now();
        const deadline = reorder && clock() + 30000 + 2000 * Math.ceil(reorder.data.length / 100);
        async function matchesOrder(after) {
            let offset = 0;
            while (offset < reorder.data.length) {
                if (!current() || (!after && clock() >= deadline)) return false;
                const response = await kit.api.music(route,
                    {limit:'100',offset:String(offset),include:'catalog'}, {fetchOptions:{method:'GET',cache:'no-store'}});
                const status = statusOf(response), page = response?.data;
                if (!current() || (status !== undefined && !(status >= 200 && status < 300)) ||
                    page?.errors?.length || page?.incomplete || !Array.isArray(page?.data) || !page.data.length ||
                    page.data.length > 100 || offset + page.data.length > reorder.data.length ||
                    (page.meta?.total != null && page.meta.total !== reorder.data.length)) return false;
                for (const row of page.data) {
                    if (row?.type !== 'songs' && row?.type !== 'library-songs') return false;
                    const expected = after ? reorder.data[offset].id : reorder.expected[offset];
                    const catalog = row.type === 'songs' ? row : row.relationships?.catalog?.data?.[0];
                    const catalogId = catalog?.type === 'songs' && typeof catalog.id === 'string' && number.test(catalog.id)
                        ? catalog.id : row.attributes?.playParams?.catalogId;
                    if ((libSong.test(expected) ? row.id : catalogId) !== expected) return false;
                    ++offset;
                }
                if (page.next == null) return offset === reorder.data.length;
                if (typeof page.next !== 'string' || page.next.length > 4096) return false;
                const next = new URL(page.next, location.origin + route);
                const cursors = next.searchParams.getAll('offset');
                if ((next.origin !== location.origin && next.origin !== 'https://api.music.apple.com') ||
                    next.pathname !== route || cursors.length !== 1 || cursors[0] !== String(offset)) return false;
            }
            return false; // next advertised more rows than the reviewed playlist
        }
        if (reorder) {
            const unchanged = await matchesOrder(false);
            if (!current()) return fail(401);
            if (clock() >= deadline) return fail(408);
            if (!unchanged) return fail(409);
        }
        // MusicKit v3 takes URL parameters separately from fetch options.
        // Never retry a mutation or follow an arbitrary response link.
        // The Apple Music page reads the HTTP method directly from options.
        // Keep the SDK's nested options too, without issuing a second write.
        const options = method !== 'GET'
            ? {method, fetchOptions} : {fetchOptions};
        // A storefront can reject the requested locale. Keep the original
        // syllable timing before falling back to line lyrics in the player.
        let result;
        if (lyrics && query) {
            try {
                result = await kit.api.music(route, params, options);
            } catch (error) {
                if ((statusOf(error) ?? statusOf(error?.data)) !== 400) throw error;
                result = {status:400};
            }
            if (!current()) return fail(401);
            if (statusOf(result) === 400) result = await kit.api.music(route, {}, options);
        } else {
            result = await kit.api.music(route, params, options);
        }
        if (!current()) return fail(401);
        const page = result?.data;
        const status = statusOf(result);
        if (status !== undefined && !(status >= 200 && status < 300) || page?.errors?.length) return failed(status);
        if (reorder) {
            // A timeout or mismatching readback is ambiguous. Never retry a
            // mutation, and never tell the user that a partial write succeeded.
            if (!(status >= 200 && status < 300) || !await matchesOrder(true)) return fail(502);
            return current() ? {ok:true, data:{}} : fail(401);
        }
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
            // Only the TTML document leaves the page. Pear reads up to 256 KiB
            // of UTF-8: a longer one loses its transliterations, then its
            // translations, before the lyrics themselves.
            const a = page.data[0]?.attributes;
            let ttml = query && typeof a?.ttmlLocalizations === 'string' && a.ttmlLocalizations.startsWith('<')
                ? a.ttmlLocalizations : a?.ttml ?? a?.ttmlLocalizations;
            const bytes = s => {
                let n = 0;
                for (const ch of s) {
                    const c = ch.codePointAt(0);
                    n += c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
                }
                return n;
            };
            if (page.data.length !== 1 || typeof ttml !== 'string' || !ttml.startsWith('<')) return fail(404);
            for (const extra of [/<transliterations\b[\s\S]*?<\/transliterations>/, /<translations\b[\s\S]*?<\/translations>/])
                if (ttml.length > 65536 && bytes(ttml) > 262144) ttml = ttml.replace(extra, '');
            if (ttml.length > 262144 || bytes(ttml) > 262144) return fail(404);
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
        if (method === 'POST' && route === playlists &&
            (!(status >= 200 && status < 300) || page.next != null || page.data.length !== 1 ||
             data.data[0]?.type !== 'library-playlists' || !/^p\.[\w-]{1,126}$/.test(data.data[0].id)))
            return fail(502);
        if (playlistTracks.test(route) && data.data.length !== page.data.length) data.incomplete = true;
        if ((membership || albumTracks) && data.data.length !== page.data.length) return fail(502);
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
