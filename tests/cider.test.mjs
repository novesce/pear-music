// SPDX-License-Identifier: GPL-3.0-only
import test from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import vm from 'node:vm';

// Only synthetic, in-memory fixtures run here. This VM is a DOM test double,
// never a sandbox for user plugins. Real plugins run in the isolated worker.
const source = readFileSync(new URL('../src/Cider/host.js', import.meta.url), 'utf8');
const fixture = source.replace('await import(entry)', 'fixtureModule');
const song = {id:'127', title:'Daylight', artist:'Kei', album:'Spring', position:4,
    duration:245, volume:0.5, speed:1, playing:false, repeat:'none', shuffle:false};
class Node extends EventTarget {
    children = [];
    style = {};
    attributes = new Map();
    value = '';
    classList = {add() {}};
    constructor(localName) { super(); this.localName = localName; }
    append(...children) { this.children.push(...children); }
    replaceChildren(...children) { this.children = children; }
    click() { if (!this.disabled) this.dispatchEvent(new Event('click')); }
    setAttribute(name, value) { this.attributes.set(name, value); }
    showModal() { this.open = true; }
    close() { this.open = false; this.dispatchEvent(new Event('close')); }
    remove() { this.removed = true; }
}
const tick = () => new Promise(resolve => setImmediate(resolve));
async function start(setup, options = {}) {
    const outgoing = [], parent = {postMessage(msg, origin) {
        assert.equal(origin, '*');
        outgoing.push(JSON.parse(JSON.stringify(msg)));
    }};
    const listeners = new EventTarget(), tags = new Map();
    const context = {
        parent, navigator:{}, console, URL, URLSearchParams, EventTarget, Event, CustomEvent, Blob, setTimeout, clearTimeout, queueMicrotask,
        HTMLElement:Node,
        addEventListener: listeners.addEventListener.bind(listeners),
        document: {head:new Node('head'), body:new Node('body'), createElement:tag => new Node(tag)},
        customElements: {get:name => tags.get(name), define:(name, type) => tags.set(name, type)},
        pear:{id:'demo', name:'Demo', config:{}, state:song, main:'plugin.js',
            files:{'plugin.js':'data:text/javascript,', 'audio/space.wav':'data:audio/wav;base64,AA=='}, ...options},
        fixtureModule:{default:{identifier:'demo', setup() { return setup.call(this, context); }}}
    };
    context.window = context;
    await vm.runInNewContext(fixture, context);
    function post(data, source = parent) {
        listeners.dispatchEvent(Object.assign(new Event('message'), {data, source}));
    }
    return {context, outgoing, post, async run(index) { post({type:'run', index}); await tick(); }};
}

test('registry handles, component locations and settings are plugin scoped', async () => {
    const {context:w} = await start(() => {});
    const {MainMenu,CustomButtons} = w.__PLUGINSYS__.Components;
    const dispose = MainMenu.addMenuItem({label:'Go',onClick() {}});
    assert.equal(MainMenu.items.value.length, 1);
    dispose(); dispose();
    assert.equal(MainMenu.items.length, 0);
    const remove = CustomButtons.addCustomButton({location:'mojave/player/right',title:'Tune'});
    assert.equal(CustomButtons.getCustomButtonsByPosition('mojave/player/right')[0].title, 'Tune');
    remove();
    assert.equal(CustomButtons.buttons.value.length,0);
    const cfg = w.CiderApp.config;
    cfg.setValue('plugins.demo.enabled',true);
    assert.equal(cfg.getValue('plugins.demo.enabled'),true);
    assert.throws(() => cfg.setValue('plugins.other.enabled',true));
    assert.throws(() => cfg.setValue('plugins.demo.__proto__',true));
});

