// SPDX-License-Identifier: GPL-3.0-only
// Isolated world. Use the public player controls and media events on the music page.
(() => {
    if (location.origin !== 'https://music.apple.com' || (typeof window !== 'undefined' && window.top !== window)) return false;
    if (globalThis.pear) return true;
    const one = selector => document.querySelector(selector);
    let recentAudio;
    const audio = () => {
        if (recentAudio && !recentAudio.paused) return recentAudio;
        const elements = Array.from(document.querySelectorAll('audio'));
        return elements.find(a => !a.paused && !a.ended) ||
            (recentAudio?.isConnected ? recentAudio : null) ||
            elements.find(a => a.readyState > 0) || elements[0];
    };
    const click = b => {
        if (!b || b.disabled) return false;
        b.click();
        return true;
    };
    // The first read must apply Pear's level even if the page has its own saved volume.
    let ended = false, blocked = false, level = null;
    let opening = false;
    const visible = selector => Array.from(document.querySelectorAll(selector))
        .find(el => el.getClientRects().length && getComputedStyle(el).visibility !== 'hidden');
    function account(requested) {
        if (visible('iframe[src*="/includes/commerce/navigator"]')) {
            opening = false;
            return 'dialog';
        }
        const sign = visible('button[data-testid="sign-in-button"]');
        if (sign) {
            if (!requested) opening = false;
            if (requested && !opening && !sign.disabled) {
                opening = true;
                sign.click();
                return 'opening';
            }
            return 'guest';
        }
        // A missing button during navigation is not evidence of a login.
        return visible('[data-testid="account-menu-button"], [data-testid="account-button"], [data-testid="user-profile-button"], a[href*="/library/songs"], a[href*="/library/albums"]')
            ? 'account' : 'unknown';
    }
    function setVolume(value) {
        level = Math.max(0, Math.min(1, value));
        if (audio()) audio().volume = level;
    }
    let speed = null, speedTarget = null, rejected = false;
    function applySpeed(a, rate) {
        // A null rate releases the previous song before radio starts. Do
        // not change the speed of live audio or media on the sign-in page.
        if (rate === null) {
            if (speedTarget && speed !== 1) {
                try { speedTarget.playbackRate = 1; } catch {}
            }
            speed = speedTarget = null;
            return true;
        }
        if (!Number.isFinite(rate) || rate < .5 || rate > 2) return false;
        if (speedTarget !== a || speed !== rate) rejected = false;
        speed = rate;
        speedTarget = a;
        if (!a) return true;
        try {
            if (a.playbackRate === rate) return true;
            if (rejected || !('playbackRate' in a)) return false;
            if ('preservesPitch' in a) a.preservesPitch = true;
            a.playbackRate = rate;
            rejected = a.playbackRate !== rate;
        } catch { rejected = true; }
        return !rejected;
    }
    document.addEventListener('play', event => {
        if (event.target instanceof HTMLAudioElement) {
            ended = blocked = false;
            recentAudio = event.target;
            if (level !== null) recentAudio.volume = level;
            if (speed !== null) applySpeed(recentAudio, speed);
        }
    }, true);
    document.addEventListener('ended', event => {
        if (event.target === recentAudio) ended = true;
    }, true);
    globalThis.pear = {
        control(action, value, songDuration = 0) {
            const a = audio();
            if (action === 'volume') { setVolume(value); return true; }
            if (action === 'next' || action === 'previous')
                return click(one('.playback-controls .' + action + ' button.skip__button'));
            if (!a) return false;
            if (action === 'seek') {
                const length = Number.isFinite(a.duration) ? a.duration : a.mediaKeys ? songDuration : 0;
                if (!Number.isFinite(length) || length <= 0 || !Number.isFinite(value)) return false;
                a.currentTime = Math.max(0, Math.min(value, length));
            } else if (action === 'pause' || !a.paused) {
                a.pause();
            } else {
                a.play().catch(() => { blocked = true; });
            }
            return true;
        },
        read(volume, signIn, rate = null) {
            const status = account(signIn);
            if (volume !== level) setVolume(volume);
            const a = audio();
            const playing = !!a && !a.paused && !a.ended && a.readyState > 0;
            const meta = playing && navigator.mediaSession?.metadata;
            const info = {
                playing, ended, blocked, status,
                protectedAudio: !!a?.mediaKeys,
                position: a?.currentTime || 0,
                // When the position was read, so the player can allow for the trip.
                sampled: performance.timeOrigin + performance.now(),
                duration: Number.isFinite(a?.duration) ? a.duration : 0,
                preview: !!a && (!!visible('[data-testid="preview-badge"]') ||
                    (status === 'guest' && !a.mediaKeys))
            };
            if (!applySpeed(a, rate)) info.speedUnsupported = true;
            if (meta) {
                info.title = meta.title;
                info.artist = meta.artist;
                info.album = meta.album;
                info.artwork = meta.artwork.at(-1)?.src || '';
            }
            ended = blocked = false;
            return info;
        }
    };
    return true;
})()
