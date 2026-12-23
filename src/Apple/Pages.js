// SPDX-License-Identifier: GPL-3.0-only
// Evaluate in the dedicated Apple player. Reads what an album or artist page
// shows beyond the public catalog: playlists, appearances, similar artists,
// the artist's story, an album's notes, label and other versions. Only plain
// text, catalog ids and artwork links on Apple's image host leave the page.
(async (region, kind, id) => {
    const fail = status => ({ok:false, status});
    if (location.origin !== 'https://music.apple.com' || window !== window.top) return fail(403);
    if (typeof region !== 'string' || !/^[a-z]{2}$/.test(region) || typeof id !== 'string' ||
        !/^[1-9][0-9]{0,19}$/.test(id) || (kind !== 'artist' && kind !== 'album' && kind !== 'credit')) return fail(400);
    const number = /^[1-9][0-9]{0,19}$/;
    // Notes come as a little HTML. An inert parsed document gives its text.
    function plain(raw, limit) {
        if (typeof raw !== 'string' || !raw.trim() || raw.length > 65536) return '';
        const doc = new DOMParser().parseFromString(raw.replace(/<br\s*\/?>/gi, '\n'), 'text/html');
        return (doc.body?.textContent ?? '')
            .replace(/[\x00-\x09\x0b-\x1f\x7f-\x9f\u2028-\u202e\u2066-\u2069]/g, ' ')
            .replace(/[ \t]+/g, ' ').replace(/ ?\n ?/g, '\n').replace(/\n{3,}/g, '\n\n').trim().slice(0, limit);
    }
    function art(raw) {
        if (typeof raw !== 'string' || raw.length > 2048 || /[\\\x00-\x1f]/.test(raw)) return '';
        // Pear draws covers 320 px wide, as JPEG.
        const cut = raw.lastIndexOf('/');
        const sized = raw.slice(cut).includes('{w}') ? raw.slice(0, cut) + '/320x320bb.jpg' : raw;
        try {
            const u = new URL(sized);
            if (u.protocol !== 'https:' || u.username || u.password || u.port ||
                !/^([a-z0-9-]+\.)+mzstatic\.com$/.test(u.hostname)) return '';
            return u.origin + u.pathname;
        } catch { return ''; }
    }
    const year = date => typeof date === 'string' && /^[0-9]{4}-/.test(date) ? date.slice(0, 4) : '';
    const join = (...parts) => parts.filter(p => typeof p === 'string' && p).join(' · ');
    function cards(view, type, caption) {
        const out = [];
        for (const row of Array.isArray(view?.data) ? view.data : []) {
            if (out.length >= 30) break;
            const a = row?.attributes, rowId = typeof row?.id === 'string' ? row.id : '';
            const ok = type === 'playlists' ? /^pl\.[\w-]{1,92}$/.test(rowId) : number.test(rowId);
            const name = plain(a?.name, 200);
            if (row?.type !== type || !ok || !name) continue;
            out.push({id:rowId, name, caption:plain(caption(a ?? {}), 180), art:art(a?.artwork?.url)});
        }
        return out;
    }
    const statusOf = result => result?.response?.status ?? result?.status;
    try {
        const kit = globalThis.MusicKit?.getInstance?.();
        if (kit?.isAuthorized !== true || kit.storefrontId !== region) return fail(401);
        if (kind === 'credit') {
            const result = await kit.api.music('/v1/catalog/' + region + '/songs/' + id + '/artists',
                                               {extend:'inFavorites'});
            const rows = result?.data?.data;
            if (!Array.isArray(rows) || rows.length !== 1 || rows[0]?.type !== 'artists' ||
                !number.test(rows[0]?.id) || !kit.isAuthorized || kit.storefrontId !== region) return fail(404);
            const a = rows[0].attributes ?? {};
            return {ok:true, data:{song:id, artist:rows[0].id, name:plain(a.name, 190),
                portrait:art(a.artwork?.url), favorite:typeof a.inFavorites === 'boolean' ? a.inFavorites : null}};
        }
        const route = `/v1/catalog/${region}/${kind}s/${id}`;
        if (kind === 'artist') {
            const views = 'playlists,appears-on-albums,similar-artists';
            let result;
            try {
                result = await kit.api.music(route, {views, extend:'artistBio,bornOrFormed,origin,inFavorites'});
            } catch {
                result = await kit.api.music(route, {views});
            }
            const row = result?.data?.data?.[0];
            if (row?.type !== 'artists' || row.id !== id) return fail(502);
            const a = row.attributes ?? {}, v = row.views ?? {};
            return {ok:true, data:{
                favorite:typeof a.inFavorites === 'boolean' ? a.inFavorites : null,
                about:plain(a.artistBio, 2900) || plain(a.editorialNotes?.standard, 2900) ||
                    plain(a.editorialNotes?.short, 2900),
                portrait:art(a.artwork?.url),
                genre:plain(Array.isArray(a.genreNames) ? a.genreNames[0] : '', 60),
                origin:plain(a.origin, 120),
                born:plain(a.bornOrFormed, 60),
                playlists:cards(v.playlists, 'playlists', p => p.curatorName),
                appearsOn:cards(v['appears-on-albums'], 'albums', p => join(p.artistName, year(p.releaseDate))),
                similar:cards(v['similar-artists'], 'artists', p => Array.isArray(p.genreNames) ? p.genreNames[0] : ''),
            }};
        }
        const result = await kit.api.music(route, {views:'other-versions'});
        const row = result?.data?.data?.[0];
        if (row?.type !== 'albums' || row.id !== id) return fail(502);
        const a = row.attributes ?? {};
        // Only use credits delivered with this release. A missing relationship
        // must not turn into one network request per song.
        const tracks = row.relationships?.tracks?.data;
        function line(entries) {
            const unique = new Set();
            let length = 0;
            for (const name of entries) {
                if (!name || unique.has(name)) continue;
                if (length + name.length > 310) { unique.add('…'); break; }
                unique.add(name);
                length += name.length + 3;
            }
            return [...unique].join(' · ');
        }
        const songs = Array.isArray(tracks) ? tracks.slice(0, 200) : [];
        const crew = [];
        for (const item of [row, ...songs]) {
            const groups = item?.relationships?.credits?.data;
            if (!Array.isArray(groups)) continue;
            for (const group of groups.slice(0, 8)) {
                if (group?.type !== 'role-categories' || group.attributes?.kind !== 'production-and-engineering') continue;
                const people = group.relationships?.['credit-artists']?.data;
                if (!Array.isArray(people)) continue;
                for (const person of people.slice(0, 80)) {
                    if (person?.type !== 'credit-artists') continue;
                    const name = plain(person.attributes?.name, 96);
                    const roles = person.attributes?.roleNames;
                    const role = Array.isArray(roles) ? plain(roles[0], 48) : '';
                    if (name) crew.push(role ? name + ' (' + role + ')' : name);
                }
            }
        }
        return {ok:true, data:{
            composers:line(songs.map(song => plain(song?.attributes?.composerName, 180))),
            production:line(crew),
            notes:plain(a.editorialNotes?.standard, 2900) || plain(a.editorialNotes?.short, 2900),
            label:plain(a.recordLabel, 150),
            versions:cards(row.views?.['other-versions'], 'albums',
                p => join(year(p.releaseDate), p.isSingle ? 'Single' : '')),
        }};
    } catch (error) {
        const status = statusOf(error) ?? statusOf(error?.data);
        return fail(Number.isInteger(status) && status >= 400 && status < 600 ? status : 502);
    }
})