test('optional catalog bridge accepts one correlated, public item and no private routes', async () => {
    const {context:w,post,outgoing} = await start(() => {}, {state:{...song,catalog:true,market:'th',albumId:'63'}});
    const {v3,v3Turbo} = w.pearPluginKit;
    assert.equal(w.CiderApp.player.nowPlayingItem.attributes.url, 'https://music.apple.com/th/album/63?i=127');
    for (const url of ['/v1/me/storefront','/v1/catalog/th/songs/1?ids=2','https://example.org/','/v1/catalog/us/songs/00'])
        await assert.rejects(v3(url));
    await assert.rejects(v3('/v1/catalog/us/artists/1', {}, {method:'POST'}));
    const row = {type:'albums',id:'63',attributes:{upc:'123456789012'}};
    const read = v3('/v1/catalog/th/albums/63');
    assert.deepEqual(outgoing.at(-1), {type:'catalog',key:1,id:'63',kind:'albums'});
    await assert.rejects(v3('/v1/catalog/us/songs/123'));
    post({type:'catalog',key:1,row:null}, {});
    post({type:'catalog',key:1,row});
    assert.equal((await read).data.data[0], row);
    const second = v3Turbo('/v1/catalog/th/songs/127');
    post({type:'catalog',key:2,row});
    await assert.rejects(second);
    const albums = v3('/v1/catalog/$STOREFRONT/artists/1244878938/albums', {extend:'editorialNotes'});
    assert.deepEqual(outgoing.at(-1), {type:'catalog',key:3,id:'1244878938',kind:'artistAlbums'});
    post({type:'catalog',key:3,row:[row]});
    assert.equal((await albums).data.data[0],row);
    await assert.rejects(v3('/v1/catalog/us/songs/22/albums'));
    const denied = await start(() => {});
    await assert.rejects(denied.context.CiderApp.v3('/v1/catalog/th/songs/1'));
    assert.equal(denied.outgoing.length, 1);
});

test('Cider menus and typed actions register, update and dispatch by index', async () => {
    const {outgoing, run, post, context} = await start(w => {
        const {Components, Stores, PAPIInstance} = w.__PLUGINSYS__;
        const player = Stores.appleMusicStore;
        const item = {label:'Toggle', onClick: () => player.playpause()};
        PAPIInstance.addEventListener('app:ready', () => Components.MainMenu.addMenuItem(item));
        Components.MainMenu.addMenuItem(item);
        Components.ImmersiveMenu.addMenuItem(item);
        Components.MediaItemContextMenu.addMenuItem({label:'Select song', onClick: s => player.player.playItemByID(s.id)});
        Components.CustomButtons.addCustomButton({title:'Forward', onClick:() => player.skipToNext()});
    });
    assert.deepEqual(outgoing.shift(), {type:'ready', commands:[{label:'Toggle'},{label:'Select song'},{label:'Forward'}]});
    post({type:'run', index:0}, {});
    await run(-1);
    await run('0');
    assert.deepEqual(outgoing, []);
    await run(0);
    post({type:'state', state:{...song, id:'99'}});
    await run(1);
    await run(2);
    assert.deepEqual(outgoing, [
        {type:'action', action:'toggle'}, {type:'action',action:'song',value:'99'}, {type:'action',action:'next'}
    ]);
    const menu = context.__PLUGINSYS__.Components.MediaItemContextMenu;
    menu.removeMenuItem(menu.items[0]);
    await tick();
    assert.deepEqual(outgoing.at(-1).commands, [{label:'Toggle'},{label:'Forward'}]);
});

test('MusicKit events, media controls and SDK helpers follow the native state', async () => {
    let next;
    const {context, post, outgoing} = await start(w => {
        w.MusicKit.getInstance().addEventListener('nowPlayingItemDidChange', e => { next = e.item; });
    });
    post({type:'state', state:{...song, id:'444', title:'Nightfall', playing:true, position:16}});
    assert.equal(next.attributes.name, 'Nightfall');
    assert.equal(next.attributes.durationInMillis, 245000);
    const {AppleMusic} = context.pearPluginKit;
    const audio = context.__PLUGINSYS__.Stores.appleMusicStore.audioElement;
    assert.equal(audio.currentTime, 16);
    assert.equal(audio.paused, false);
    audio.currentTime = 9;
    audio.volume = .3;
    audio.volume = 4;
    audio.playbackRate = .9;
    AppleMusic.setShuffleState();
    AppleMusic.setRepeatState();
    AppleMusic.playItemByHref({href:'https://music.apple.com/th/album/a/34?i=65'});
    assert.throws(() => AppleMusic.playItemByHref({href:'https://example.org/us/song/22'}));
    assert.throws(() => AppleMusic.playItemById({type:'albums', id:'44'}));
    assert.deepEqual(outgoing.slice(1).map(o => [o.action,o.value]),
        [['seek',9],['volume',.3],['speed',.9],['shuffle',true],['repeat','one'],['song','65']]);
    assert.equal(context.document.head.children.at(-1).type, 'importmap');
});

