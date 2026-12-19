// SPDX-License-Identifier: GPL-3.0-only
// Runs in a single plugin's isolated frame. The native host checks every
// request, including direct postMessage calls made by untrusted plugins.
(async () => {
    'use strict';
    const input = window.pear;
    // Vue builds sometimes leave this build-time flag in the released JS.
    // Expose no operating-system process handle or environment.
    Object.defineProperty(window, 'process', {
        value: Object.freeze({env:Object.freeze({NODE_ENV:'production'})})
    });
    const send = message => parent.postMessage(message, '*');
    const action = (action, value) => send({type: 'action', action, value});
    const notice = text => send({type: 'toast', text: String(text).slice(0, 240)});
    const show = () => send({type: 'show'});
    const unavailable = () => { throw new Error('Unavailable in Pear'); };
    const bounded = (value, max) => Number.isFinite(value) && value >= 0 && value <= max;
    let state = input.state || {}, plugin, commands = [], initialized = false;
    const papi = new EventTarget(), music = new EventTarget(), media = new EventTarget();
    const emit = (target, name, detail = {}) => target.dispatchEvent(new CustomEvent(name, {detail}));
    const events = new EventTarget();
    const messages = {
        addEventListener: events.addEventListener.bind(events),
        removeEventListener: events.removeEventListener.bind(events),
        dispatchEvent: (key, value) => emit(events, key, value)
    };

    // Only plain text writes are bridged. Even a successful request still
    // needs the user's approval in Pear. There is no clipboard read API.
    class PlainItem {
        constructor(data) { this.data = data; }
        async getType(type) { return await this.data[type]; }
        get types() { return Object.keys(this.data); }
    }
    async function writeText(value) {
        if (typeof value !== 'string' || !value || value.length > 4096) return unavailable();
        action('copy', value);
    }
    async function write(items) {
        const item = items?.[0];
        if (items?.length !== 1 || !item.types.includes('text/plain')) return unavailable();
        const blob = await item.getType('text/plain');
        if (typeof blob === 'string') return writeText(blob);
        if (!(blob instanceof Blob) || blob.size > 16384) return unavailable();
        return writeText(await blob.text());
    }
    Object.defineProperty(window, 'ClipboardItem', {value: PlainItem});
    Object.defineProperty(navigator, 'clipboard', {value: {write, writeText}});

    function nowPlaying(s) {
        if (!s.title) return null;
        const id = String(s.id || '');
        const market = /^[a-z]{2}$/.test(s.market) ? s.market : 'us';
        const path = /^[1-9]\d{0,19}$/.test(s.albumId) ? 'album/' + s.albumId + '?i=' : 'song/';
        const attributes = {
            name: s.title, artistName: s.artist, albumName: s.album,
            durationInMillis: Math.round((s.duration || 0) * 1000),
            artwork: s.artwork ? {url: s.artwork} : undefined,
            url: /^\d+$/.test(id) ? 'https://music.apple.com/' + market + '/' + path + id : '',
            contentRating: s.explicit ? 'explicit' : 'clean',
            playParams: {kind: 'song', id}
        };
        return {id, type: 'songs', ...attributes, attributes};
    }
    let current = nowPlaying(state);
    // Only the explicit, opted-in catalog queue arrives from Pear. Keep
    // selection keys separate from the public MusicKit item objects.
    let upcoming = state.queue;
    const choices = new WeakMap();
    function queueItems() {
        return (upcoming || []).map(song => {
            const item = nowPlaying(song);
            choices.set(item, song.key);
            return item;
        });
    }
    let queued = queueItems();
    const queue = {
        get items() { return current ? [current, ...queued] : [...queued]; },
        get position() { return current ? 0 : -1; },
        get nextPlayableItem() { return queued[0] || null; },
        get length() { return queued.length + (current ? 1 : 0); }
    };
    function selectQueued(item) {
        if (!choices.has(item)) return unavailable();
        action('queued', choices.get(item));
    }
    const playId = id => {
        if (!/^[1-9]\d{0,19}$/.test(String(id))) return unavailable();
        action('song', String(id));
    };
    function playUrl(href) {
        const url = new URL(href);
        if (url.origin !== 'https://music.apple.com') return unavailable();
        const song = url.pathname.match(/^\/(?:[a-z]{2}\/)?songs?\/(?:[^/]+\/)?(\d+)\/?$/i);
        const album = /^\/(?:[a-z]{2}\/)?albums?\//i.test(url.pathname);
        playId(song ? song[1] : album && url.searchParams.get('i'));
    }
    const repeatModes = ['none', 'one', 'all'];
    const store = {
        get nowPlayingItem() { return current; },
        get isPlaying() { return !!state.playing; },
        get repeatMode() { return state.repeat || 'none'; },
        get shuffleMode() { return state.shuffle ? 1 : 0; },
        play: () => action('play'), pause: () => action('pause'), stop: () => action('stop'),
        playpause: () => action('toggle'), skipToNext: () => action('next'),
        skipToPrevious: () => action('previous'),
        setShuffleMode: enabled => action('shuffle', !!enabled),
        setRepeatMode: mode => { if (repeatModes.includes(mode)) action('repeat', mode); },
        seekToTime: time => { if (bounded(time, state.duration)) action('seek', time); },
        setVolume: level => { if (bounded(level, 1)) action('volume', level); },
        setPlaybackRate: speed => { if (speed >= 0.5 && speed <= 2) action('speed', Number(speed)); },
        playItemByHref: playUrl, ensurePlayer: async () => {}, audioElement: media,
        queue, player: {playItemByID: playId, queue, get nowPlayingItem() { return current; }},
        get currentPlaybackTime() { return state.position; },
        get currentPlaybackDuration() { return state.duration; },
        get volume() { return state.volume; }, set volume(v) { this.setVolume(v); }
    };
    const appleMusic = {
        get nowPlayingItem() { return current; },
        get shuffleMode() { return store.shuffleMode; },
        get repeatMode() { return repeatModes.indexOf(store.repeatMode); },
        play: store.play, pause: store.pause, stop: store.stop, playPause: store.playpause,
        next: store.skipToNext, previous: store.skipToPrevious,
        setShuffleState: (value = !state.shuffle) => store.setShuffleMode(typeof value === 'number' ? value > 0 : value),
        setRepeatState(mode = (appleMusic.repeatMode + 1) % 3) {
            store.setRepeatMode(typeof mode === 'number' ? repeatModes[mode] : mode);
        },
        playItemById: ({type, id}) => /^songs?$/.test(type) ? playId(id) : unavailable(),
        playItemByHref: ({href}) => playUrl(href)
    };
    const descriptors = {
        volume: {get: () => state.volume, set: store.setVolume},
        playbackRate: {get: () => state.speed, set: store.setPlaybackRate},
        currentTime: {get: () => state.position, set: store.seekToTime},
        duration: {get: () => state.duration}, paused: {get: () => !state.playing}
    };
    Object.assign(media, {play: store.play, pause: store.pause});
    Object.defineProperties(media, descriptors);
    Object.defineProperties(music, {
        ...descriptors, nowPlayingItem: {get: () => current}, isPlaying: {get: () => !!state.playing},
        currentPlaybackTime: descriptors.currentTime, currentPlaybackDuration: descriptors.duration,
        playbackState: {get: () => state.playing ? 2 : 3},
        shuffleMode: {get: () => store.shuffleMode, set: store.setShuffleMode},
        repeatMode: {get: () => appleMusic.repeatMode, set: appleMusic.setRepeatState}
    });
    Object.assign(music, {play: store.play, pause: store.pause, stop: store.stop, seekToTime: store.seekToTime,
        queue, changeToMediaAtIndex(index) {
            if (!Number.isInteger(index)) return unavailable();
            if (index === 0 && current) return store.seekToTime(0);
            return selectQueued(queue.items[index]);
        },
        skipToNextItem: store.skipToNext, skipToPreviousItem: store.skipToPrevious});
    const eventNames = ['nowPlayingItemDidChange', 'playbackStateDidChange', 'playbackTimeDidChange',
        'playbackDurationDidChange', 'playbackVolumeDidChange', 'playbackRateDidChange',
        'queueItemsDidChange', 'shuffleModeDidChange', 'repeatModeDidChange'];
    window.MusicKit = {
        getInstance: () => music,
        Events: Object.fromEntries(eventNames.map(name => [name, name])),
        PlaybackStates: {none: 0, loading: 1, playing: 2, paused: 3, stopped: 4, ended: 5}
    };

    const create = (tag, text) => {
        const node = document.createElement(tag);
        if (text != null) node.textContent = text;
        return node;
    };
    function button(text, handler) {
        const node = create('button', text);
        node.type = 'button';
        node.addEventListener('click', e => invoke(handler, e));
        return node;
    }
    async function invoke(handler, arg) {
        try { await handler(arg); }
        catch { notice('This plugin action could not run in Pear.'); }
    }

    const styles = create('style', `
        :root{color-scheme:dark;--keyColor:#b5ce64;--background:#19181f;--text-primary:#fcf6fb;--text-secondary:#c8c1ce}
        body{margin:0;background:var(--background);color:var(--text-primary);font:15px system-ui,sans-serif}
        #pear-actions{display:flex;flex-wrap:wrap;gap:8px;padding:14px;background:#25232d}
        #pear-pane{padding:20px;position:relative;overflow-wrap:anywhere}
        #pear-pane>*{display:block;max-width:100%}
        #pear-actions button,.pear-dialog button,.pear-transport button{color:#fff;background:#393543;
            border:none;border-radius:6px;padding:10px 15px;cursor:pointer;font:inherit}
        #pear-actions button:hover,.pear-dialog button:hover,.pear-transport button:hover{background:#60495c}
        #pear-actions button:focus-visible,.pear-dialog button:focus-visible{outline:2px solid var(--keyColor)}
        .pear-transport{display:flex;gap:6px}
        .pear-shelf{display:grid;gap:8px;grid-template-columns:repeat(auto-fill,minmax(148px,1fr))}
        .pear-track{display:flex;gap:10px;align-items:center;width:100%;padding:9px;border:0;
            color:inherit;background:transparent;text-align:left;cursor:pointer;font:inherit;border-radius:8px}
        .pear-track:hover:not(:disabled),.pear-track.active{background:#393543}
        .pear-track:disabled{cursor:default}
        .pear-track small{display:block;color:var(--text-secondary);margin-top:3px}
        .pear-track img{width:44px;aspect-ratio:1;border-radius:5px}
        .pear-menu{min-width:210px;padding:8px}
        .pear-menu button{display:block;width:100%;margin:2px 0;text-align:left}
        dialog{color:inherit;background:#25232d;border:none;border-radius:12px;padding:22px;max-width:85vw}
        dialog::backdrop{background:#0009}.pear-dialog>*{margin:6px}
        .pear-lyrics{white-space:pre-line;line-height:1.45;font-size:1.2em}
        .pear-lyrics .lyric-line{font-size:var(--fontSize,inherit);font-weight:600}
        .pear-lyrics .upcoming{opacity:.5}
        .pear-playing{width:min(80vw,620px);margin:10vh auto;text-align:center;font-size:1.25rem}
        .pear-playing canvas{padding:0!important;margin:2rem auto;max-height:20vh}
        .pear-playing .playing-indicator{display:block;font-size:2rem;color:var(--keyColor)}
    `);
    const nav = create('nav'), pane = create('main');
    nav.id = 'pear-actions'; pane.id = 'pear-pane';
    document.head.append(styles);
    document.body.append(nav, pane);

    function element(name, props = {}) {
        if (typeof name !== 'string' || !customElements.get(name)) throw new Error('Unavailable plugin view');
        return Object.assign(create(name), props);
    }
    let immersive = false, query = new URLSearchParams();
    const history = [], forward = [];
    const currentPage = () => ({node:pane.children[0], full:immersive, query});
    function view(node, full = false, params = new URLSearchParams(), remember = true) {
        if (remember) {
            forward.length = 0;
            if (pane.children.length) history.push(currentPage());
            if (history.length > 12) history.shift();
        }
        query = params;
        pane.replaceChildren(node);
        if (immersive !== full) {
            immersive = full;
            emit(papi, full ? 'immersive:opened' : 'immersive:closed');
            emit(papi, 'shell:layout_type_changed', {type: full ? 'immersive' : 'browser'});
        }
        emit(papi, 'browser:page_changed', {name: node.localName});
        show();
    }
    const router = {
        push(route) {
            const path = typeof route === 'string' ? route : route?.path;
            const tag = /^\/ugc\/plugins\/ce\/([a-z][a-z0-9.-]*-[a-z0-9.-]+)(?:\?.*)?$/i.exec(path)?.[1];
            if (!tag) return unavailable();
            const params = new URLSearchParams(path.split('?')[1] || '');
            for (const [key, value] of Object.entries(route?.query || {})) params.set(key, value);
            view(element(tag), false, params);
        },
        back() {
            const last = history.pop();
            if (!last && !immersive) return;
            if (pane.children.length && forward.length < 12) forward.push(currentPage());
            view(last?.node || create('p', 'Choose a plugin action above.'), last?.full, last?.query, false);
        },
        forward() {
            const next = forward.pop();
            if (!next) return;
            if (pane.children.length) history.push(currentPage());
            view(next.node,next.full,next.query,false);
        }
    };

    const dialogAPI = {
        createAlert: async (message, title) => notice([title, message].filter(Boolean).join(' · ')),
        createAlertOptions: ({message, title}) => dialogAPI.createAlert(message, title),
        createDialog({component, componentProps, windowClasses, windowStyles, backdropClose}) {
            const dialog = create('dialog');
            if (windowClasses) dialog.classList.add(...(Array.isArray(windowClasses) ? windowClasses : [windowClasses]));
            if (windowStyles) Object.assign(dialog.style, windowStyles);
            if (backdropClose) dialog.addEventListener('click', e => { if (e.target === dialog) dialog.close(); });
            return {
                close: () => dialog.close(),
                show() {
                    const content = element(component, componentProps);
                    dialog.replaceChildren(content, button('Close', () => dialog.close()));
                    document.body.append(dialog);
                    dialog.showModal();
                    show();
                    return new Promise(resolve => dialog.addEventListener('close', () => {
                        dialog.remove();
                        resolve(dialog.returnValue);
                    }, {once:true}));
                }
            };
        }
    };
    // The SDK's createModal helper builds a dialog directly in the DOM.
    if (window.HTMLDialogElement) {
        const open = HTMLDialogElement.prototype.showModal;
        HTMLDialogElement.prototype.showModal = function () { open.call(this); show(); };
    }
    function question(prompt, message, title, opts = {}) {
        return new Promise(resolve => {
            const dialog = create('dialog'), field = create('input');
            dialog.className = 'pear-dialog';
            const finish = value => { resolve(value); dialog.close(); };
            if (title) dialog.append(create('h3', title));
            dialog.append(create('p', message));
            const ok = button(opts.okLabel || 'OK', () => finish(prompt ? field.value : true));
            if (prompt) {
                field.minLength = Math.max(0, opts.minLength || 0);
                field.maxLength = Math.max(field.minLength, opts.maxLength ?? 4096);
                const validate = () => { ok.disabled = field.value.length < field.minLength || field.value.length > field.maxLength; };
                field.addEventListener('input', validate);
                field.addEventListener('keydown', e => { if (e.key === 'Enter' && !ok.disabled) ok.click(); });
                validate();
                dialog.append(field);
            }
            if (opts.showCancel !== false) dialog.append(button(opts.cancelLabel || 'Cancel', () => finish(null)));
            dialog.append(ok);
            dialog.addEventListener('close', () => { dialog.remove(); resolve(null); }, {once:true});
            document.body.append(dialog);
            dialog.showModal();
        });
    }
    dialogAPI.createConfirm = (...args) => question(false, ...args);
    dialogAPI.createPrompt = (...args) => question(true, ...args);

    // Keep the opaque-origin frame isolated. These collections live in this
    // plugin's private settings, never in a browser profile.
    const saved = input.config || {};
    const config = {plugins: Object.create(null), audio: {ciderAudio: {}}};
    const unref = value => value?.__v_isRef ? value.value : value;
    let settings = saved.settings || {};
    const storage = new Map(Object.entries(saved.storage || {}));
    async function saveConfig() {
        clearTimeout(pending);
        try {
            const json = JSON.stringify({settings: unref(settings), storage: Object.fromEntries(storage)});
            if (json.length > 32768) throw new RangeError();
            send({type: 'config', value: JSON.parse(json)});
        } catch { notice('Plugin settings are too large or cannot be serialized.'); }
    }
    let pending;
    function changed() {
        clearTimeout(pending);
        pending = setTimeout(saveConfig, 150);
    }
    // Plain modules may import setupConfig directly, without bundling Vue.
    // Preserve nested defaults and detect array edits and deletions as well
    // as assignments. No writes go to the prototype of a config object.
    function mergeSettings(defaults, saved) {
        if (saved === undefined) return defaults;
        if (!saved || typeof saved !== 'object' || Array.isArray(saved)) return saved;
        const merged = Object.assign(Object.create(null), defaults);
        for (const [key, value] of Object.entries(saved)) merged[key] = mergeSettings(merged[key], value);
        return merged;
    }
    const proxies = new WeakMap();
    function observeSettings(data) {
        if (!data || typeof data !== 'object') return data;
        if (proxies.has(data)) return proxies.get(data);
        const proxy = new Proxy(data, {
            get(target, key) {
                const value = target[key];
                return Object.hasOwn(target, key) ? observeSettings(value) : value;
            },
            set(target, key, value) {
                if (key === '__proto__') return false;
                target[key] = value;
                changed();
                return true;
            },
            deleteProperty(target, key) {
                const deleted = Reflect.deleteProperty(target, key);
                if (deleted) changed();
                return deleted;
            }
        });
        proxies.set(data, proxy);
        proxies.set(proxy, proxy);
        return proxy;
    }
    Object.defineProperty(config.plugins, input.id, {
        enumerable: true, get: () => unref(settings), set: value => { settings = value; changed(); }
    });
    function makeStorage(map, save) {
        return {
            get length() { return map.size; },
            key: n => [...map.keys()][n] ?? null,
            getItem: key => map.get(String(key)) ?? null,
            setItem(key, value) {
                const name = String(key), text = String(value);
                if (name.length > 128 || text.length > 32768 || map.size >= 64 && !map.has(name)) throw new RangeError();
                map.set(name, text); save();
            },
            removeItem(key) { map.delete(String(key)); save(); },
            clear() { map.clear(); save(); }
        };
    }
    Object.defineProperty(window, 'localStorage', {value: makeStorage(storage, changed)});
    Object.defineProperty(window, 'sessionStorage', {value: makeStorage(new Map(), () => {})});

    // Frequency data comes from Pear's read-only studio meter. Web Audio
    // node shims cannot record sources or alter the native signal chain.
    let bins = [], requested = false;
    function graphNode() { return {connect: target => target, disconnect() {}}; }
    function analyser() {
        if (!requested) { requested = true; send({type:'spectrum', value:true}); refresh(); }
        let fftSize = 2048;
        const frequency = index => {
            const hz = index * 48000 / fftSize;
            if (!hz || !bins.length || hz > 16000) return 0;
            return bins[Math.max(0, Math.min(bins.length - 1, Math.round(3 * Math.log2(hz / 31.25))))];
        };
        function fill(buffer, max, sample) {
            for (let i = 0; i < Math.min(buffer.length, max); i++) buffer[i] = sample(i);
        }
        return {
            ...graphNode(), minDecibels:-100, maxDecibels:-30, smoothingTimeConstant:0.8,
            get fftSize() { return fftSize; },
            set fftSize(v) { if (v >= 32 && v <= 32768 && (v & (v - 1)) === 0) fftSize = v; },
            get frequencyBinCount() { return fftSize / 2; },
            getByteFrequencyData(buffer) { fill(buffer, fftSize / 2, frequency); },
            getFloatFrequencyData(buffer) {
                fill(buffer, fftSize / 2, i => this.minDecibels + frequency(i) * (this.maxDecibels - this.minDecibels) / 255);
            },
            // The meter supplies no waveform data. Return the Web Audio silence levels.
            getFloatTimeDomainData(buffer) { buffer.fill(0, 0, fftSize); },
            getByteTimeDomainData(buffer) { buffer.fill(128, 0, fftSize); }
        };
    }
    const audioEvents = new EventTarget();
    const presetTypes = ['spatialPresets','capPresets','cocPresets','carPresets','user_ocprofiles','user_spprofiles'];
    const audioStore = {installedAddons:[]};
    const audio = window.CiderAudio = {
        store: audioStore, source: graphNode(), audioNodes: {}, fetchBufferCache: {},
        context: {
            sampleRate:48000, state:'running', get currentTime() { return state.position || 0; },
            createAnalyser: analyser, createChannelSplitter: graphNode, createChannelMerger: graphNode,
            createDelay: () => ({...graphNode(), delayTime:{value:0}}),
            createGain: () => ({...graphNode(), gain:{value:1}})
        },
        init: callback => callback?.(),
        subscribe(name, callback, opts) {
            audioEvents.addEventListener(name, e => callback(e.detail), opts);
            if (initialized && name === 'ready') queueMicrotask(() => callback(audio));
        },
        dispatchEvent: (name, detail) => emit(audioEvents, name, detail)
    };
    window.__BUILDINFO__ = {SPA_VERSION:'4.0.0'};
    // Bundled SDK builds may emit nominal asset URLs. Map only paths
    // present in this package, without fetching those URLs.
    const pathFor = file => {
        if (typeof file !== 'string') return;
        const prefix = '/plugins/' + input.id + '/';
        const raw = file.includes(prefix) ? file.split(prefix).pop() : file.replace(/^http:\/\/[^/]*:3058\//, '');
        const path = raw.replace(/^(?:\.\/|\/)+/, '');
        if (Object.hasOwn(input.files, path)) return path;
        if (file.startsWith('data:')) return Object.keys(input.files).find(k => input.files[k] === file);
    };

    // Registered commands can change after setup. Publish both menu labels
    // and matching indices together. Callbacks never cross the frame boundary.
    let refreshQueued = false;
    function refresh() {
        if (!initialized || refreshQueued) return;
        refreshQueued = true;
        queueMicrotask(() => { refreshQueued = false; publish(); });
    }
    function watched() {
        return new Proxy([], {set(list, key, value) { list[key] = value; refresh(); return true; }});
    }
    for (const key of presetTypes) audioStore[key] = watched();
    function registry(name, add, removeKey) {
        const entries = watched(), removers = new WeakMap();
        // Cider exposes Vue refs. Also support direct array access used by
        // plugins built with older kits, without exposing a second state.
        Object.defineProperty(entries, 'value', {get: () => entries});
        function remove(item) {
            const index = entries.indexOf(removers.get(item) || item);
            if (index >= 0) entries.splice(index, 1);
        }
        return {
            [name]: entries,
            [add](item) {
                if (item && !entries.includes(item)) entries.push(item);
                const unsubscribe = () => remove(item);
                removers.set(unsubscribe, item);
                return unsubscribe;
            },
            [removeKey]: remove
        };
    }
    const menu = () => registry('items', 'addMenuItem', 'removeMenuItem');
    const components = {
        MainMenu: menu(), ImmersiveMenu: menu(), MediaItemContextMenu: menu(),
        CustomButtons: registry('buttons', 'addCustomButton', 'removeCustomButton'),
        ImmersiveLayouts: registry('layouts', 'addLayout', 'removeLayout'),
        ImmersiveBackgrounds: registry('backgrounds', 'addBackground', 'removeBackground')
    };
    components.CustomButtons.getCustomButtonsByPosition = position =>
        components.CustomButtons.buttons.filter(item => item.location === position);
    components.ImmersiveBackgrounds.removeBackgroundByIdentifier = id => {
        const group = components.ImmersiveBackgrounds;
        group.removeBackground(group.backgrounds.find(item => item.identifier === id));
    };
    function removeLayoutByIdentifier(id) {
        const list = components.ImmersiveLayouts;
        list.removeLayout(list.layouts.find(layout => layout.identifier === id));
    }
    components.MediaItemContextMenu.removeLayoutByIdentifier = removeLayoutByIdentifier;
    components.ImmersiveLayouts.removeLayoutByIdentifier = removeLayoutByIdentifier;
    const onSelected = async (callback, arg) => {
        const before = new Set(document.body.children);
        await callback?.(arg);
        if ([...document.body.children].some(node => node !== pane && node !== nav &&
            node.style.display !== 'none' && (node.matches?.('canvas,dialog[open]') ||
            !before.has(node) && (node.localName.includes('-') || node.querySelector?.('button,input,select,textarea'))))) show();
    };
    function publish() {
        commands = [];
        nav.replaceChildren();
        function add(text, run, context) {
            const label = String(text || '').replace(/[\u0000-\u001f\u007f]/g, ' ').trim()
                .slice(0, 90).replace(/[\uD800-\uDBFF]$/, '');
            if (!label || commands.length >= 64 || commands.some(c => c.label === label)) return;
            const control = button(label, run);
            control.title = label;
            if (context) control.addEventListener('contextmenu', e => { e.preventDefault(); invoke(context, e); });
            nav.append(control);
            commands.push({label, run: () => control.click()});
        }
        for (const menu of [components.MainMenu, components.ImmersiveMenu, components.MediaItemContextMenu]) {
            for (const item of menu.items) if (item?.onClick) {
                add(item.label, () => onSelected(item.onClick.bind(item), current));
            }
        }
        for (const item of components.CustomButtons.buttons) {
            const click = (handler, tag) => e => handler ? onSelected(handler.bind(item), e) : view(element(tag));
            add(item.title || item.element, click(item.onClick, item.menuElement),
                item.onContextMenu || item.ctxMenuElement ? click(item.onContextMenu, item.ctxMenuElement) : null);
        }
        for (const item of [...components.ImmersiveLayouts.layouts, ...components.ImmersiveBackgrounds.backgrounds]) {
            add(item.name, () => view(element(item.component), true));
        }
        if (requested) add('Now Playing', showPlaying);
        if (plugin.SettingsElement) add('Settings', () => view(element(plugin.SettingsElement)));
        for (const key of presetTypes) for (const preset of audioStore[key]) {
            const path = pathFor(preset.file);
            if (path && /\.wav$/i.test(path)) add(preset.name || preset.id, () => action('preset', path));
        }
        if (!commands.length && [...document.body.children].some(node => node !== nav && node !== pane &&
            !['script','style','link'].includes(node.localName))) add('Open plugin', show);
        if (!commands.length) {
            pane.replaceChildren(create('p', 'This plugin did not register a supported command, setting or view.'));
            add('Check compatibility', show);
        }
        send({type:'ready', commands:commands.map(({label}) => ({label}))});
    }

    const renderers = new Map();
    // Visualizer plugins replace Cider's playing indicator using a DOM observer.
    // Reuse the same canvas across visits so plugins don't start another loop.
    let playingPane;
    function showPlaying() {
        if (!playingPane) {
            playingPane = create('section');
            playingPane.classList.add('pear-playing');
            const display = create('div'), indicator = create('span', '♫');
            indicator.classList.add('playing-indicator');
            display.append(indicator);
            playingPane.append(display, create('cider-amp-metadata-mojave'));
        }
        view(playingPane);
    }
    const transport = {
        AMPrevAction:['Previous', store.skipToPrevious], AMPlayAction:['Play / pause', store.playpause],
        AMNextAction:['Next', store.skipToNext], AMShuffleAction:['Shuffle', appleMusic.setShuffleState],
        AMRepeatAction:['Repeat', appleMusic.setRepeatState]
    };
    function renderComponent({component, element: root, props = {}}) {
        renderers.delete(root);
        mountComponent(component, root, props);
        return {unmount() { renderers.delete(root); root.replaceChildren(); }};
    }
    function songRow(resource, active = false, index) {
        const attrs = resource?.attributes || resource || {};
        const playable = /^songs?$/.test(resource?.type || attrs.playParams?.kind) && /^[1-9]\d{0,19}$/.test(resource?.id);
        const row = button('', () => choices.has(resource) ? selectQueued(resource) : playId(resource.id));
        row.classList.add('pear-track');
        if (active) row.classList.add('active');
        row.disabled = !playable;
        if (index != null) row.append(create('small', index));
        if (attrs.artwork?.url?.startsWith('data:image/')) {
            const cover = create('img');
            cover.src = attrs.artwork.url;
            cover.alt = '';
            row.append(cover);
        }
        const label = create('span', attrs.name);
        const secondary = [attrs.artistName, attrs.albumName].filter(Boolean).join(' · ');
        if (secondary) label.append(create('small', secondary));
        row.append(label);
        return row;
    }
    function lyricCues(xml) {
        if (typeof xml !== 'string' || xml.length > 262144 || /<!DOCTYPE/i.test(xml)) return [];
        const doc = new DOMParser().parseFromString(xml, 'application/xml');
        const lines = [];
        for (const p of doc.getElementsByTagNameNS('*', 'p')) {
            const begin = p.getAttribute('begin') || p.querySelector('[begin]')?.getAttribute('begin');
            if (!begin || !/^(?:\d+:){0,2}\d+(?:\.\d+)?(?:ms|s)?$/.test(begin)) continue;
            const time = begin.replace(/m?s$/, '').split(':').reduce((t, n) => t * 60 + Number(n), 0);
            const text = p.textContent.trim();
            if (text && Number.isFinite(time)) lines.push({time:begin.endsWith('ms') ? time / 1000 : time, text});
            if (lines.length >= 512) break;
        }
        return lines.sort((a, b) => a.time - b.time);
    }
    styles.textContent += `
        .pear-scroller{display:grid;grid-auto-flow:column;grid-auto-columns:min(80%,320px);overflow-x:auto;
            scroll-snap-type:x proximity;gap:10px;overscroll-behavior-inline:contain;padding:6px 0 12px}
        .pear-scroller>*{scroll-snap-align:start}
        .pear-track.pear-feature{display:flex;align-items:start;flex-direction:column;box-sizing:border-box;
            padding:16px;min-height:126px;justify-content:end;overflow:hidden;font-size:1.2em;font-weight:600;
            background:linear-gradient(135deg,#433546,#262331)}
        .pear-feature img{width:min(100%,180px);box-shadow:0 6px 16px #0005}
        .pear-feature small{font-size:.75em;font-weight:400}
        .pear-drawer{display:flex;flex-direction:column;gap:14px;height:100%;min-height:0}
        .pear-drawer>section{overflow-y:auto;flex:1}
        .pear-transport button[aria-pressed=true]{background:var(--keyColor);color:#251c23}
        .pear-toolbar{align-items:center;flex-wrap:wrap}.pear-toolbar strong{flex:1}
        .pear-scroll{display:block;overflow:auto;overscroll-behavior:contain;max-height:100%;scrollbar-width:thin}
        .pear-search{display:grid;gap:8px;min-width:0;max-height:100%;overflow:auto}
        .pear-search input{padding:10px;color:inherit;border-radius:6px;background:#292630;border:1px solid #554957}
        .pear-search button{width:100%;text-align:left}
        .pear-cue{transition:opacity .16s;white-space:pre-wrap}
        .pear-cue[aria-current=false]{opacity:.45}
        .pear-cue[aria-current=true]{color:var(--keyColor)}
        .pear-live,.pear-chip{padding:4px 9px;border-radius:14px;font-weight:600;background:#403644}
        .pear-live{background:#a82d49;color:white;font-size:.78rem;letter-spacing:.12em}
        .pear-collage{display:grid;grid-template-columns:1fr 1fr;aspect-ratio:1;overflow:hidden;border-radius:8px}
        .pear-collage img{display:block;width:100%;height:100%;object-fit:cover}
        .pear-collage img:only-child{grid-column:span 2}
        .pear-blur{overflow:hidden;display:block;position:relative;width:100%;height:100%;min-height:96px;
            background:linear-gradient(135deg,#563c50,#272538)}
        .pear-blur img{position:absolute;inset:-15%;width:130%;height:130%;object-fit:cover;opacity:.78;
            filter:blur(28px) saturate(1.6);animation:pear-drift 15s ease-in-out infinite alternate}
        @keyframes pear-drift{to{transform:rotate(12deg) scale(1.15)}}
        @media(prefers-reduced-motion:reduce){.pear-blur img{animation:none}}
        .pear-hls{display:grid;gap:10px;padding:14px;border-radius:10px;background:#111018;border:1px solid #353042}
        .pear-hls video{width:100%;aspect-ratio:16/9;background:#08080c;border-radius:6px}
        .pear-editor,.pear-station{display:grid;gap:10px;padding:14px;border-radius:10px;background:#22202b}
        .pear-editor input,.pear-station input{padding:9px;color:inherit;border-radius:6px;background:#19181f;border:1px solid #4c4355}
        .pear-queue3d{display:grid;gap:12px;padding:14px;perspective:900px}
        .pear-queue3d-stage{display:flex;gap:12px;overflow:hidden;justify-content:center;align-items:center;min-height:150px;transform-style:preserve-3d}
        .pear-queue3d-card{min-width:150px;max-width:210px;padding:12px;border-radius:10px;background:#2b2736;border:1px solid #4b4159;transition:transform .22s ease,opacity .22s ease;text-align:left;color:inherit;cursor:pointer}
        .pear-queue3d-card.active{border-color:var(--keyColor);background:#3a3247}
    `;
    const iconGlyphs = new Map(Object.entries({
        play:'▶',play_arrow:'▶',pause:'Ⅱ',stop:'■',skip_next:'▶|',skip_previous:'|◀',back:'‹',arrow_back:'←',
        forward:'›',arrow_forward:'→',close:'×',cancel:'×',add:'+',remove:'−',check:'✓',done:'✓',menu:'☰',
        more_horiz:'•••',more_vert:'⋮',more:'•••',settings:'⚙',search:'⌕',lyrics:'♪',music_note:'♫',
        favorite:'♥',favorite_border:'♡',heart:'♥',star:'★',shuffle:'⤨',repeat:'↻',volume_up:'◖))',queue_music:'☷'
    }));
    function iconText(name) {
        const text = String(name || '').slice(0,64);
        return iconGlyphs.get(text.toLowerCase().replace(/-/g,'_')) || text;
    }
    // Never fetch plugin-supplied artwork or inject SVG/HTML markup.
    function embeddedArt(url) {
        return typeof url === 'string' && /^data:image\/(png|jpe?g|webp|gif|avif);base64,/i.test(url) ? url : '';
    }
    function canSave(item) {
        return current && /^[1-9]\d{0,19}$/.test(current.id) && current.id === state.id &&
            item?.id === current.id && /^songs?$/.test(item.type || item.attributes?.playParams?.kind);
    }
    function saveSong(item) {
        if (canSave(item)) action('save', String(current.id));
    }
    function mediaMenu(resource, event) {
        const options = [];
        if (canSave(resource)) {
            options.push({label:state.playing ? 'Pause' : 'Play', onClick:() => {
                if (canSave(resource)) store.playpause();
            }}, {label:'Add to library…',onClick:() => saveSong(resource)});
        } else if (resource?.type === 'songs' && /^[1-9]\d{0,19}$/.test(resource.id)) {
            options.push({label:'Play',onClick:() => choices.has(resource) ? selectQueued(resource) : playId(resource.id)});
        }
        for (const entry of components.MediaItemContextMenu.items.slice(0,64)) {
            if (entry?.onClick) options.push({...entry,onClick:() => onSelected(entry.onClick.bind(entry),resource)});
        }
        if (!options.length) options.push({label:'No actions for this item',enabled:false});
        new Menu(options).show(event);
    }
    const stackTabs = new WeakMap();
    const panelControls = new Map([
        ['AirPlayButton',['Audio output','airplay']], ['AMEQ',['Audio studio','studio']],
        ['MiniPlayerButton',['Mini player','mini']], ['AddToPlaylistButton',['Add to playlist…','playlist']]
    ]);
    function mountComponent(component, root, props = {}) {
        renderers.delete(root);
        stackTabs.get(root)?.remove();
        stackTabs.delete(root);
        if (component === 'WinTitleBar') {
            root.classList.add('pear-transport','pear-toolbar');
            root.replaceChildren(create('strong',props.title || input.name));
            for (const [label,operation] of [['Minimize','minimize'],['Maximize / restore','maximize'],['Hide','hide']])
                root.append(button(label, () => send({type:'window',action:operation})));
            return;
        }
        if (panelControls.has(component)) {
            const [label,target] = panelControls.get(component);
            const available = () => target !== 'playlist' || canSave(props.item ?? props.resource);
            const control = button(label, () => { if (available()) action('panel',target); });
            root.replaceChildren(control);
            if (target === 'playlist') {
                renderers.set(root, () => {
                    control.disabled = !available();
                    control.title = control.disabled ? 'Choose the current catalog song' : 'Choose a playlist in Pear';
                });
                renderers.get(root)();
            }
            return;
        }
        if (component === 'ForwardNavButton') {
            root.replaceChildren(button(props.label || 'Forward', () => router.forward()));
            return;
        }
        if (component === 'PageHistoryContent') {
            const pages = history.slice().reverse();
            root.replaceChildren(...pages.map((page,i) => button(page.node.localName, () => {
                if (history.at(-i-1) === page) for (let n=0; n<=i; n++) router.back();
            })));
            if (!pages.length) root.append(create('p','No previous plugin pages.'));
            return;
        }
        if (component === 'AppScrollBounds' || component === 'OverlayScrollbar') {
            root.classList.add('pear-scroll');
            root.tabIndex = 0;
            root.setAttribute('role','region');
            root.setAttribute('aria-label',props.label || 'Scrollable content');
            if (props.element instanceof HTMLElement) root.replaceChildren(props.element);
            return;
        }
        if (component === 'AMTabsSmall') {
            const options = Array.isArray(props.tabs) ? props.tabs : props.items;
            if (!Array.isArray(options)) return;
            root.classList.add('pear-transport','pear-toolbar');
            root.replaceChildren();
            const tabs = options.slice(0,32);
            const value = tab => tab?.value ?? tab?.name ?? tab?.label ?? tab;
            const choose = active => [...root.children].forEach((node,i) =>
                node.setAttribute('aria-pressed',String(value(tabs[i]) === active)));
            for (const tab of tabs) {
                const control = button(tab?.label ?? value(tab), () => {
                    choose(value(tab));
                    emit(root,'update:modelValue',value(tab));
                    emit(root,'change',value(tab));
                    props['onUpdate:modelValue']?.(value(tab));
                    tab?.onClick?.();
                });
                control.disabled = !!tab?.disabled;
                root.append(control);
            }
            choose(props.modelValue ?? props.selectTab ?? value(tabs[0]));
            return;
        }
        if (['CommandCenter','HeaderSearch','Sidebar'].includes(component)) {
            // Filter only the commands published by this plugin. Never send
            // the query to Pear, another plugin or the Apple catalog.
            const field = create('input'), results = create('section');
            field.type = 'search';
            field.placeholder = props.placeholder || 'Search plugin commands';
            field.setAttribute('aria-label',field.placeholder);
            root.classList.add('pear-search');
            results.classList.add('pear-transport','pear-toolbar');
            root.replaceChildren(field,results);
            let last;
            const draw = () => {
                last = commands;
                const filter = field.value.trim().toLowerCase();
                const matches = commands.filter(cmd => cmd.label.toLowerCase().includes(filter));
                results.replaceChildren(...matches.map(cmd => button(cmd.label, () => {
                    if (commands.includes(cmd)) cmd.run();
                })));
                if (!matches.length) results.append(create('p','No matching plugin commands.'));
            };
            field.addEventListener('input',draw);
            field.addEventListener('keydown',event => {
                if (event.key === 'Enter') results.querySelector?.('button')?.click();
                if (event.key === 'Escape') { field.value=''; draw(); }
            });
            renderers.set(root, () => { if (last !== commands) draw(); });
            draw();
            return;
        }
        if (component === 'PageStackItem') {
            root.setAttribute('role','tabpanel');
            if (props.active != null) root.hidden = !props.active;
            if (props.title || props.label) root.setAttribute('aria-label',props.title || props.label);
            return;
        }
        if (component === 'PageStackContainer') {
            // Keep each page mounted so changing tabs preserves form state.
            const tabs = create('div');
            stackTabs.set(root,tabs);
            tabs.classList.add('pear-transport','pear-toolbar');
            if (Array.isArray(props.items)) {
                root.replaceChildren();
                for (const item of props.items.slice(0,32)) {
                    const page = create('cider-page-stack-item');
                    page.title = item?.title || item?.label;
                    if (item?.element instanceof HTMLElement) page.append(item.element);
                    else if (customElements.get(item?.component)) page.append(element(item.component,item.props));
                    else page.append(create('p',item?.text ?? ''));
                    root.append(page);
                }
            }
            if (root.prepend) root.prepend(tabs);
            else root.append(tabs);
            let previous = [], selected = Number(props.index) || 0;
            function updateTabs() {
                if (stackTabs.get(root) !== tabs) return;
                const pages = [...root.children].filter(p => p.localName === 'cider-page-stack-item').slice(0,32);
                if (pages.length === previous.length && pages.every((p,i) => p === previous[i])) return;
                previous = pages;
                const choose = index => {
                    selected = index;
                    pages.forEach((page,i) => {
                        page.hidden = i !== selected;
                        tabs.children[i].setAttribute('aria-pressed',String(!page.hidden));
                    });
                };
                tabs.replaceChildren(...pages.map((page,i) => button(page.title || page.label || String(i+1), () => {
                    choose(i);
                    emit(root,'change',i);
                })));
                choose(pages[selected] ? selected : 0);
            }
            // Children can attach after the custom element itself.
            renderers.set(root,updateTabs);
            updateTabs();
            queueMicrotask(updateTabs);
            return;
        }
        if (component === 'CInput' || component === 'CSelect') {
            const select = component === 'CSelect';
            const field = create(select ? 'select' : 'input');
            field.setAttribute('aria-label',props.label || props.placeholder || (select ? 'Choose' : 'Text'));
            field.disabled = !!props.disabled;
            if (select && Array.isArray(props.options)) {
                for (const item of props.options.slice(0,500)) {
                    const option = create('option',item?.label ?? item);
                    option.value = item?.value ?? item;
                    field.append(option);
                }
            }
            if (!select) field.placeholder = props.placeholder || '';
            field.value = props.modelValue ?? props.value ?? '';
            field.addEventListener(select ? 'change' : 'input', () => {
                if (props === root.props) props.value = props.modelValue = field.value;
                emit(root,'update:modelValue',field.value);
                props['onUpdate:modelValue']?.(field.value);
            });
            root.replaceChildren(field);
            return;
        }
        if (component === 'AddToLibraryButton') {
            const target = () => Object.hasOwn(props,'item') ? props.item : current;
            const save = button(props.hideLabel || props.type === 'compact' ? '+' : 'Add to library…', () => saveSong(target()));
            save.setAttribute('aria-label','Add to library');
            root.replaceChildren(save);
            renderers.set(root, () => {
                save.disabled = !canSave(target());
                save.title = save.disabled ? 'Only the current catalog song can be saved' : 'Review in Pear';
            });
            renderers.get(root)();
            return;
        }
        if (['MediaItemContextMenu','MoreBtn','MainMenuButton'].includes(component)) {
            const main = component === 'MainMenuButton';
            const more = button(props.label || (main ? 'Menu' : '•••'), event => {
                if (!main) return mediaMenu(props.item ?? props.resource ?? current,event);
                new Menu(commands.map(cmd => ({label:cmd.label,onClick:cmd.run}))).show(event);
            });
            more.setAttribute('aria-label',main ? 'Plugin menu' : 'More actions');
            root.replaceChildren(more);
            return;
        }
        if (component === 'ModalTitleBar' || component === 'ChromeTop') {
            const modal = component === 'ModalTitleBar';
            root.classList.add('pear-transport','pear-toolbar');
            const back = button('Back', () => modal ? emit(root,'back-pressed') : router.back());
            root.replaceChildren();
            if (!modal || props.backBtn) root.append(back);
            root.append(create('strong',props.title || input.name));
            if (modal) root.append(button('Close', () => {
                emit(root,'close-pressed');
                root.closest?.('dialog[open]')?.close();
            }));
            else root.append(create('cider-main-menu-button'),create('cider-lyrics-button'),create('cider-queue-button'));
            return;
        }
        if (['ImmersiveDrawerContent','RightDrawerContent'].includes(component)) {
            const tabs = create('div'), content = create('section');
            root.classList.add('pear-drawer');
            tabs.classList.add('pear-transport');
            const lyrics = button('Lyrics', () => select(false)), list = button('Up next', () => select(true));
            function select(upNext) {
                lyrics.setAttribute('aria-pressed',String(!upNext));
                list.setAttribute('aria-pressed',String(upNext));
                content.replaceChildren(create(upNext ? 'cider-amqueue' : 'cider-immersive-lyric-view'));
            }
            tabs.append(lyrics,list);
            root.replaceChildren(create('cider-immersive-metadata'),tabs,content);
            select(component === 'RightDrawerContent' || props.selectTab === 'up-next');
            return;
        }
        if (component === 'ImmersiveButton') {
            root.replaceChildren(button(immersive ? 'Back' : 'Open player', () => {
                if (immersive) return router.back();
                const player = create('section');
                player.append(create('cider-back-nav-button'),create('cider-immersive-artwork'),
                    create('cider-immersive-drawer-content'),create('cider-amplayback-actions'));
                view(player,true);
            }));
            return;
        }
        if (['ContextMenuIcon','NIcon','SVGIcon','QIcon'].includes(component)) {
            const icon = create('span',iconText(props.name || props.icon || props.label));
            icon.setAttribute('role','img');
            icon.setAttribute('aria-label',props.label || props.name || props.icon || 'Icon');
            if (bounded(+props.size,128)) icon.style.fontSize = +props.size + 'px';
            root.replaceChildren(icon);
            return;
        }
        if (['ChromeButton','PluginBaseButton','ContextMenuIconButton','QMenuItem','CascadeItem'].includes(component)) {
            const item = props.item || props;
            const text = [iconText(item.icon),item.label || item.title].filter(Boolean).join(' ');
            const control = button(text || 'Menu', event => {
                const children = item.children || item.items;
                if (Array.isArray(children)) return new Menu(children.slice(0,64)).show(event);
                return item.onClick?.(event);
            });
            control.disabled = item.enabled === false || !!item.disabled;
            if (item.checked != null) control.setAttribute('aria-pressed',String(!!item.checked));
            root.replaceChildren(control);
            return;
        }
        if (component === 'GroupingHeader' || component === 'SidebarLabel') {
            root.replaceChildren(create(component === 'GroupingHeader' ? 'h3' : 'strong',props.label || props.title || props.name));
            if (props.subtitle) root.append(create('p',props.subtitle));
            return;
        }
        if (component === 'AMQueue') {
            let previous;
            renderers.set(root, () => {
                if (previous === queued) return;
                previous = queued;
                const title = create('h3', 'Up next');
                if (!upcoming) root.replaceChildren(title, create('p', 'Enable queue sharing when starting this plugin.'));
                else if (!queued.length) root.replaceChildren(title, create('p', 'No catalog songs queued.'));
                else root.replaceChildren(title, ...queued.map((item, i) => songRow(item, false, i + 1)));
            });
            renderers.get(root)();
            return;
        }
        if (['ListItem','ListItemShort','ListItemScaffold','MediaItem','HeroItem','SuperHeroItem','PowerSwoosh'].includes(component)) {
            const row = songRow(props.resource || props.item, props.active, props.index);
            if (component === 'PowerSwoosh') row.classList.add('pear-feature');
            root.replaceChildren(row);
            return;
        }
        if (component === 'GroupingView') {
            root.replaceChildren();
            if (Array.isArray(props.items)) for (const group of props.items.slice(0,32)) {
                const section = create('section');
                mountComponent('GroupingSlider',section,{title:group?.title,subtitle:group?.subtitle,items:group?.items});
                root.append(section);
            }
            return;
        }
        if (['MediaItemGrid','MediaItemSlider','ListItemScroller','RichAlbumGrid','HeroItemScroller',
            'PowerSwooshScroller','GroupingSlider'].includes(component)) {
            const shelf = create('div');
            const featured = component === 'PowerSwooshScroller' || component === 'HeroItemScroller';
            if (featured || component.endsWith('Slider') || component === 'ListItemScroller' && props.chunkSize) {
                shelf.classList.add('pear-scroller');
                shelf.tabIndex = 0;
                shelf.setAttribute('aria-label',props.title || 'Browse items');
                const rows = Number.isInteger(+props.chunkSize) ? Math.min(6,Math.max(1,+props.chunkSize)) : 1;
                shelf.style.gridTemplateRows = 'repeat(' + rows + ',auto)';
            } else if (component !== 'ListItemScroller') shelf.classList.add('pear-shelf');
            if (Array.isArray(props.items)) for (const resource of props.items.slice(0, 500)) {
                const row = songRow(resource);
                if (featured) row.classList.add('pear-feature');
                shelf.append(row);
            }
            root.replaceChildren();
            if (props.title) root.append(create('h3', props.title));
            if (props.subtitle) root.append(create('p', props.subtitle));
            root.append(shelf);
            return;
        }
        if (['NavigationButton','BackNavButton','RouterLink'].includes(component)) {
            root.replaceChildren(button(props.label || props.title || props.path || props.to || 'Back', () => {
                if (component === 'BackNavButton') router.back();
                else if ((props.path || props.to) && !props.noDefaultInteract) router.push(props.path || props.to);
            }));
            return;
        }
        if (component === 'QueueButton' || component === 'LyricsButton') {
            const isQueue = component === 'QueueButton';
            root.replaceChildren(button(isQueue ? 'Queue' : 'Lyrics', () => view(create(isQueue ? 'cider-amqueue' : 'cider-lyric-view'))));
            return;
        }
        if (Object.hasOwn(transport, component)) {
            const [name, run] = transport[component];
            root.replaceChildren(button(name, () => run()));
            return;
        }
        if (['AMPlaybackActions','MojavePlayer','GlassPlayerActions','LCDPlayer','LCDPlayerTop',
            'LCDPlayerGlass','LCDPlayerMavericks','AMPLCD','AMPLCDGlass','ImmersiveSolariumPlayer'].includes(component)) {
            root.classList.add('pear-transport');
            root.replaceChildren(...Object.values(transport).slice(0, 3).map(([name, run]) => button(name, run)));
            return;
        }
        if (['AMVolumeSlider','VolumePopup','AMProgressBar','AMProgressWidget','AMProgressMavericks'].includes(component)) {
            const slider = create('input'), volume = component === 'AMVolumeSlider' || component === 'VolumePopup';
            slider.ariaLabel = volume ? 'Volume' : 'Playback position';
            slider.type = 'range'; slider.min = 0; slider.step = volume ? .01 : 1;
            slider.addEventListener('change', () => (volume ? store.setVolume : store.seekToTime)(+slider.value));
            root.replaceChildren(slider);
            renderers.set(root, () => {
                slider.max = volume ? 1 : state.duration;
                if (slider !== document.activeElement) slider.value = volume ? state.volume : state.position;
            });
        } else if (component === 'LiveBadge') {
            const badge = create('span','LIVE');
            badge.classList.add('pear-live');
            root.replaceChildren(badge);
            renderers.set(root, () => {
                badge.hidden = !(props.live ?? props.item?.attributes?.isLive ?? state.live);
            });
        } else if (component === 'ArtistChip') {
            const name = create('span');
            name.classList.add('pear-chip');
            root.replaceChildren(name);
            renderers.set(root, () => {
                name.textContent = props.label || props.item?.attributes?.artistName ||
                    props.item?.attributes?.name || props.artist?.attributes?.name || state.artist || '';
                name.hidden = !name.textContent;
            });
        } else if (component === 'ArtworkCollection') {
            const grid = create('div');
            grid.classList.add('pear-collage');
            root.replaceChildren(grid);
            let previous;
            renderers.set(root, () => {
                const items = Array.isArray(props.items) ? props.items : [props.item ?? current];
                const covers = items.slice(0,4).map(item => embeddedArt(item?.attributes?.artwork?.url)).filter(Boolean);
                const key = covers.join('|');
                if (previous === key) return;
                previous = key;
                grid.hidden = !covers.length;
                grid.replaceChildren(...covers.map(src => {
                    const img = create('img');
                    img.src = src;
                    img.alt = '';
                    return img;
                }));
            });
        } else if (component === 'ArtworkBlurMap' || component === 'AdaptiveColorBackground') {
            const layer = create('div'), image = create('img');
            layer.classList.add('pear-blur');
            layer.setAttribute('aria-hidden','true');
            if (component === 'AdaptiveColorBackground') {
                image.style.opacity = '.3';
                image.style.animation = 'none';
                image.addEventListener('load', () => {
                    // Average the already embedded cover. Never request an image.
                    const swatch = create('canvas');
                    swatch.width = swatch.height = 1;
                    const ctx = swatch.getContext?.('2d');
                    if (!ctx || !image.naturalWidth) return;
                    ctx.drawImage(image,0,0,1,1);
                    const [r,g,b] = ctx.getImageData(0,0,1,1).data;
                    layer.style.background = 'linear-gradient(145deg,rgb(' + [r,g,b].join(',') + '),#19181f)';
                });
            } else if (props.noAnimation) image.style.animation = 'none';
            else if (+props.bpm >= 30 && +props.bpm <= 240) image.style.animationDuration = 960 / +props.bpm + 's';
            layer.append(image);
            root.replaceChildren(layer);
            renderers.set(root, () => {
                const cover = embeddedArt(props.image?.src || props.image) ||
                    embeddedArt(props.item?.attributes?.artwork?.url) || embeddedArt(state.artwork);
                if (cover && cover !== image.src) image.src = cover;
                if (!cover) layer.style.background = '';
                image.hidden = !cover;
            });
        } else if (['ImmersiveArtwork','MediaItemArtwork'].includes(component)) {
            const img = create('img');
            img.style.maxWidth = '100%';
            root.replaceChildren(img);
            renderers.set(root, () => {
                const cover = embeddedArt(props.item?.attributes?.artwork?.url || state.artwork);
                if (cover && cover !== img.src) img.src = cover;
                img.hidden = !cover;
                img.alt = props.item?.attributes?.name || state.title || '';
            });
        } else if (['LyricView','ImmersiveLyricView','SimpleLyricView'].includes(component)) {
            root.classList.add('pear-lyrics');
            const view = create('div');
            view.classList.add('lyric-view');
            root.replaceChildren(view);
            const custom = component === 'SimpleLyricView' && props.lyricsXml ? lyricCues(props.lyricsXml) : null;
            let rendered;
            renderers.set(root, () => {
                const lines = custom || state.lyrics || [];
                const index = lines.findLastIndex(line => line.time <= state.position);
                const visible = lines.slice(Math.max(0, index), index + 4).map(line => line.text);
                const key = JSON.stringify([index, visible]);
                if (rendered === key) return;
                rendered = key;
                if (!visible.length) visible.push('No timed lyrics for this song.');
                view.replaceChildren(...visible.map((text, i) => {
                    const line = create('div', text);
                    line.classList.add('lyric-line', (index < 0 || i) ? 'upcoming' : 'active');
                    return line;
                }));
            });
        } else if (['LyricLine','LyricDots','LyricWord','LyricWordSimple'].includes(component)) {
            const dots = component === 'LyricDots';
            const text = create(component === 'LyricLine' ? 'div' : 'span');
            text.classList.add('pear-cue',component === 'LyricLine' ? 'lyric-line' : 'lyric-word');
            root.replaceChildren(text);
            renderers.set(root, () => {
                const lines = state.lyrics || [];
                const index = lines.findLastIndex(line => line.time <= state.position);
                const cue = props.line ?? props.word ?? (component === 'LyricLine' ? lines[props.index ?? index] : null);
                const start = Number(props.begin ?? cue?.time ?? cue?.begin);
                const end = Number(props.end ?? cue?.end ?? lines[Number(props.index ?? index)+1]?.time ?? Infinity);
                const active = props.active ?? (state.position >= start && state.position < end);
                if (dots) {
                    const remaining = (Number.isFinite(start) ? start : lines[index+1]?.time) - state.position;
                    text.hidden = !(remaining > 0 && remaining <= 3);
                    text.textContent = text.hidden ? '' : '● '.repeat(Math.ceil(remaining)).trim();
                    text.setAttribute('aria-hidden','true');
                } else {
                    text.textContent = props.text ?? cue?.text ?? (typeof cue === 'string' ? cue : '');
                    text.setAttribute('aria-current',String(!!active));
                }
            });
        } else if (component === 'PlayingIndicator') {
            const indicator = create('span');
            indicator.classList.add('playing-indicator');
            root.replaceChildren(indicator);
            renderers.set(root, () => { indicator.textContent = state.playing ? '♫' : 'Ⅱ'; });
        } else if (component === 'Explicit') {
            renderers.set(root, () => { root.textContent = state.explicit ? '🅴' : ''; });
        } else if (component === 'AMTime') {
            renderers.set(root, () => { root.textContent = Math.floor(state.position / 60) + ':' +
                String(Math.floor(state.position % 60)).padStart(2, '0'); });
        } else if (component === 'AMPMetadataMojave' || component === 'ImmersiveMetadata') {
            renderers.set(root, () => { root.textContent = [state.title, state.artist].filter(Boolean).join(' · '); });
        } else if (component === 'HLSVideo') {
            root.classList.add('pear-hls');
            const video = create('video');
            video.controls = false;
            video.muted = !!props.muted;
            video.setAttribute?.('playsinline', '');
            video.setAttribute?.('aria-label', props.title || state.title || 'HLS Video');
            const meta = create('div');
            const bar = create('div');
            bar.classList.add('pear-transport', 'pear-toolbar');
            const playBtn = button('Play / pause', () => store.playpause());
            const timeEl = create('span');
            bar.append(playBtn, timeEl);
            const note = create('small', props.src ? 'External HLS playback is isolated in Pear; audio stays on the native player.' : 'Sandboxed video surface');
            root.replaceChildren(video, meta, bar, note);
            renderers.set(root, () => {
                meta.textContent = [props.title || state.title || 'No video playing', state.artist].filter(Boolean).join(' · ');
                timeEl.textContent = Math.floor((state.position || 0) / 60) + ':' +
                    String(Math.floor((state.position || 0) % 60)).padStart(2, '0');
                playBtn.textContent = state.playing ? 'Pause' : 'Play';
            });
        } else if (component === 'PlaylistEditor') {
            root.classList.add('pear-editor');
            const heading = create('h3', props.title || 'Edit Playlist');
            const nameInput = create('input');
            nameInput.placeholder = 'Playlist name';
            nameInput.value = props.playlist?.name || props.name || '';
            nameInput.setAttribute?.('aria-label', 'Playlist name');
            const descInput = create('input');
            descInput.placeholder = 'Description';
            descInput.value = props.playlist?.description || props.description || '';
            descInput.setAttribute?.('aria-label', 'Playlist description');
            const listEl = create('div');
            const initialTracks = Array.isArray(props.playlist?.tracks) ? props.playlist.tracks
                : Array.isArray(props.items) ? props.items : [...queued];
            let tracks = initialTracks.slice(0, 200);
            const drawTracks = () => {
                listEl.replaceChildren();
                if (!tracks.length) {
                    listEl.append(create('p', 'No tracks in playlist draft.'));
                    return;
                }
                tracks.forEach((tr, idx) => {
                    const row = create('div');
                    row.classList.add('pear-transport', 'pear-toolbar');
                    const title = tr?.attributes?.name || tr?.name || tr?.title || 'Track ' + (idx + 1);
                    row.append(create('strong', title));
                    if (idx > 0) row.append(button('↑', () => {
                        [tracks[idx - 1], tracks[idx]] = [tracks[idx], tracks[idx - 1]];
                        drawTracks();
                    }));
                    row.append(button('Remove', () => {
                        tracks = tracks.filter((_, i) => i !== idx);
                        drawTracks();
                    }));
                    listEl.append(row);
                });
            };
            const saveBtn = button('Save playlist', () => {
                const payload = {name: nameInput.value.trim(), description: descInput.value.trim(), items: [...tracks]};
                emit(root, 'save', payload);
                emit(root, 'update:playlist', payload);
                props.onSave?.(payload);
                notice('Playlist draft saved: ' + (payload.name || 'Untitled'));
            });
            root.replaceChildren(heading, nameInput, descInput, listEl, saveBtn);
            drawTracks();
            return;
        } else if (component === 'CreateStation') {
            root.classList.add('pear-station');
            const seedEl = create('strong');
            const nameInput = create('input');
            nameInput.placeholder = 'Station seed artist or song';
            nameInput.setAttribute?.('aria-label', 'Station seed');
            const createBtn = button(props.label || 'Create Station', () => {
                const seed = props.item ?? props.resource ?? current;
                const payload = {
                    id: seed?.id || '',
                    name: nameInput.value.trim() || seed?.attributes?.name || seed?.name || state.title || '',
                    artist: seed?.attributes?.artistName || state.artist || ''
                };
                emit(root, 'create-station', payload);
                props.onCreate?.(payload);
                notice('Station requested: ' + (payload.artist || payload.name || 'Mix'));
            });
            root.replaceChildren(seedEl, nameInput, createBtn);
            renderers.set(root, () => {
                const seed = props.item ?? props.resource ?? current;
                const label = seed?.attributes?.artistName || seed?.attributes?.name || state.artist || state.title || 'Personal Station';
                seedEl.textContent = 'Station seed: ' + label;
                if (!nameInput.value && label) nameInput.value = label;
            });
        } else if (component === 'Queue3D') {
            root.classList.add('pear-queue3d');
            const header = create('div');
            header.classList.add('pear-transport', 'pear-toolbar');
            const stage = create('div');
            stage.classList.add('pear-queue3d-stage');
            let focus = 0;
            const prevBtn = button('‹ Prev', () => { if (focus > 0) { focus--; draw(); } });
            const nextBtn = button('Next ›', () => { if (focus + 1 < queued.length) { focus++; draw(); } });
            header.append(create('strong', '3D Queue'), prevBtn, nextBtn);
            root.replaceChildren(header, stage);
            const draw = () => {
                const list = Array.isArray(props.items) ? props.items : queued;
                if (focus >= list.length) focus = Math.max(0, list.length - 1);
                stage.replaceChildren();
                if (!list.length) {
                    stage.append(create('p', upcoming ? 'No catalog songs queued.' : 'Enable queue sharing to view 3D queue.'));
                    return;
                }
                const start = Math.max(0, focus - 2), end = Math.min(list.length, focus + 3);
                for (let i = start; i < end; i++) {
                    const item = list[i];
                    const delta = i - focus;
                    const attrs = item?.attributes || item || {};
                    const card = button(attrs.name || 'Track ' + (i + 1), () => {
                        focus = i;
                        if (choices.has(item)) selectQueued(item);
                        else if (/^[1-9]\d{0,19}$/.test(String(item?.id || ''))) playId(item.id);
                        draw();
                    });
                    card.classList.add('pear-queue3d-card');
                    if (delta === 0) card.classList.add('active');
                    card.style.transform = `perspective(800px) rotateY(${delta * -18}deg) translateZ(${delta === 0 ? 32 : -24}px)`;
                    card.style.opacity = String(Math.max(0.45, 1 - Math.abs(delta) * 0.22));
                    if (attrs.artistName) card.append(create('small', attrs.artistName));
                    stage.append(card);
                }
            };
            renderers.set(root, draw);
        } else if (component === 'AppShell') {
            root.classList.add('pear-drawer');
            root.replaceChildren(create('cider-chrome-top'), create('cider-sidebar'), create('cider-amplayback-actions'));
            return;
        } else {
            root.replaceChildren(create('p','This Cider component is unavailable in Pear.'));
            return;
        }
        renderers.get(root)();
    }

    // Immersive layouts may use the native custom tags directly instead of
    // RenderComponent. Both routes use Pear's current snapshot and controls.
    const elements = {
        'win-title-bar':'WinTitleBar', 'forward-nav-button':'ForwardNavButton', 'page-history-content':'PageHistoryContent',
        'airplay-button':'AirPlayButton', 'ameq':'AMEQ', 'mini-player-button':'MiniPlayerButton',
        'add-to-playlist-button':'AddToPlaylistButton', 'adaptive-color-background':'AdaptiveColorBackground',
        'lyric-line':'LyricLine', 'lyric-dots':'LyricDots', 'lyric-word':'LyricWord', 'lyric-word-simple':'LyricWordSimple',
        'command-center':'CommandCenter', 'header-search':'HeaderSearch', 'sidebar':'Sidebar',
        'overlay-scrollbar':'OverlayScrollbar', 'app-scroll-bounds':'AppScrollBounds',
        'am-tabs-small':'AMTabsSmall', 'grouping-view':'GroupingView',
        'cinput':'CInput', 'cselect':'CSelect', 'router-link':'RouterLink',
        'page-stack-container':'PageStackContainer', 'page-stack-item':'PageStackItem',
        'modal-title-bar':'ModalTitleBar', 'chrome-top':'ChromeTop', 'sidebar-label':'SidebarLabel',
        'chrome-button':'ChromeButton', 'plugin-base-button':'PluginBaseButton', 'main-menu-button':'MainMenuButton',
        'media-item-context-menu':'MediaItemContextMenu', 'more-btn':'MoreBtn',
        'context-menu-icon':'ContextMenuIcon', 'context-menu-icon-button':'ContextMenuIconButton',
        'qmenu-item':'QMenuItem', 'cascade-item':'CascadeItem', 'nicon':'NIcon', 'qicon':'QIcon', 'svgicon':'SVGIcon',
        'add-to-library-button':'AddToLibraryButton', 'artist-chip':'ArtistChip', 'artwork-collection':'ArtworkCollection',
        'live-badge':'LiveBadge', 'immersive-drawer-content':'ImmersiveDrawerContent',
        'right-drawer-content':'RightDrawerContent', 'immersive-button':'ImmersiveButton',
        'power-swoosh':'PowerSwoosh', 'power-swoosh-scroller':'PowerSwooshScroller',
        'hero-item-scroller':'HeroItemScroller', 'grouping-slider':'GroupingSlider', 'grouping-header':'GroupingHeader',
        'artwork-blur-map':'ArtworkBlurMap', 'chrome-artwork-blurmap':'ArtworkBlurMap',
        'app-blurmap':'ArtworkBlurMap', 'oobeblur-map':'ArtworkBlurMap',
        'amqueue':'AMQueue', 'amnext-action':'AMNextAction', 'amplay-action':'AMPlayAction',
        'amplayback-actions':'AMPlaybackActions', 'amprev-action':'AMPrevAction', 'amtime':'AMTime',
        'amshuffle-action':'AMShuffleAction', 'amrepeat-action':'AMRepeatAction', 'amvolume-slider':'AMVolumeSlider',
        'ampmetadata-mojave':'AMPMetadataMojave', 'amprogress-bar':'AMProgressBar', 'amprogress-widget':'AMProgressWidget',
        'amprogress-mavericks':'AMProgressMavericks', 'amplcd':'AMPLCD', 'amplcd-glass':'AMPLCDGlass',
        'lcdplayer':'LCDPlayer', 'lcdplayer-top':'LCDPlayerTop', 'lcdplayer-mavericks':'LCDPlayerMavericks',
        'mojave-player':'MojavePlayer', 'glass-player-actions':'GlassPlayerActions', 'volume-popup':'VolumePopup',
        'immersive-solarium-player':'ImmersiveSolariumPlayer', 'immersive-metadata':'ImmersiveMetadata',
        'simple-lyric-view':'SimpleLyricView', 'lyric-view-focus':'LyricView', 'lyrics-button':'LyricsButton',
        'playing-indicator':'PlayingIndicator', 'explicit':'Explicit', 'queue-now-playing':'AMPMetadataMojave',
        'queue-button':'QueueButton', 'back-nav-button':'BackNavButton', 'navigation-button':'NavigationButton',
        'media-item':'MediaItem', 'media-item-grid':'MediaItemGrid', 'media-item-slider':'MediaItemSlider',
        'list-item':'ListItem', 'list-item-short':'ListItemShort', 'list-item-scaffold':'ListItemScaffold',
        'list-item-scroller':'ListItemScroller', 'rich-album-grid':'RichAlbumGrid', 'hero-item':'HeroItem',
        'super-hero-item':'SuperHeroItem',
        'immersive-lyric-view':'ImmersiveLyricView', 'lyric-view':'LyricView',
        'immersive-artwork':'ImmersiveArtwork', 'media-item-artwork':'MediaItemArtwork',
        'lcdplayer-glass':'LCDPlayerGlass', 'amp-metadata-mojave':'AMPMetadataMojave',
        'am-playback-actions':'AMPlaybackActions', 'am-volume-slider':'AMVolumeSlider',
        'am-progress-bar':'AMProgressBar', 'am-time':'AMTime',
        'hls-video':'HLSVideo',
        'playlist-editor':'PlaylistEditor', 'am-playlist-editor':'PlaylistEditor', 'edit-playlist-modal':'PlaylistEditor',
        'create-station':'CreateStation', 'station-creator':'CreateStation', 'create-station-button':'CreateStation',
        'queue-3d':'Queue3D', 'am-queue-3d':'Queue3D', 'amqueue-3d':'Queue3D', 'queue-3d-view':'Queue3D',
        'app-shell':'AppShell', 'cider-shell':'AppShell'
    };
    const booleanProps = ['active','noDefaultInteract','hideLabel','backBtn','live','noAnimation','disabled','enabled','checked','muted','autoplay'];
    const propNames = [...booleanProps,'item','items','resource','artist','index','title','subtitle','label','path','lyricsXml',
        'name','icon','size','type','image','bpm','chunkSize','selectTab','options','value','modelValue','placeholder','to',
        'tabs','line','text','word','begin','end','src','playlist','description','poster'];
    const attrNames = propNames.map(name => name.replace(/[A-Z]/g, letter => '-' + letter.toLowerCase()));
    for (const [tag, component] of Object.entries(elements)) {
        // Vue checks whether a property exists on the element before
        // deciding whether to assign the object or stringify an attribute.
        class Component extends HTMLElement {
            props = Object.create(null);
            static observedAttributes = attrNames;
            attributeChangedCallback(name, before, after) {
                const prop = propNames[attrNames.indexOf(name)];
                this[prop] = booleanProps.includes(prop) ? after == null ? undefined : after !== 'false' : after;
            }
            connectedCallback() { mountComponent(component, this, this.props); }
            disconnectedCallback() { renderers.delete(this); }
        }
        for (const key of propNames) Object.defineProperty(Component.prototype, key, {
            get() { return this.props[key]; },
            set(v) {
                if (Object.hasOwn(this.props,key) && this.props[key] === v) return;
                this.props[key] = v;
                if (this.isConnected) this.connectedCallback();
            }
        });
        customElements.define('cider-' + tag, Component);
    }

    function redraw() {
        for (const [root, render] of renderers) {
            if (root.isConnected) render();
            else renderers.delete(root);
        }
    }
    function queueChanged() {
        const data = {queue, items:queue.items};
        music.dispatchEvent(Object.assign(new Event('queueItemsDidChange'), data));
        emit(papi, 'queueItemsDidChange', data);
    }
    function update(next) {
        const old = state;
        state = next;
        const changedTrack = old.id !== next.id || old.title !== next.title;
        if (changedTrack || old.artist !== next.artist || old.album !== next.album || old.explicit !== next.explicit ||
            old.albumId !== next.albumId || old.market !== next.market || old.artwork !== next.artwork || old.duration !== next.duration) current = nowPlaying(next);
        const fire = (name, data, domName) => {
            music.dispatchEvent(Object.assign(new Event(name), data));
            emit(papi, name, data);
            if (domName) emit(media, domName);
        };
        if (changedTrack) fire('nowPlayingItemDidChange', {item:current, nowPlayingItem:current}, 'loadedmetadata');
        if (old.playing !== next.playing) fire('playbackStateDidChange', {state:music.playbackState}, next.playing ? 'play' : 'pause');
        if (old.position !== next.position) fire('playbackTimeDidChange', {currentPlaybackTime:next.position}, 'timeupdate');
        if (old.duration !== next.duration) fire('playbackDurationDidChange', {duration:next.duration}, 'durationchange');
        if (old.volume !== next.volume) fire('playbackVolumeDidChange', {volume:next.volume}, 'volumechange');
        if (old.speed !== next.speed) fire('playbackRateDidChange', {playbackRate:next.speed}, 'ratechange');
        if (old.shuffle !== next.shuffle) fire('shuffleModeDidChange', {shuffleMode:store.shuffleMode});
        if (old.repeat !== next.repeat) fire('repeatModeDidChange', {repeatMode:appleMusic.repeatMode});
        if (!!old.mini !== !!next.mini) {
            emit(papi, next.mini ? 'miniplayer:opened' : 'miniplayer:closed');
            emit(papi, 'shell:layout_type_changed', {type:next.mini ? 'miniplayer' : immersive ? 'immersive' : 'browser'});
        }
        if (changedTrack) queueChanged();
        redraw();
    }

    class MenuItem {
        constructor(label = '', props = {}, children) {
            Object.assign(this, {label, enabled:true, type:'normal'}, props);
            if (children) this.setItems(children);
        }
        setLabel(value) { this.label = value; return this; }
        setIcon(value) { this.icon = value; return this; }
        setType(value) { this.type = value; return this; }
        setOnClick(value) { this.onClick = value; return this; }
        setChecked(value) { this.checked = value; return this; }
        setEnabled(value) { this.enabled = value; return this; }
        setItems(items) { this.children = items.filter(Boolean); return this; }
        addItem(item) { if (item) (this.children ||= []).push(item); return this; }
    }
    class Seperator extends MenuItem {
        constructor() { super('', {type:'separator'}); }
    }
    class Menu {
        constructor(items = []) {
            this.items = [];
            if (typeof items === 'function') this.itemsFunction = items;
            else this.setItems(items);
        }
        setItems(items) { this.items = items.filter(Boolean); return this; }
        addItem(item) { if (item) this.items.push(item); return this; }
        show(event) {
            event?.preventDefault();
            this.x = event?.clientX ?? 0;
            this.y = event?.clientY ?? 0;
            const dialog = create('dialog');
            dialog.className = 'pear-dialog pear-menu';
            const draw = (list, items) => {
                for (const option of items.filter(Boolean)) {
                    if (option.type === 'separator') { list.append(create('hr')); continue; }
                    if (option.children?.length && option.enabled !== false) {
                        const group = create('details');
                        group.append(create('summary', option.label));
                        draw(group, option.children);
                        list.append(group);
                        continue;
                    }
                    const node = button(option.label, () => { dialog.close(); return option.onClick?.(); });
                    node.disabled = option.enabled === false;
                    if (option.checked != null) {
                        node.setAttribute('role','menuitemcheckbox');
                        node.setAttribute('aria-checked', String(!!option.checked));
                        node.textContent = (option.checked ? '✓  ' : '○  ') + option.label;
                    }
                    if (option.toolTip) node.title = option.toolTip;
                    if (option.sublabel) node.append(create('small', ' · ' + option.sublabel));
                    list.append(node);
                }
            };
            draw(dialog, [...(this.itemsFunction?.() || []), ...this.items]);
            dialog.append(button('Close', () => dialog.close()));
            dialog.addEventListener('close', () => dialog.remove(), {once:true});
            document.body.append(dialog);
            dialog.showModal();
        }
    }
    const contextAPI = {
        Menu, MenuItem, Seperator,
        createMenuItem:(...args) => new MenuItem(...args),
        actionItem:(label,onClick,props) => new MenuItem(label, {...props,onClick}),
        toggleItem:(label,checked,onClick,props) => new MenuItem(label, {...props,onClick,checked}),
        menuSeperator:() => new Seperator(),
        cascadeItem:(label,items,props) => new MenuItem(label,props,items),
        createMenu:fn => new Menu(fn(contextAPI))
    };
    function useContextMenu(menu, {elementRef = {}} = {}) {
        const showContextMenu = event => menu.show(event);
        let bound;
        function setElementRef(element) {
            bound?.removeEventListener('contextmenu', showContextMenu);
            elementRef.value = bound = element;
            bound?.addEventListener('contextmenu', showContextMenu);
        }
        setElementRef(elementRef.value);
        return {elementRef, setElementRef, showContextMenu, menu};
    }
    // Only numeric, single-resource reads go through the optional host
    // permission. No URLs, query strings or request options reach Firefox.
    const catalog = input.state?.catalog === true, pendingReads = new Map();
    let requestKey = 0;
    async function v3(path, args, opts, apiType = 'music') {
        const route = typeof path === 'string' && /^\/v1\/catalog\/(?:[a-z]{2}|\{storefront\}|\$STOREFRONT)\/(albums|artists|songs)\/([1-9]\d{0,19})(\/albums)?$/.exec(path);
        const list = route && route[1] === 'artists' && !!route[3];
        if (!route || (route[3] && !list) || !catalog || pendingReads.size || apiType !== 'music' ||
            (args && Object.keys(args).some(key => !list || key !== 'extend')) || (opts && Object.keys(opts).length))
            throw new Error('Requires catalog access and a supported Apple Music item.');
        const key = ++requestKey, id = route[2], kind = list ? 'artistAlbums' : route[1];
        return new Promise((resolve, reject) => {
            const timer = setTimeout(() => {
                pendingReads.delete(key);
                reject(new Error('Catalog lookup timed out.'));
            }, 9000);
            pendingReads.set(key, row => {
                clearTimeout(timer);
                if (list && Array.isArray(row) && row.length <= 25 && row.every(r => r?.type === 'albums'))
                    resolve({data:{data:row}});
                else if (!list && row?.id === id && row.type === kind) resolve({data:{data:[row]}});
                else reject(new Error('Catalog item unavailable.'));
            });
            send({type:'catalog', key, id, kind});
        });
    }
    async function v3Turbo(...args) { return (await v3(...args)).data.data; }
    music.api = {music:v3};
    Object.defineProperty(music, 'storefrontId', {get: () => state.market || 'us'});
    const notification = value => notice(value?.message ?? value?.title ?? value);
    function setCustomShell(tag) {
        if (!tag) return router.back();
        view(element(tag), true);
    }
    function configPath(key) {
        const path = Array.isArray(key) ? [...key] : String(key).split('.');
        if (path.length > 12 || path.some(k => !k || ['__proto__','prototype','constructor'].includes(k))) return [];
        return path;
    }
    function getValue(key) {
        const path = configPath(key);
        return path.length ? path.reduce((obj,k) => obj && Object.hasOwn(obj,k) ? obj[k] : undefined,config) : undefined;
    }
    function setValue(key,value) {
        const path = configPath(key);
        if (path[0] !== 'plugins' || path[1] !== input.id) return unavailable();
        const last = path.pop(), parent = getValue(path);
        if (!parent || typeof parent !== 'object') return unavailable();
        parent[last] = value;
        changed();
    }
    window.CiderApp = {
        config:{getRef:() => config, getValue, setValue, saveConfig}, pluginRouter:router, router, player:music,
        musicKitStore:store, appleMusicStore:store, appState:{}, amURL:{openAppleMusicURL:playUrl},
        dialogs:{settings:() => view(element(plugin.SettingsElement))},
        v3, v3Turbo
    };
    window.__PLUGINSYS__ = {
        Components:components, Stores:{appleMusicStore:store}, PAPIInstance:papi, ExternalMessages:messages,
        Functions:{interact:resource => playId(resource?.id)},
        Quasar:{Dialog:{create:dialogAPI.createAlertOptions}}, Dialog:dialogAPI,
        Notifications:{notify:notification, notifyPersistent:notification},
        MK:music, App:{RenderComponent:renderComponent, Components:[...new Set(Object.values(elements))], setCustomShell,
            vue:{h:(component,props,children) => ({component,props,children}), render:(node,root) => {
                renderers.delete(root);
                if (!node) return root.replaceChildren();
                if (typeof node.component !== 'string') return unavailable();
                if (Object.values(elements).includes(node.component)) return renderComponent({...node,element:root});
                const child = element(node.component,node.props);
                if (typeof node.children === 'string') child.textContent = node.children;
                root.replaceChildren(child);
            }}},
        ContextMenu:contextAPI, Composables:{useContextMenu}
    };

    // Most distributed bundles contain PluginKit already. Plain JS modules
    // can also import its supported helpers without resolving npm packages.
    function definePluginContext(options) {
        const customElementName = name => (options.ce_prefix || options.identifier) + '-' + name;
        return {
            customElementName, plugin:{...options, pluginKitVersion:4}, useCPlugin:() => options,
            goToPage:async ({name}) => router.push('/ugc/plugins/ce/' + customElementName(name)),
            getBundledAssetURL:path => {
                const key = pathFor(path);
                return !key ? '' : input.files[key] || key;
            },
            setupConfig(defaults) {
                settings = observeSettings(mergeSettings(defaults, unref(settings)));
                return {__v_isRef:true, get value() { return settings; }, set value(data) { settings = observeSettings(data); changed(); }};
            }
        };
    }
    const subscriptions = new WeakMap();
    function subscribeEvent(name, handler, opts) {
        if (!subscriptions.has(handler)) subscriptions.set(handler, new Set());
        const entries = subscriptions.get(handler);
        const remove = () => {
            papi.removeEventListener(name, listener, opts);
            entries.delete(remove);
        };
        remove.event = name;
        const listener = event => {
            if (opts?.once) remove();
            handler(event.detail);
        };
        entries.add(remove);
        papi.addEventListener(name, listener, opts);
        return remove;
    }
    function unsubscribeEvent(name, handler) {
        for (const remove of subscriptions.get(handler) || []) if (remove.event === name) remove();
    }
    function registration(group) {
        return item => {
            const entry = group.addMenuItem(item);
            return () => group.removeMenuItem(entry);
        };
    }
    function createModal(opts = {}) {
        const dialogElement = create('dialog');
        if (opts.element) dialogElement.append(opts.element);
        if (!opts.noDefaultClass) dialogElement.classList.add('plugin-base-modal');
        for (const name of opts.className || []) dialogElement.classList.add(name);
        if (opts.escClose === false) dialogElement.addEventListener('cancel', e => e.preventDefault());
        dialogElement.addEventListener('close', () => { if (!dialogElement.open) dialogElement.remove(); });
        return {
            dialogElement, addClass: name => dialogElement.classList.add(name),
            openDialog() { document.body.append(dialogElement); dialogElement.showModal(); },
            closeDialog() { dialogElement.close(); dialogElement.remove(); }
        };
    }
    const sdk = window.pearPluginKit = {
        definePluginContext, saveConfig, createModal, AppleMusic:appleMusic, useMusicKit:() => music,
        useRouter:() => router, useCider:() => window.CiderApp, useCiderAudio:() => audio,
        getURLParam:name => query.get(name), DialogAPI:dialogAPI, ...dialogAPI,
        ContextMenuAPI:contextAPI, useContextMenu, ExternalMessages:messages,
        SpatialPreset:class {}, CARPreset:class {}, COCPreset:class {},
        addCustomButton:components.CustomButtons.addCustomButton,
        addMainMenuEntry:registration(components.MainMenu),
        addImmersiveMenuEntry:registration(components.ImmersiveMenu),
        addMediaItemContextMenuEntry:registration(components.MediaItemContextMenu),
        addImmersiveLayout:components.ImmersiveLayouts.addLayout,
        removeImmersiveLayout:components.ImmersiveLayouts.removeLayout, removeImmersiveLayoutById:removeLayoutByIdentifier,
        addImmersiveBackground:components.ImmersiveBackgrounds.addBackground,
        removeImmersiveBackground:components.ImmersiveBackgrounds.removeBackground,
        subscribeEvent, subscribeEventOnce:(event, cb) => subscribeEvent(event, cb, {once:true}),
        unsubscribeEvent, v3, v3Turbo,
        useMessageListener(name, listener, opts) {
            messages.addEventListener(name, listener, opts);
            return () => messages.removeEventListener(name, listener, opts);
        }
    };
    const exports = Object.keys(sdk).join(',');
    const imports = {'@ciderapp/pluginkit': 'data:text/javascript;charset=utf-8,' +
        encodeURIComponent('export const {' + exports + '} = window.pearPluginKit;')};
    for (const [name, path] of Object.entries(input.modules || {}))
        if (Object.hasOwn(input.files, path)) imports[name] = input.files[path];
    const map = create('script', JSON.stringify({imports}));
    map.type = 'importmap';
    document.head.append(map);

    window.addEventListener('message', event => {
        if (event.source !== parent) return;
        const msg = event.data;
        if (msg?.type === 'run' && Number.isInteger(msg.index)) commands[msg.index]?.run();
        if (msg?.type === 'state' && msg.state) update(msg.state);
        if (msg?.type === 'catalog' && pendingReads.has(msg.key)) {
            const resolve = pendingReads.get(msg.key);
            pendingReads.delete(msg.key);
            resolve(msg.row);
        }
        if (msg?.type === 'queue' && Array.isArray(msg.songs)) {
            upcoming = msg.songs;
            queued = queueItems();
            queueChanged();
            redraw();
        }
        if (msg?.type === 'spectrum' && Array.isArray(msg.bins)) bins = msg.bins;
    });
    const entry = input.files[input.main];
    const mod = await import(entry);
    plugin = mod.default ?? mod.plugin;
    if (plugin?.plugin && !plugin.setup) plugin = plugin.plugin;
    if (!plugin || typeof plugin.setup !== 'function' || plugin.identifier !== input.id)
        throw new Error('Invalid PluginKit entry');
    // Marketplace builds often own their registration and can assign
    // another prefix during setup. Registering first would reuse either a
    // tag or a constructor, which WebKit correctly rejects.
    await plugin.setup();
    const prefix = (plugin.ce_prefix || input.id) + '-';
    for (const [name, constructor] of Object.entries(plugin.CustomElements || {})) {
        if (!(constructor?.prototype instanceof HTMLElement)) continue;
        const tag = name.startsWith(prefix) ? name : prefix + name;
        if (customElements.get(tag) || customElements.getName?.(constructor)) continue;
        try { customElements.define(tag, constructor); }
        catch (error) {
            // Older WebKit has no getName() for an existing alias.
            if (error.name !== 'NotSupportedError') throw error;
        }
    }
    emit(papi, 'app:ready');
    // Cider PluginKit 4.1.0 host hooks & preload bridges.
    const v4Hooks = {
        listeners: new Map(),
        on(name, cb) {
            if (typeof cb !== 'function') return () => {};
            if (!this.listeners.has(name)) this.listeners.set(name, new Set());
            this.listeners.get(name).add(cb);
            return () => this.listeners.get(name)?.delete(cb);
        },
        emit(name, payload) {
            const set = this.listeners.get(name);
            if (!set) return;
            for (const cb of [...set]) { try { cb(payload); } catch {} }
        }
    };
    const v4Events = ['playback:state', 'playback:track', 'playback:time',
                      'lyrics:update', 'theme:change', 'rpc:request', 'settings:get'];
    sdk.hooks = Object.freeze({
        events: v4Events,
        on: (name, cb) => v4Events.includes(name) ? v4Hooks.on(name, cb) : () => {},
        emit: (name, payload) => { if (v4Events.includes(name)) v4Hooks.emit(name, payload); }
    });
    window.CiderApp = Object.assign(window.CiderApp || {}, {
        handleProtocolURL(url) {
            v4Hooks.emit('rpc:request', {type: 'protocol-url', url: String(url || '')});
        },
        dialogs: Object.assign(window.CiderApp?.dialogs || {}, {
            pluginInstall: async payload => {
                const source = String(payload?.url || payload?.identifier || payload?.id || '');
                const identifier = String(payload?.identifier || payload?.id || source.replace(/^(?:cider-plugin|plugin):\/\//i, '').split('/')[0] || '');
                if (source) send({type: 'install-request', source});
                v4Hooks.emit('rpc:request', {type: 'plugin-install', identifier, payload});
                return {approved: false, requiresHostConsent: true, reason: 'sandbox', identifier, payload};
            }
        }),
        RPC: {
            play: () => store.play(),
            pause: () => store.pause(),
            toggleRepeat: () => appleMusic.setRepeatState(),
            get repeatMode() { return appleMusic.repeatMode; },
            get shuffleMode() { return store.shuffleMode; },
            toggleLoved: () => action('love', current?.id || ''),
            toggleAdd: () => saveSong(current)
        },
        nativeBridgeActions: {
            togglePlayPause: () => store.playpause(),
            previous: () => store.skipToPrevious(),
            next: () => store.skipToNext(),
            stop: () => store.stop(),
            toggleShuffle: () => appleMusic.setShuffleState(),
            seekTo: t => store.seekToTime(Number(t)),
            setVolume: v => store.setVolume(Number(v))
        },
        hooks: sdk.hooks
    });
    window.addEventListener('message', event => {
        if (event.source !== parent) return;
        const msg = event.data;
        if (msg?.type === 'state' && msg.state) {
            v4Hooks.emit('playback:state', {playing: !!msg.state.playing});
            if (msg.state.song) v4Hooks.emit('playback:track', msg.state.song);
            if (typeof msg.state.position === 'number')
                v4Hooks.emit('playback:time', {position: msg.state.position, duration: msg.state.duration || 0});
        }
        if (msg?.type === 'lyrics' && msg.lines) v4Hooks.emit('lyrics:update', msg.lines);
        if (msg?.type === 'theme' && msg.theme) v4Hooks.emit('theme:change', msg.theme);
        if (msg?.type === 'rpc' && msg.request) v4Hooks.emit('rpc:request', msg.request);
        if (msg?.type === 'settings') v4Hooks.emit('settings:get', msg.settings || {});
    });
    audio.dispatchEvent('ready', audio);
    initialized = true;
    publish();
})().catch(() => parent.postMessage({type:'error',
    text:'Could not start this plugin. Use a bundled Cider plugin with supported PluginKit APIs.'}, '*'));
