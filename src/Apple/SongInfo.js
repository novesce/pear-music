// SPDX-License-Identifier: GPL-3.0-only
// Evaluate in the dedicated Apple player. Two catalog reads give a song's
// details, credits and Apple's audio analysis, then its album's track
// popularity. Only display text and small numbers leave the page: no
// artwork, links, account data or response headers.
(async (country, id) => {
    const fail = status => ({ok:false, status});
    if (location.origin !== 'https://music.apple.com' || window !== window.top) return fail(403);
    const number = /^[1-9][0-9]{0,19}$/;
    if (typeof country !== 'string' || !/^[a-z]{2}$/.test(country) ||
        typeof id !== 'string' || !number.test(id)) return fail(400);
    const statusOf = result => result?.response?.status ?? result?.status;
    const failed = status => fail(Number.isInteger(status) && status >= 400 && status < 600 ? status : 502);
    const record = v => !!v && typeof v === 'object' && !Array.isArray(v);
    // Visible text only: no controls, line separators or direction overrides.
    const plain = (s, max) => typeof s === 'string' && s.length <= 1024 && s.trim() &&
        !/[\x00-\x1f\x7f-\x9f\u2028-\u202e\u2066-\u2069]/.test(s) ? Array.from(s.trim()).slice(0, max).join('') : '';
    const share = v => Number.isFinite(v) && v >= 0 && v <= 1 ? Math.round(v * 1000) / 1000 : undefined;
    const count = (v, max) => Number.isInteger(v) && v > 0 && v <= max ? v : undefined;
    const kit = globalThis.MusicKit?.getInstance?.();
    const current = () => kit?.isAuthorized === true && kit === globalThis.MusicKit?.getInstance?.() &&
        kit.storefrontId === country;
    async function read(route, params) {
        const result = await kit.api.music(route, params, {fetchOptions:{method:'GET', cache:'no-store'}});
        if (!current()) throw {status:401};
        const page = result?.data, status = statusOf(result);
        if (status !== undefined && !(status >= 200 && status < 300) || page?.errors?.length) throw {status};
        if (!Array.isArray(page?.data) || page.data.length !== 1) throw {status:502};
        return page.data[0];
    }
    function credits(list) {
        const groups = [];
        for (const group of Array.isArray(list) ? list.slice(0, 8) : []) {
            const a = group?.attributes, people = group?.relationships?.['credit-artists']?.data;
            if (group?.type !== 'role-categories' || !record(a) || !Array.isArray(people)) continue;
            const kind = typeof a.kind === 'string' && /^[a-z][a-z-]{0,39}$/.test(a.kind) ? a.kind : '';
            const title = plain(a.title, 64);
            const rows = [];
            for (const person of people.slice(0, 80)) {
                const name = plain(person?.attributes?.name, 96);
                const roles = person?.attributes?.roleNames;
                if (person?.type !== 'credit-artists' || !name) continue;
                rows.push({name, roles: Array.isArray(roles) ? roles.slice(0, 8).map(r => plain(r, 48)).filter(Boolean) : []});
            }
            if (title && rows.length) groups.push({kind, title, people: rows});
        }
        return groups;
    }
    function analysis(a) {
        const out = {};
        if (!record(a)) return out;
        const bpm = a.bpm?.main;
        if (Number.isFinite(bpm) && bpm >= 20 && bpm <= 400) out.tempo = Math.round(bpm);
        const key = a.key?.main;
        if (typeof key?.tonic === 'string' && /^[A-G][#b]?$/.test(key.tonic) && ['major', 'minor'].includes(key.mode))
            out.key = {tonic: key.tonic, mode: key.mode};
        for (const name of ['energy', 'danceability', 'acousticness']) {
            const v = share(a[name]?.main);
            if (v !== undefined) out[name] = v;
        }
        return out;
    }
    try {
        if (!current()) return fail(401);
        const song = await read('/v1/catalog/' + country + '/songs/' + id, {include:'albums,artists,credits,audio-analysis'});
        const a = song?.attributes;
        if (song?.type !== 'songs' || song.id !== id || !record(a)) return fail(502);
        const out = {id, name: plain(a.name, 240)};
        if (!out.name) return fail(502);
        for (const [key, field, max] of [['artist', 'artistName', 192], ['album', 'albumName', 192], ['composer', 'composerName', 240]]) {
            const s = plain(a[field], max);
            if (s) out[key] = s;
        }
        const genres = Array.isArray(a.genreNames) ? [...new Set(a.genreNames.slice(0, 16).map(g => plain(g, 48)))]
            .filter(g => g && g !== 'Music').slice(0, 4) : [];
        if (genres.length) out.genres = genres;
        if (typeof a.releaseDate === 'string' && /^[0-9]{4}(-[0-9]{2}-[0-9]{2})?$/.test(a.releaseDate)) out.released = a.releaseDate;
        if (typeof a.isrc === 'string' && /^[A-Z]{2}[A-Z0-9]{3}[0-9]{7}$/.test(a.isrc)) out.isrc = a.isrc;
        const length = count(a.durationInMillis, 86400000), track = count(a.trackNumber, 999), disc = count(a.discNumber, 99);
        if (length) out.durationInMillis = length;
        if (track) out.track = track;
        if (disc) out.disc = disc;
        const traits = Array.isArray(a.audioTraits) ? a.audioTraits : [];
        out.audioTraits = ['atmos', 'spatial', 'hi-res-lossless', 'lossless'].filter(t => traits.includes(t));
        if (a.isAppleDigitalMaster === true) out.digitalMaster = true;
        const relation = name => song.relationships?.[name]?.data;
        const artist = relation('artists')?.[0], release = relation('albums')?.[0];
        const albumId = release?.type === 'albums' ? String(release.id) : '';
        if (artist?.type === 'artists' && number.test(String(artist.id))) {
            out.artistId = String(artist.id);
            const name = plain(artist.attributes?.name, 192);
            if (name) out.artistName = name;
        }
        const label = plain(release?.attributes?.recordLabel, 128);
        if (albumId && label) out.label = label;
        out.credits = credits(relation('credits'));
        Object.assign(out, analysis(relation('audio-analysis')?.[0]?.attributes));
        // Popularity is relative to the songs in one response, so a song read
        // alone always scores 1. Rank it among its album's tracks instead.
        if (number.test(albumId)) {
            try {
                const album = await read('/v1/catalog/' + country + '/albums/' + albumId,
                    {include:'tracks', 'meta[albums:tracks]':'popularity'});
                const label = plain(album?.attributes?.recordLabel, 128);
                if (album?.type === 'albums' && album.id === albumId && label) out.label = label;
                const page = album?.relationships?.tracks, tracks = page?.data;
                const total = album?.attributes?.trackCount;
                if (album?.type === 'albums' && album.id === albumId && !page?.next && Array.isArray(tracks) &&
                    tracks.length > 1 && tracks.length <= 500 && (total === undefined || total === tracks.length)) {
                    // Compare original scores. Rounding first can turn nearby tracks into a tie.
                    const scores = tracks.map(t => t?.meta?.popularity);
                    const mine = tracks.findIndex(t => t?.id === id && t.type === 'songs');
                    if (mine >= 0 && scores.every(v => Number.isFinite(v) && v >= 0 && v <= 1))
                        out.albumRank = {rank: 1 + scores.filter(v => v > scores[mine]).length, of: scores.length};
                }
            } catch (error) {
                if (!current() || statusOf(error) === 401) return fail(401);
            }
        }
        return {ok:true, data:out};
    } catch (error) { return failed(statusOf(error) ?? statusOf(error?.data)); }
})