test('clipboard supports text results only, including promises of blobs', async () => {
    const {context:w, outgoing} = await start(() => {});
    const clip = w.navigator.clipboard;
    assert.equal(clip.readText, undefined);
    await clip.write([new w.ClipboardItem({'text/plain':Promise.resolve(new Blob(['Example text']))})]);
    assert.deepEqual(outgoing.at(-1), {type:'action', action:'copy', value:'Example text'});
    await assert.rejects(clip.write([new w.ClipboardItem({'image/jpeg':new Blob()})]));
    await assert.rejects(clip.writeText('x'.repeat(4097)));
    assert.equal(outgoing.length, 2);
});

test('only packaged WAV presets reach the host and the analyser requests a read-only spectrum', async () => {
    const {context, post, run, outgoing} = await start(w => {
        const audio = w.CiderAudio;
        audio.subscribe('ready', () => audio.store.spatialPresets.push(
            {name:'Space', file:'null/plugins/demo/./audio/space.wav'},
            {name:'Elsewhere', file:'https://example.org/foreign.wav'},
            {name:'Script', file:'plugin.js'}
        ));
    });
    assert.deepEqual(outgoing[0].commands, [{label:'Space'}]);
    await run(0);
    assert.deepEqual(outgoing[1], {type:'action', action:'preset', value:'audio/space.wav'});
    const analyser = context.CiderAudio.context.createAnalyser();
    assert.deepEqual(outgoing[2], {type:'spectrum',value:true});
    post({type:'spectrum', bins:Array(28).fill(95)});
    const bytes = new Uint8Array(analyser.frequencyBinCount);
    analyser.getByteFrequencyData(bytes);
    assert.equal(bytes[16],95);
    await tick();
    assert.equal(outgoing.at(-1).commands[0].label, 'Now Playing');
    await run(0);
    assert.equal(outgoing.at(-1).type, 'show');
});

test('raw immersive HTML tags follow timed lyrics and release stale views', async () => {
    const lyrics = [{time:1,text:'First'}, {time:3,text:'Second'}, {time:10,text:'Last'}];
    const {context, post} = await start(() => {}, {state:{...song, lyrics}});
    const Lyrics = context.customElements.get('cider-immersive-lyric-view');
    const root = new Lyrics();
    root.isConnected = true;
    root.connectedCallback();
    const visible = () => root.children[0].children.map(line => line.textContent);
    assert.deepEqual(visible(), ['Second', 'Last']);
    post({type:'state',state:{...song, lyrics, position:10}});
    assert.deepEqual(visible(), ['Last']);
    root.disconnectedCallback();
    post({type:'state',state:{...song, lyrics, position:1}});
    assert.deepEqual(visible(), ['Last']);
    root.connectedCallback();
    assert.deepEqual(visible(), ['First', 'Second', 'Last']);
});

