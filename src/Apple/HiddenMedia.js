// SPDX-License-Identifier: GPL-3.0-only
// Preload in Pear's audio-only tab before Apple starts animated artwork.
// Music videos and sign-in have their own interactive Firefox process.
() => {
    if (location.origin !== 'https://music.apple.com' || window !== window.top || window.opener) return;
    const video = HTMLVideoElement.prototype;
    const installed = Symbol.for('Pear.HiddenMedia');
    if (video[installed]) return;
    Object.defineProperty(video, installed, { value: true });

    function quietPage() {
        if (!document.head) return false;
        // Suppress the page's pixels before first paint. Keep element boxes
        // intact: Transport checks them to distinguish guests and previews.
        document.documentElement.style.setProperty('opacity', '0', 'important');

        // Pear draws its own covers and type. Do not restrict audio or APIs.
        const style = document.createElement('style');
        style.textContent = '*,*::before,*::after{animation:none!important;transition:none!important}';
        const policy = document.createElement('meta');
        policy.httpEquiv = 'Content-Security-Policy';
        policy.content = "img-src data: blob:; font-src data:";
        document.head.prepend(policy, style);
        return true;
    }
    if (!quietPage()) {
        const head = new MutationObserver(() => {
            if (quietPage()) head.disconnect();
        });
        head.observe(document, { childList: true, subtree: true });
    }

    // Keep HTMLMediaElement and HTMLAudioElement completely native, including
    // playback of protected songs, radio and detached audio elements.
    const media = HTMLMediaElement.prototype;
    const setStream = Object.getOwnPropertyDescriptor(media, 'srcObject')?.set;
    const safeMotionUrl = raw => {
        if (typeof raw !== 'string' || raw.length < 16 || raw.length > 1024 || /[\s"'\\<>]/.test(raw))
            return '';
        try {
            const u = new URL(raw.replaceAll('{w}', '600').replaceAll('{h}', '600'), location.origin);
            if (u.protocol !== 'https:' || u.username || u.password || u.port) return '';
            if (!/^([a-z0-9-]+\.)+(mzstatic|apple)\.com$/i.test(u.hostname)) return '';
            return u.href;
        } catch {
            return '';
        }
    };
    const motion = {
        enabled: false,
        url: '',
        poster: '',
        read() {
            if (!this.enabled) return { url: '', poster: '' };
            let url = this.url;
            let poster = this.poster;
            try {
                const ev = globalThis.MusicKit?.getInstance?.()?.nowPlayingItem?.attributes?.editorialVideo;
                if (ev && typeof ev === 'object') {
                    const slot = ev.motionDetailSquare || ev.motionSquareVideo1x1 ||
                        ev.motionDetailTall || ev.motionTallVideo3x4;
                    if (slot && typeof slot === 'object') {
                        const v = safeMotionUrl(slot.video);
                        const p = safeMotionUrl(slot.previewFrame?.url || slot.poster);
                        if (v) url = v;
                        if (p) poster = p;
                    }
                }
            } catch {}
            return { url, poster };
        }
    };
    if (!Object.hasOwn(globalThis, 'pearMotion')) {
        Object.defineProperty(globalThis, 'pearMotion', { value: motion, configurable: true });
    }
    const captureMotion = (url, poster) => {
        if (!motion.enabled) return;
        const u = safeMotionUrl(url);
        if (u) motion.url = u;
        const p = safeMotionUrl(poster);
        if (p) motion.poster = p;
    };
    function discard(v) {
        if (motion.enabled) {
            captureMotion(v.getAttribute?.('src') || v.currentSrc, v.getAttribute?.('poster'));
            for (const source of v.querySelectorAll('source[src]')) {
                if (source.parentNode === v) captureMotion(source.getAttribute?.('src'), '');
            }
        }
        if (!v.paused) v.pause();
        if (v.srcObject) setStream?.call(v, null);
        if (v.preload !== 'none') v.preload = 'none';
        v.removeAttribute('autoplay');
        v.removeAttribute('poster');
        let reset = v.hasAttribute('src') || !!v.currentSrc || v.readyState > 0;
        v.removeAttribute('src');
        for (const source of v.querySelectorAll('source[src]')) {
            if (source.parentNode !== v) continue;
            source.removeAttribute('src');
            reset = true;
        }
        // Release the decoder and buffered frames. Avoid firing another load
        // when our own attribute removals reach the observer.
        if (reset) media.load.call(v);
    }

    // A detached video can fetch and play before a DOM observer ever sees it.
    // Override only the video subtype. Suppressing play without a rejection
    // avoids autoplay error handlers retrying animated covers.
    for (const key of ['src', 'srcObject', 'autoplay', 'poster']) {
        const prop = Object.getOwnPropertyDescriptor(key === 'poster' ? video : media, key);
        if (prop?.configurable) Object.defineProperty(video, key, {
            ...prop,
            set(value) {
                if (key === 'src') captureMotion(value, '');
                else if (key === 'poster') captureMotion('', value);
            }
        });
    }
    const method = value => ({ configurable: true, writable: true, value });
    Object.defineProperties(video, {
        play: method(async function () { discard(this); }),
        load: method(function () { discard(this); }),
        setAttribute: method(function (name, value) {
            if (/^src$/i.test(name)) captureMotion(value, '');
            else if (/^poster$/i.test(name)) captureMotion('', value);
            if (!/^(src|autoplay|poster)$/i.test(name)) Element.prototype.setAttribute.call(this, name, value);
        })
    });

    // Parser markup and nested <source> nodes bypass the property setters.
    // Inspect just the changed subtrees, with no timer or idle rescans.
    const observer = new MutationObserver(records => {
        const pending = new Set();
        function collect(node) {
            if (node instanceof HTMLVideoElement) pending.add(node);
            else if (node.localName === 'source' && node.parentNode instanceof HTMLVideoElement)
                pending.add(node.parentNode);
        }
        for (const record of records) {
            if (record.type === 'attributes') {
                if (record.target.hasAttribute(record.attributeName)) collect(record.target);
                continue;
            }
            for (const node of record.addedNodes) {
                if (node.nodeType !== 1) continue;
                collect(node);
                if (node.childElementCount)
                    for (const child of node.querySelectorAll('video,source')) collect(child);
            }
        }
        for (const v of pending) discard(v);
    });
    function stop(event) {
        if (event.target instanceof HTMLVideoElement) discard(event.target);
    }
    function watch(root) {
        observer.observe(root, { subtree: true, childList: true, attributeFilter: ['src', 'autoplay', 'poster'] });
        root.addEventListener('loadstart', stop, true);
        root.addEventListener('play', stop, true);
        for (const v of root.querySelectorAll('video')) discard(v);
    }
    watch(document);
    // Media events do not cross shadow boundaries. Observe each new root
    // without changing its access mode or retaining a list of old roots.
    const attach = Element.prototype.attachShadow;
    Element.prototype.attachShadow = function (options) {
        const root = attach.call(this, options);
        watch(root);
        return root;
    };
}
