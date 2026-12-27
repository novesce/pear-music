// SPDX-License-Identifier: GPL-3.0-only
// Keep queue operations and live metadata on the same MusicKit instance.
(() => {
    if (location.origin !== 'https://music.apple.com' || (typeof window !== 'undefined' && window.top !== window)) return false;
    if (globalThis.pearKit) return true;
    let pending = null, last = 0, selectionOwner = null, busy = false, phase = 'idle';
    const instance = () => {
        try { return globalThis.MusicKit?.getInstance?.(); }
        catch { return null; }
    };
    // The selected chart can be in a different country from the subscriber.
    // Apple Music can be authorized there but still offer only previews.
    // One lookup per authorized session. Queue requests share the warm-up.
    let storefront = '', store = null;
    async function lookupStore(session) {
        // Release any waiting selection on logout or instance replacement.
        // The old network request may still finish, but cannot set our store.
        const changed = new Promise(resolve => { session.release = resolve; });
        const reply = await Promise.race([session.m.api.music('/v1/me/storefront'), changed]);
        const country = reply?.data?.data?.[0]?.id;
        if (session !== store || session.m !== instance() || !session.m.isAuthorized ||
            reply?.data?.errors?.length || typeof country !== 'string' || !/^[a-z]{2}$/.test(country))
            throw new Error();
        storefront = country;
    }
    function prepareStore(session) {
        return session.lookup ??= lookupStore(session).finally(() => {
            session.lookup = session.release = null;
        });
    }
    // A live stream can restart its media element after pause(). End that
    // stream instead. The desktop keeps the station ID for the next Play.
    let live = false;
    function interrupt(m) {
        return live && typeof m.stop === 'function' ? m.stop() : m.pause();
    }
    // While the current track is audible let MusicKit prepare the requested
    // successor. Never skip blindly, or append a guessed song for autoplay.
    async function switchSong(m, id, serial) {
        if (!id || live || !m.isAuthorized || m.previewOnly || !m.isPlaying ||
            typeof m.skipToNextItem !== 'function') return false;
        const current = m.nowPlayingItem;
        const from = catalog(current);
        if (!from || from === id || current.isPreview ||
            (current.type && !['song', 'songs'].includes(current.type))) return false;
        const queue = m.queue;
        const pos = queue?.position;
        if (!Number.isInteger(pos) || pos < 0 || pos >= 99 ||
            catalog(queue.items?.[pos]) !== from) return false;
        if (queue.items.length === pos + 1 && typeof m.playNext === 'function') {
            await m.playNext({song: id});
        }
        if (serial !== last || m !== instance() || !m.isAuthorized || m.previewOnly) return false;
        // A short song may have advanced naturally during playNext().
        if (catalog(m.nowPlayingItem) !== id) {
            const next = m.queue?.items?.[pos + 1];
            if (!m.isPlaying || m.queue?.position !== pos || catalog(m.nowPlayingItem) !== from ||
                catalog(next) !== id || next.isPreview ||
                (next.type && !['song', 'songs'].includes(next.type))) return false;
            await m.skipToNextItem();
        }
        const selected = m.nowPlayingItem;
        if (serial !== last || m !== instance() || !m.isAuthorized || m.previewOnly ||
            catalog(selected) !== id || selected.isPreview ||
            (selected.type && !['song', 'songs'].includes(selected.type))) return false;
        if (!m.isPlaying) await m.play();
        return true;
    }
    // Serialize queue changes. A newer selection supersedes any outstanding
    // request before it can start playing the wrong song.
    async function pump() {
        if (busy) return;
        busy = true;
        try {
            while (pending) {
                const {serial, queue, previews} = pending;
                pending = null;
                const m = instance();
                const current = () => m === instance() && (previews || m.isAuthorized);
                try {
                    if (!m || (!previews && !m.isAuthorized)) {
                        phase = 'guest';
                        continue;
                    }
                    if (m.isAuthorized) {
                        phase = 'checking';
                        const session = store;
                        if (session?.m !== m) throw new Error();
                        if (!storefront) await prepareStore(session);
                        if (serial !== last) continue;
                        if (store !== session || m !== instance() || !m.isAuthorized) throw new Error();
                        if (storefront !== m.storefrontId) {
                            phase = 'storefront';
                            continue;
                        }
                        phase = 'loading';
                    }
                    if (serial !== last) continue;
                    if (queue.song && m.isAuthorized) {
                        let switched = false;
                        try { switched = await switchSong(m, queue.song, serial); }
                        catch { /* Replace the queue on unsupported players. */ }
                        if (serial !== last || !current()) {
                            if (m.isPlaying) await interrupt(m);
                            if (serial === last) phase = 'guest';
                            continue;
                        }
                        if (switched) {
                            phase = 'started';
                            continue;
                        }
                    }
                    if (m.isPlaying) await interrupt(m);
                    if (serial !== last) continue;
                    // An authorized old player can outlive its replacement.
                    if (!current()) {
                        phase = 'guest';
                        continue;
                    }
                    live = !!queue.station;
                    if (live) watchRadio(m, queue.station, serial);
                    await m.setQueue(queue);
                    if (serial !== last) continue;
                    if (!current()) {
                        phase = 'guest';
                        continue;
                    }
                    // Set the requested level before the first video frame.
                    if (queue.musicVideos && videoLevel !== null) m.volume = videoLevel;
                    await m.play();
                    if (serial === last && current()) {
                        phase = 'started';
                    } else {
                        await interrupt(m);
                        if (serial === last) phase = 'guest';
                    }
                } catch {
                    if (serial === last)
                        phase = !m?.isAuthorized && !previews ? 'guest' :
                            phase === 'checking' ? 'storeError' : 'failed';
                }
            }
        } finally { busy = false; }
    }
    // The player has its own video container inside a shadow root. Videos
    // elsewhere on the page can be animated artwork, even during playback.
    const catalog = item => {
        const id = String(item?.attributes?.playParams?.catalogId ?? item?.id ?? '');
        return /^[1-9][0-9]{0,19}$/.test(id) ? id : '';
    };
    let selectedVideo = '', videoLevel = null, watched = null, ended = false, blocked = false;
    let rejectedRate = null;
    const currentVideo = m => {
        const item = m?.nowPlayingItem;
        if (!selectedVideo || item?.type !== 'musicVideo' || catalog(item) !== selectedVideo) return null;
        return m.videoContainerElement?.querySelector?.('video');
    };
    // MusicKit may detach the player before the next desktop poll.
    const finish = () => { ended = true; };
    function watch(video) {
        watched?.removeEventListener('ended', finish);
        watched = video;
        rejectedRate = null;
        ended = blocked = false;
        video?.addEventListener('ended', finish);
    }
    function videoSpeed(video, rate) {
        if (rate === null) return true;
        if (!Number.isFinite(rate) || rate < .5 || rate > 2) return false;
        try {
            if (video.playbackRate === rate) return true;
            if (rejectedRate === rate || !('playbackRate' in video)) return false;
            if ('preservesPitch' in video) video.preservesPitch = true;
            video.playbackRate = rate;
            rejectedRate = video.playbackRate === rate ? null : rate;
        } catch { rejectedRate = rate; }
        return rejectedRate === null;
    }
    const seconds = n => Number.isFinite(n) && n >= 0 ? n : 0;
    const duration = (m, video) => seconds(m.currentPlaybackDuration) || seconds(video.duration);
    const text = s => typeof s === 'string' ? s.trim().slice(0, 512) : '';
    const artwork = (url, height = '180') => /^https:\/\/([a-z0-9-]+[.])+mzstatic[.]com\//.test(text(url))
        ? text(url).split(/[?#]/, 1)[0].replaceAll('{w}', '320').replaceAll('{h}', height) : '';

    // The queue item identifies the station. The broadcast supplies song
    // information in timed events, including different IDs for some regions.
    let radio = null;
    function unwatchRadio() {
        const previous = radio;
        radio = null;
        try { previous?.m.removeEventListener?.('timedMetadataDidChange', previous.receive); }
        catch { /* Superseded listeners already fail the session check. */ }
    }
    function watchRadio(m, id, serial) {
        const active = () => radio === session && last === serial && m === instance() &&
            m.isAuthorized && storefront === m.storefrontId;
        const current = () => active() && m.nowPlayingItem?.id === id;
        const session = radio = {m, id, active, current, receive, song: null};
        function receive(event) {
            if (!current()) return;
            session.song = null;
            const title = text(event?.title), artist = text(event?.performer);
            if (!title || !artist) return;
            const link = Array.isArray(event.links) && event.links.find(l =>
                l?.description === 'artworkURL_390x' || l?.description === 'artworkURL_640x');
            const song = session.song = {title, artist, album: text(event.album), artwork: artwork(link?.url, '320')};
            const ids = [...new Set(Object.values(event.storefrontAdamIds ?? {})
                .filter(v => typeof v === 'string' && /^[1-9][0-9]{0,19}$/.test(v)))];
            if (!ids.length || ids.length > 50) return;
            identifyRadioSong(m, ids, song).then(match => {
                // A delayed lookup must never put the previous song's heart
                // on the new title or follow the listener to another station.
                if (match && current() && session.song === song) session.song = match;
            }).catch(() => {}); // Keep the broadcast text if the catalog is unavailable.
        }
        try { m.addEventListener?.('timedMetadataDidChange', receive); }
        catch { /* Seeded stations use the queue item without timed metadata. */ }
    }
    // Seeded stations expose ordinary songs. A numeric song ID alone could
    // still belong to the previous queue while a station is tuning in.
    function stationItem() {
        if (phase !== 'started' || !radio?.active()) return null;
        const m = radio.m, item = m.nowPlayingItem;
        const container = item?.container ?? m.queue?.container;
        if (container?.type !== 'stations' || container.id !== radio.id || m.previewOnly ||
            !['song', 'songs'].includes(item?.type) || item.isPreview || !catalog(item)) return null;
        return item;
    }
    async function identifyRadioSong(m, ids, song) {
        const reply = await m.api.music('/v1/catalog/' + storefront + '/songs', {ids: ids.join(',')});
        if (reply?.data?.errors?.length || !Array.isArray(reply?.data?.data)) return;
        const candidates = reply.data.data.filter(row => row?.type === 'songs' && ids.includes(row.id));
        // When two editions are both available, prefer the broadcast cover,
        // then the album name. Never pick the first search result by title.
        const cover = url => url.slice(0, url.lastIndexOf('/'));
        const covers = song.artwork ? candidates.filter(row =>
            cover(artwork(row.attributes?.artwork?.url, '320')) === cover(song.artwork)) : [];
        let matches = covers.length ? covers : candidates;
        if (matches.length > 1 && song.album)
            matches = matches.filter(row => text(row.attributes?.albumName) === song.album);
        if (matches.length !== 1) return;
        const {id, attributes: a} = matches[0];
        return {...song, id, url: location.origin + '/song/' + id,
            album: song.album || text(a?.albumName), artwork: song.artwork || artwork(a?.artwork?.url, '320'),
            duration: seconds(a?.durationInMillis) / 1000};
    }
    const pixels = n => Number.isSafeInteger(n) && n > 0 && n <= 65535 ? n : 0;
    function videoStatus(m, video) {
        const a = m.nowPlayingItem.attributes;
        return {
            playing: !video.paused && !video.ended && video.readyState > 0,
            ended, blocked,
            duration: duration(m, video),
            // The element's clock is exact; MusicKit's may be whole seconds.
            position: Number.isFinite(video.currentTime) && video.currentTime > 0 &&
                (!Number.isFinite(m.currentPlaybackTime) || Math.abs(video.currentTime - m.currentPlaybackTime) < 1.5)
                ? seconds(video.currentTime) : Number.isFinite(m.currentPlaybackTime) ? seconds(m.currentPlaybackTime) : seconds(video.currentTime),
            sampled: performance.timeOrigin + performance.now(),
            title: text(a?.name), artist: text(a?.artistName), album: text(a?.albumName), artwork: artwork(a?.artwork?.url),
            protectedAudio: !!video.mediaKeys,
            preview: !video.mediaKeys && (!m.isAuthorized || m.previewOnly === true || m.nowPlayingItem.isPreview === true),
            videoWidth: pixels(video.videoWidth), videoHeight: pixels(video.videoHeight)
        };
    }
    globalThis.pearKit = {
        read(serial, id, previews, stationId = '', videoId = '', volume = null, rate = null) {
            const m = instance();
            const ready = typeof m?.isAuthorized === 'boolean' && typeof m.setQueue === 'function';
            const owner = ready && m.isAuthorized ? m : null;
            const changed = owner !== (store?.m ?? null);
            if (changed) {
                store?.release?.();
                storefront = '';
                store = owner ? {m: owner} : null;
                unwatchRadio();
            }
            if (!ready) return null;
            // Retry the active selection when the authorized player changes.
            if ((id || stationId || videoId !== '') &&
                (serial !== last || (owner && owner !== selectionOwner))) {
                const numeric = value => typeof value === 'string' && /^[1-9][0-9]{0,19}$/.test(value);
                const song = stationId === '' && videoId === '' && numeric(id);
                const station = id === '' && videoId === '' && typeof stationId === 'string' && /^ra\.([1-9][0-9]{0,19}|[qu]-[A-Za-z0-9_-]{4,88})$/.test(stationId);
                const movie = id === '' && stationId === '' && numeric(videoId);
                last = serial;
                selectionOwner = owner;
                unwatchRadio();
                watch(null);
                selectedVideo = movie ? videoId : '';
                videoLevel = movie && Number.isFinite(volume) ? Math.max(0, Math.min(volume, 1)) : null;
                if (song || station || movie) {
                    phase = 'loading';
                    const queue = movie ? {musicVideos: [videoId]} : station ? {station: stationId} : {song: id};
                    pending = {serial, queue, previews: song && previews === true};
                    pump();
                } else {
                    pending = null;
                    phase = 'failed';
                }
            } else if (changed && store) {
                // Warm once on authorization. A failed lookup is retried only
                // on a selection, never by the desktop's idle polling timer.
                prepareStore(store).catch(() => {});
            }
            // MediaSession titles may be translated after a storefront change.
            // Use only a numeric catalog ID to match the original selection.
            const catalogId = catalog(m.nowPlayingItem);
            const status = {authorized: m.isAuthorized, phase, serial: last, storefront, catalogId};
            // MusicKit streams AAC at 256 kbps, or 64 kbps on a slow connection.
            if (m.bitrate === 64 || m.bitrate === 256) status.bitrate = m.bitrate;
            // Spatial.js swapped in Apple's headphone mix of a Dolby Atmos master.
            if (catalogId && globalThis.pearSpatial?.songs?.has(String(catalogId))) status.spatial = true;
            // Loudness.js copied the loudness Apple's stream states for this song.
            const loudness = catalogId && !selectedVideo && globalThis.pearLoudness?.get(catalogId);
            if (loudness) status.loudness = loudness;
            if (serial === last && phase === 'started' && radio) {
                const track = stationItem();
                if (track) {
                    const a = track.attributes;
                    status.seeded = true;
                    status.radioSong = {id: catalog(track), title: text(a?.name ?? track.title),
                        artist: text(a?.artistName ?? track.artistName), album: text(a?.albumName),
                        artwork: artwork(a?.artwork?.url, '320')};
                } else if (radio.song && radio.current()) status.radioSong = radio.song;
            }
            // Gecko can report Infinity on the media element for an on-demand
            // encrypted stream. Use the current player timeline, never the
            // advertised catalog length, which could conceal a preview.
            if (m.isAuthorized && !selectedVideo && !m.previewOnly && !m.nowPlayingItem?.isPreview &&
                seconds(m.currentPlaybackDuration)) status.songDuration = m.currentPlaybackDuration;
            const video = currentVideo(m);
            if (video && phase === 'started') {
                const level = Number.isFinite(volume) ? Math.max(0, Math.min(volume, 1)) : null;
                if (level !== null && (video !== watched || level !== videoLevel)) {
                    videoLevel = level;
                    video.volume = level;
                }
                if (video !== watched) watch(video);
                status.video = videoStatus(m, video);
                if (!videoSpeed(video, rate)) status.video.speedUnsupported = true;
            } else if (ended) status.video = {playing: false, ended: true};
            ended = blocked = false;
            return status;
        },
        async controlStation(serial, action) {
            if (serial !== last || !stationItem()) return false;
            const session = radio, m = session.m;
            try {
                if (action === 'next') await m.skipToNextItem();
                else if (action === 'previous') await m.skipToPreviousItem();
                else if (action === 'pause' || (action === 'toggle' && m.isPlaying)) await m.pause();
                else if (action === 'toggle') await m.play();
                else return false;
                return session.active();
            } catch { return false; }
        },
        async stopStation() {
            unwatchRadio();
            const m = instance();
            if (!live || !m) return false;
            try {
                await interrupt(m);
                return true;
            } catch { return false; }
        },
        videoControl(action, value) {
            const m = instance();
            const video = currentVideo(m);
            if (!video) return false;
            try {
                if (action === 'volume' && Number.isFinite(value)) {
                    video.volume = Math.max(0, Math.min(value, 1));
                } else if (action === 'seek' && Number.isFinite(value)) {
                    const length = duration(m, video);
                    if (!length) return false;
                    video.currentTime = Math.max(0, Math.min(value, length));
                } else if (action === 'pause' || (action === 'toggle' && !video.paused)) {
                    video.pause();
                } else if (action === 'toggle') {
                    video.play().catch(() => { if (video === watched) blocked = true; });
                } else return false;
                return true;
            } catch { return false; }
        },
        cancel() {
            pending = null;
            unwatchRadio();
            watch(null);
            last = -1;
            phase = 'idle';
        }
    };
    return true;
})()