test('custom settings, routing and immersive layouts open only on request', async () => {
    const {context:w, outgoing, run} = await start(function(w) {
        w.customElements.define('demo-page', class {});
        this.SettingsElement = 'demo-page';
        w.pearPluginKit.addImmersiveLayout({name:'Room', component:'demo-page', identifier:'room'});
    });
    assert.deepEqual(outgoing, [{type:'ready', commands:[{label:'Room'},{label:'Settings'}]}]);
    await run(0);
    assert.equal(outgoing.at(-1).type, 'show');
    assert.equal(w.document.body.children[1].children[0].localName, 'demo-page');
    await run(1);
    w.CiderApp.pluginRouter.push('/ugc/plugins/ce/demo-page');
    assert.throws(() => w.CiderApp.pluginRouter.push('https://example.org'));
    const cfg = w.pearPluginKit.definePluginContext({identifier:'demo'}).setupConfig({x:1});
    cfg.value.x = 2;
    w.localStorage.setItem('key','private');
    w.CiderApp.config.saveConfig();
    assert.deepEqual(outgoing.at(-1), {type:'config', value:{settings:{x:2},storage:{key:'private'}}});
});

test('invalid or incompatible bundles give a visible explanation', async () => {
    const bad = await start(() => {}, {id:'other'});
    assert.equal(bad.outgoing[0].type, 'error');
    const empty = await start(() => {});
    assert.match(empty.outgoing[0].commands[0].label, /compatibility/i);
    await empty.run(0);
    assert.equal(empty.outgoing[1].type,'show');
});

test('the opt-in queue distinguishes duplicate songs and refreshes independently of the player clock', async () => {
    const first = {...song, key:'a'.repeat(32)};
    const second = {...song, key:'b'.repeat(32)};
    const {context:w, post, outgoing} = await start(() => {}, {state:{...song, queue:[first, second]}});
    const music = w.MusicKit.getInstance();
    const queue = music.queue;
    const Queue = w.customElements.get('cider-amqueue');
    const root = new Queue();
    root.isConnected = true;
    root.connectedCallback();
    assert.equal(root.children.length, 3);
    assert.equal(queue.position, 0);
    assert.equal(queue.length, 3);
    assert.equal(queue.nextPlayableItem.attributes.name, 'Daylight');
    assert.equal(queue.nextPlayableItem.key, undefined);
    assert.throws(() => music.changeToMediaAtIndex(-1));
    assert.throws(() => music.changeToMediaAtIndex(3));
    music.changeToMediaAtIndex(2);
    root.children[1].click();
    assert.deepEqual(outgoing.slice(1), [
        {type:'action',action:'queued',value:second.key},
        {type:'action',action:'queued',value:first.key}
    ]);
    const updates = [];
    music.addEventListener(w.MusicKit.Events.queueItemsDidChange, e => updates.push(e.items.length));
    post({type:'queue',songs:[]}, {});
    post({type:'state',state:{...song,position:5}});
    assert.deepEqual(updates, []);
    assert.equal(root.children.length, 3);
    post({type:'queue', songs:[]});
    assert.deepEqual(updates, [1]);
    assert.equal(queue.nextPlayableItem, null);
    assert.match(root.children[1].textContent, /No catalog songs/);
    post({type:'state',state:{title:'', id:'',playing:false}});
    assert.equal(queue.position, -1);
    post({type:'queue', songs:[first]});
    music.changeToMediaAtIndex(0);
    assert.equal(outgoing.at(-1).value, first.key);
});

test('documented custom tags and renderComponent route object props and playback controls', async () => {
    const {context:w, post, outgoing} = await start(() => {});
    const Queue = w.customElements.get('cider-amqueue');
    const panel = new Queue();
    panel.connectedCallback();
    assert.match(panel.children[1].textContent, /Enable queue sharing/);
    const controls = ['amprev-action','amplay-action','amnext-action','amshuffle-action','amrepeat-action'];
    for (const key of controls) {
        const Control = w.customElements.get('cider-' + key);
        const button = new Control();
        button.connectedCallback();
        button.children[0].click();
    }
    assert.deepEqual(outgoing.slice(1).map(o => o.action), ['previous','toggle','next','shuffle','repeat']);
    const item = w.pearPluginKit.AppleMusic.nowPlayingItem;
    const Grid = w.customElements.get('cider-media-item-grid');
    const grid = new Grid();
    grid.items = [item];
    grid.isConnected = true;
    grid.connectedCallback();
    grid.children[0].children[0].click();
    assert.equal(outgoing.at(-1).value, '127');
    grid.items = [item, {type:'albums',id:'1',attributes:{name:'Album'}}];
    assert.equal(grid.children[0].children.length, 2);
    assert.equal(grid.children[0].children[1].disabled,true);
    const root = new Node('div');
    root.isConnected = true;
    const view = w.__PLUGINSYS__.App.RenderComponent({component:'ListItemScroller', element:root, props:{title:'Songs',items:[item]}});
    assert.equal(root.children[0].textContent, 'Songs');
    root.children[1].children[0].click();
    assert.equal(outgoing.at(-1).action, 'song');
    view.unmount();
    assert.equal(root.children.length, 0);
    const Bar = w.customElements.get('cider-amprogress-widget');
    const bar = new Bar();
    bar.isConnected = true;
    bar.connectedCallback();
    post({type:'state',state:{...song,position:9}});
    assert.equal(bar.children[0].value, 9);
    bar.children[0].value = 12;
    bar.children[0].dispatchEvent(new Event('change'));
    assert.deepEqual(outgoing.at(-1),{type:'action',action:'seek',value:12});
});

