// SPDX-License-Identifier: GPL-3.0-only
// Song-scoped MusicKit operation for the signed-in Apple page. Return only
// the confirmed flag or a reason code. Never return an account or a token.
(async (id, desired, region, checkRating = false) => {
    const fail = (status, reason) => ({ok:false, status, reason});
    if (location.origin !== 'https://music.apple.com' || window !== window.top || window.opener ||
        typeof id !== 'string' || !/^[1-9][0-9]{0,19}$/.test(id) ||
        !(desired === null || typeof desired === 'boolean' || desired === -1 || desired === 0))
        return fail(400, 'input');
    const kit = globalThis.MusicKit?.getInstance?.();
    const pageRegion = kit?.storefrontId;
    const current = () => kit?.isAuthorized === true && kit === globalThis.MusicKit?.getInstance?.() &&
        kit.storefrontId === pageRegion;
    if (!current()) return fail(401, 'login');
    const status = r => r?.response?.status ?? r?.status ?? r?.data?.errors?.[0]?.status;
    const code = r => Number(status(r) ?? status(r?.data)) || 0;
    const valid = r => (!code(r) || (code(r) >= 200 && code(r) < 300)) && !r?.data?.errors?.length;
    // Apple's web player reads method/body/headers at the top level. The
    // standalone MusicKit SDK uses fetchOptions instead. Pass both shapes
    // in one call, so neither wrapper silently turns a write into a GET.
    const music = (path, params, options) => kit.api.music(path, params, {...options, fetchOptions:options});
    const read = async (route, params = {}) => {
        if (!current()) throw {status:401};
        const r = await music(route, params, {method:'GET', cache:'no-store'});
        if (!current()) throw {status:401};
        if (!valid(r)) throw r;
        return r?.data?.data;
    };
    // Never click an album, a playlist, or a button belonging to the previous
    // track. Use the scoped player control only for a definite state change.
    function toggle(before) {
        const item = kit.nowPlayingItem;
        const catalog = item?.attributes?.playParams?.catalogId ?? item?.id;
        if (String(catalog) !== id || !current()) return false;
        const buttons = document.querySelectorAll('amp-playback-controls button[data-testid*="favorite" i], amp-playback-controls button[aria-label*="favorit" i]');
        if (buttons.length !== 1) return false;
        const b = buttons[0];
        if (b.disabled || b.getAttribute('aria-disabled') === 'true') return false;
        const pressed = b.getAttribute('aria-pressed');
        if (pressed !== String(before) || kit.nowPlayingItem !== item) return false;
        b.click();
        return true;
    }
    const rating = '/v1/me/ratings/songs/' + id;
    // Region is the subscription storefront learned by pearKit, never a
    // public charts preference. Avoid acting on an alternate catalog match.
    const flag = async () => {
        const rows = await read('/v1/catalog/' + region + '/songs', {ids:id, extend:'inFavorites'});
        const row = rows?.find(r => r?.type === 'songs' && r.id === id);
        const value = row?.attributes?.inFavorites;
        if (typeof value !== 'boolean') throw {status:row ? 502 : 404};
        return value;
    };
    const confirmed = (on, ratingVal) => ratingVal === undefined ? ({ok:true, id, on}) : ({ok:true, id, on, rating:ratingVal});
    const readRating = async () => {
        const ratings = await read('/v1/me/ratings/songs', {ids:id});
        if (!Array.isArray(ratings) || !ratings.length) return 0;
        const val = ratings[0]?.attributes?.value;
        return val === 1 || val === -1 ? val : 0;
    };
    const started = Date.now();
    let sent = false;
    try {
        if (!/^[a-z]{2}$/.test(region)) region = (await read('/v1/me/storefront'))?.[0]?.id;
        if (!/^[a-z]{2}$/.test(region)) return fail(400, 'region');
        if (desired === -1 || desired === 0) {
            if (!current() || Date.now() - started > 8000) return fail(408, 'stale');
            sent = true;
            const options = {method:desired === -1 ? 'PUT' : 'DELETE', cache:'no-store'};
            if (desired === -1) {
                options.headers = {'Content-Type':'application/json'};
                options.body = JSON.stringify({type:'rating', attributes:{value:-1}});
            }
            const result = await music(rating, {}, options);
            if (!valid(result)) throw result;
            for (const ms of [0, 350, 900, 1800]) {
                if (ms) await new Promise(resolve => setTimeout(resolve, ms));
                if (await readRating() === desired) return confirmed(false, desired);
            }
            return fail(409, 'unconfirmed');
        }
        const before = await flag();
        if (desired === null && checkRating) {
            // The optional reversible test must skip songs that already have
            // a personal rating, including "Suggest Less" on a nonfavorite.
            const ratings = await read('/v1/me/ratings/songs', {ids:id});
            return {...confirmed(before), neutral:Array.isArray(ratings) && !ratings.length};
        }
        if (desired === null || before === desired) return confirmed(before);
        if (!current() || Date.now() - started > 8000) return fail(408, 'stale');
        sent = true;
        if (!toggle(before)) {
            // Kapple's ID-bound fallback. Some MusicKit builds omit the HTTP
            // status on empty responses. Only a subsequent read proves success.
            const options = {method:desired ? 'PUT' : 'DELETE', cache:'no-store'};
            if (desired) {
                options.headers = {'Content-Type':'application/json'};
                options.body = JSON.stringify({type:'rating', attributes:{value:1}});
            }
            let result;
            try {
                result = await music(rating, {}, options);
                if (!valid(result)) throw result;
            } catch (error) {
                // Fall back only for an explicit, unsupported rating route.
                // Never replay a timeout or an ambiguous mutation.
                if (!desired || ![404,405,501].includes(code(error)) || !current()) throw error;
                result = await music('/v1/me/favorites', {'ids[songs]':id},
                    {method:'POST', cache:'no-store'});
                if (!valid(result)) throw result;
            }
        }
        for (const ms of [0, 350, 900, 1800]) {
            if (ms) await new Promise(resolve => setTimeout(resolve, ms));
            if (await flag() === desired) return confirmed(desired);
        }
        return fail(409, 'unconfirmed');
    } catch (error) {
        return fail(code(error) || 502, sent ? (code(error) ? 'unconfirmed' : 'uncertain') : 'lookup');
    }
})