test('PluginKit handles manual event cleanup, mini-player state, route query and history', async () => {
    const {context:w, post} = await start(() => {});
    const sdk = w.pearPluginKit;
    const calls = [];
    const layout = ({type}) => calls.push(type);
    sdk.subscribeEvent('shell:layout_type_changed',layout);
    sdk.subscribeEventOnce('miniplayer:opened', () => calls.push('open'));
    const off = sdk.subscribeEvent('miniplayer:closed', () => calls.push('close'));
    post({type:'state',state:{...song,mini:true}});
    post({type:'state',state:{...song,mini:false}});
    sdk.unsubscribeEvent('shell:layout_type_changed', layout);
    off();
    post({type:'state',state:{...song,mini:true}});
    post({type:'state',state:{...song,mini:false}});
    assert.deepEqual(calls,['open','miniplayer','close','browser']);
    const router = sdk.useRouter();
    router.push('/ugc/plugins/ce/cider-amtime?name=one%20two');
    assert.equal(sdk.getURLParam('name'), 'one two');
    router.push({path:'/ugc/plugins/ce/cider-amqueue',query:{name:2,mode:false}});
    assert.equal(sdk.getURLParam('name'), '2');
    assert.equal(sdk.getURLParam('mode'), 'false');
    router.back();
    assert.equal(sdk.getURLParam('name'), 'one two');
    assert.equal(sdk.getURLParam('mode'), null);
    await assert.rejects(sdk.v3Turbo('/v1/me/library'));
});

test('plain plugin settings merge nested defaults and save nested changes and deletions', async () => {
    const {context:w, outgoing} = await start(() => {}, {config:{settings:{theme:{size:12}, disabled:true}}});
    const sdk = w.pearPluginKit;
    const cfg = sdk.definePluginContext({identifier:'demo'}).setupConfig({theme:{size:18,color:'pink'},list:[]});
    assert.equal(cfg.value.theme.size, 12);
    assert.equal(cfg.value.theme.color, 'pink');
    cfg.value.theme.size = 14;
    cfg.value.list.push('saved');
    delete cfg.value.disabled;
    await new Promise(resolve => setTimeout(resolve,200));
    assert.deepEqual(outgoing.at(-1),{type:'config',value:{settings:{theme:{size:14,color:'pink'}, list:['saved']},storage:{}}});
    cfg.value = {nested:[{size:2}]};
    cfg.value.nested[0].size++;
    await sdk.saveConfig();
    assert.deepEqual(outgoing.at(-1).value.settings,{nested:[{size:3}]});
});

test('chained context menu builders filter options and rebind right-click targets', async () => {
    const {context:w} = await start(() => {});
    const {ContextMenuAPI:api, useContextMenu} = w.pearPluginKit;
    const calls = [];
    const active = new api.MenuItem().setLabel('Toggle').setChecked(true).setOnClick(() => calls.push('toggle'));
    const menu = api.createMenu(({cascadeItem}) => () => [
        false, active, cascadeItem('More', [false, api.actionItem('Nested', () => calls.push('nested'))])
    ]);
    menu.addItem(api.menuSeperator()).addItem(api.actionItem('Disabled', () => calls.push('disabled')).setEnabled(false));
    const first = new Node('div'), second = new Node('div');
    const binding = useContextMenu(menu, {elementRef:{value:first}});
    binding.setElementRef(second);
    first.dispatchEvent(new Event('contextmenu'));
    assert.equal(w.document.body.children.length,2);
    const event = new Event('contextmenu',{cancelable:true});
    second.dispatchEvent(event);
    assert.equal(event.defaultPrevented, true);
    const dialog = w.document.body.children.at(-1);
    assert.equal(dialog.open,true);
    assert.equal(dialog.children[0].attributes.get('aria-checked'),'true');
    dialog.children[3].click();
    assert.deepEqual(calls,[]);
    dialog.children[1].children[1].click();
    assert.deepEqual(calls,['nested']);
    assert.equal(dialog.removed,true);
    active.setChecked(false);
    binding.showContextMenu(event);
    const updated = w.document.body.children.at(-1);
    assert.equal(updated.children[0].attributes.get('aria-checked'),'false');
    updated.children[0].click();
    assert.deepEqual(calls,['nested','toggle']);
});

test('dialog helpers respect prompt length bounds, confirmation options and Escape policy', async () => {
    const {context:w} = await start(() => {});
    const sdk = w.pearPluginKit;
    const result = sdk.createPrompt('Choose a name', 'Name', {minLength:2,maxLength:4});
    const dialog = w.document.body.children.at(-1);
    const [,,field,,ok] = dialog.children;
    for (const value of ['', 'x', 'abcde', 'good']) {
        field.value = value;
        field.dispatchEvent(new Event('input'));
        assert.equal(ok.disabled, value !== 'good');
    }
    ok.click();
    assert.equal(await result, 'good');
    const confirm = sdk.DialogAPI.createConfirm('Continue?', null, {showCancel:false,okLabel:'Proceed'});
    const confirmDialog = w.document.body.children.at(-1);
    assert.equal(confirmDialog.children.length, 2);
    assert.equal(confirmDialog.children[1].textContent,'Proceed');
    confirmDialog.children[1].click();
    assert.equal(await confirm,true);
    const modal = sdk.createModal({escClose:false});
    modal.openDialog();
    const cancel = new Event('cancel',{cancelable:true});
    modal.dialogElement.dispatchEvent(cancel);
    assert.equal(cancel.defaultPrevented,true);
    modal.closeDialog();
    assert.equal(modal.dialogElement.removed,true);
});

test('PluginKit showcase shelves and immersive drawer work with both component routes', async () => {
    const {context:w, outgoing, post} = await start(() => {});
    const item = w.pearPluginKit.AppleMusic.nowPlayingItem;
    const mount = (component, props={}) => {
        const root = new Node('div');
        root.isConnected = true;
        w.__PLUGINSYS__.App.RenderComponent({component,element:root,props});
        return root;
    };
    const stack = mount('PowerSwooshScroller',{title:'Songs',chunkSize:2,items:[item,{type:'albums',id:'5'}]});
    const shelf = stack.children[1];
    assert.equal(shelf.style.gridTemplateRows,'repeat(2,auto)');
    shelf.children[0].click();
    assert.deepEqual(outgoing.at(-1),{type:'action',action:'song',value:song.id});
    assert.equal(shelf.children[1].disabled,true);
    const drawer = mount('ImmersiveDrawerContent');
    const [,tabs,content] = drawer.children;
    assert.equal(content.children[0].localName,'cider-immersive-lyric-view');
    tabs.children[1].click();
    assert.equal(content.children[0].localName,'cider-amqueue');
    assert.equal(tabs.children[1].attributes.get('aria-pressed'),'true');

    const Badge = w.customElements.get('cider-live-badge');
    const badge = new Badge();
    badge.isConnected = true;
    badge.connectedCallback();
    assert.equal(badge.children[0].hidden,true);
    const blur = mount('ArtworkBlurMap',{image:{src:'https://example.invalid/remote.png'},bpm:120});
    const image = blur.children[0].children[0];
    assert.equal(image.src,undefined);
    assert.equal(image.style.animationDuration,'8s');
    const artwork = 'data:image/png;base64,AA==';
    post({type:'state',state:{...song,live:true,artwork}});
    assert.equal(badge.children[0].hidden,false);
    assert.equal(image.src,artwork);
    const collage = mount('ArtworkCollection',{items:[item,{attributes:{artwork:{url:artwork}}}]});
    assert.equal(collage.children[0].children.length,1);
    assert.equal(collage.children[0].children[0].src,artwork);
});

test('library controls request confirmation only for the current catalog song', async () => {
    const {context:w, outgoing, post} = await start(() => {});
    const item = w.pearPluginKit.AppleMusic.nowPlayingItem;
    const Save = w.customElements.get('cider-add-to-library-button');
    const host = new Save();
    host.item = item;
    host.isConnected = true;
    host.connectedCallback();
    const save = host.children[0];
    save.click();
    assert.deepEqual(outgoing.pop(),{type:'action',action:'save',value:'127'});
    const more = new (w.customElements.get('cider-more-btn'))();
    more.connectedCallback();
    more.children[0].click();
    const menu = w.document.body.children.at(-1);
    assert.equal(menu.children[1].textContent,'Add to library…');
    post({type:'state',state:{...song,id:'99'}});
    assert.equal(save.disabled,true);
    menu.children[1].click();
    save.click();
    host.item = {type:'albums',id:'99'};
    assert.equal(host.children[0].disabled,true);
    host.item = {type:'songs',id:'99'};
    assert.equal(host.children[0].disabled,false);
    post({type:'state',state:{...song,id:'',title:''}});
    assert.equal(host.children[0].disabled,true);
    assert.equal(outgoing.some(m => m.action === 'save'),false);
});

test('modal events, page tabs, form values and icon labels use local DOM controls', async () => {
    const {context:w} = await start(() => {});
    function mount(tag,props) {
        const item = new (w.customElements.get('cider-'+tag))();
        Object.assign(item,props);
        item.connectedCallback();
        return item;
    }
    const bar = mount('modal-title-bar',{title:'Title',backBtn:true});
    const events = [];
    for (const event of ['back-pressed','close-pressed']) bar.addEventListener(event,e=>events.push(e.type));
    bar.children[0].click();
    bar.children[2].click();
    assert.deepEqual(events,['back-pressed','close-pressed']);
    const stack = mount('page-stack-container',{items:[{title:'A',text:'One'},{title:'B',text:'Two'}]});
    const [first,second,tabs] = stack.children;
    assert.equal(second.hidden,true);
    tabs.children[1].click();
    assert.equal(first.hidden,true);
    assert.equal(second.hidden,false);
    const input = mount('cinput',{modelValue:'hello'});
    // The generic test node gives all elements an own input value. A real
    // custom element inherits the bridge's value getter instead.
    delete input.value;
    let text;
    input.addEventListener('update:modelValue',event => { text=event.detail; });
    input.children[0].value = 'new';
    input.children[0].dispatchEvent(new Event('input'));
    assert.equal(text,'new');
    assert.equal(input.value,'new');
    const icon = mount('svgicon',{name:'<svg onload="alert(1)"></svg>'});
    assert.equal(icon.children[0].textContent,icon.name);
    assert.equal(icon.children[0].children.length,0);
});

test('unknown component names report unavailable instead of substituting track metadata', async () => {
    const {context:w} = await start(() => {});
    const root = new Node('div');
    w.__PLUGINSYS__.App.RenderComponent({component:'NotRegistered',element:root});
    assert.match(root.children[0].textContent,/unavailable/);
});

function pluginControl(w, tag, props = {}) {
    const control = new (w.customElements.get('cider-'+tag))();
    Object.assign(control, props);
    control.isConnected = true;
    control.connectedCallback();
    return control;
}

test('window controls and panel buttons send only their fixed commands for eligible songs', async () => {
    const {context:w, outgoing, post} = await start(() => {});
    const item = w.pearPluginKit.AppleMusic.nowPlayingItem;
    const bar = pluginControl(w,'win-title-bar',{title:'Window'});
    const playlist = pluginControl(w,'add-to-playlist-button',{item});
    for (const resource of [null,{type:'albums',id:song.id},{type:'songs',id:'128'}])
        assert.equal(pluginControl(w,'add-to-playlist-button',{item:resource}).children[0].disabled,true);
    outgoing.length=0;
    for (const child of bar.children.slice(1)) child.click();
    for (const tag of ['airplay-button','ameq','mini-player-button']) pluginControl(w,tag).children[0].click();
    playlist.children[0].click();
    post({type:'state',state:{...song,id:'128'}});
    assert.equal(playlist.children[0].disabled,true);
    playlist.children[0].click();
    assert.deepEqual(outgoing,[
        ...['minimize','maximize','hide'].map(action=>({type:'window',action})),
        ...['airplay','studio','mini','playlist'].map(value=>({type:'action',action:'panel',value}))
    ]);
});

test('plugin commands filter locally, navigation restores queries and tabs select by value',async () => {
    const calls=[];
    const {context:w, outgoing} = await start(w=>{
        for (const label of ['Slow down','Next song'])
            w.pearPluginKit.addMainMenuEntry({label,onClick:()=>calls.push(label)});
    });
    const search = pluginControl(w,'command-center');
    const [field, results] = search.children;
    assert.equal(results.children.length,2);
    field.value='NEXT';
    field.dispatchEvent(new Event('input'));
    assert.equal(results.children.length,1);
    results.children[0].click();
    await tick();
    assert.deepEqual(calls,['Next song']);
    assert.equal(outgoing.length,1);
    const sdk = w.pearPluginKit, route = sdk.useRouter();
    route.push('/ugc/plugins/ce/cider-amtime?item=one');
    route.push('/ugc/plugins/ce/cider-amqueue?item=two');
    route.back();
    assert.equal(sdk.getURLParam('item'),'one');
    pluginControl(w,'forward-nav-button').children[0].click();
    assert.equal(sdk.getURLParam('item'),'two');
    route.back();
    route.push('/ugc/plugins/ce/cider-amtime?item=three');
    route.forward();
    assert.equal(sdk.getURLParam('item'),'three');
    const tabs = pluginControl(w,'am-tabs-small',{tabs:[{label:'Songs',value:'songs'},{label:'Lyrics',value:'lyrics'}]});
    let selected;
    tabs.addEventListener('change',event=>{ selected = event.detail; });
    tabs.children[1].click();
    assert.equal(selected,'lyrics');
    assert.equal(tabs.children[1].attributes.get('aria-pressed'),'true');
});

test('lyric controls follow cue timing and adaptive backgrounds use embedded covers only', async () => {
    const {context:w,post} = await start(()=>{});
    const dots = pluginControl(w,'lyric-dots');
    const word = pluginControl(w,'lyric-word',{word:{text:'Daylight',begin:3,end:5}});
    const line = pluginControl(w,'lyric-line');
    const bg = pluginControl(w,'adaptive-color-background',{image:'https://example.invalid/blocked'});
    const img = bg.children[0].children[0];
    assert.equal(img.src,undefined);
    assert.equal(word.children[0].attributes.get('aria-current'),'true');
    const lyrics=[{time:1,text:'First'},{time:6,text:'Next'}];
    post({type:'state',state:{...song,lyrics,artwork:'data:image/webp;base64,AA=='}});
    assert.equal(img.src,'data:image/webp;base64,AA==');
    assert.equal(line.children[0].textContent,'First');
    assert.equal(dots.children[0].textContent,'● ●');
    post({type:'state',state:{...song,lyrics,position:6}});
    assert.equal(word.children[0].attributes.get('aria-current'),'false');
    assert.equal(line.children[0].textContent,'Next');
    assert.equal(dots.children[0].hidden,true);
});
