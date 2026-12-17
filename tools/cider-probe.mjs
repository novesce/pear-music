// SPDX-License-Identifier: GPL-3.0-only
// Exercise only the trusted bridge in this checkout. The VM is a DOM test
// double, never a sandbox. No paths, source or data from a scan enter it.
import {readFileSync} from 'node:fs';
import {runInNewContext} from 'node:vm';

class Element extends EventTarget {
    children = [];
    style = {};
    classList = {add() {}};
    constructor(localName) { super(); this.localName = localName; }
    append(...nodes) { this.children.push(...nodes); }
    replaceChildren(...nodes) { this.children = nodes; }
    click() { this.dispatchEvent(new Event('click')); }
}

export async function probeBridge() {
    const host = readFileSync(new URL('../src/Cider/host.js', import.meta.url), 'utf8');
    const entry = 'await import(entry)';
    if (host.split(entry).length !== 2) throw Error('Bridge entry changed. Update the probe.');
    const tags = new Map(), events = new Set(), listener = new EventTarget();
    const state = {id:'1',title:'Probe',artist:'Example',duration:90,position:0,volume:0.5,speed:1};
    const parent = {postMessage(message) { if (message.type === 'ready') this.ready = true; }};
    const world = {
        parent, navigator:{}, URL, URLSearchParams, EventTarget, Event, CustomEvent, Blob,
        setTimeout, clearTimeout, queueMicrotask, HTMLElement:Element,
        addEventListener:listener.addEventListener.bind(listener),
        document:{head:new Element('head'), body:new Element('body'), createElement:name => new Element(name)},
        customElements:{get:name => tags.get(name), define:(name, type) => tags.set(name, type)},
        pear:{id:'probe',name:'Probe',state,files:{}},
        fixture:{default:{identifier:'probe', setup() {
            const bus = world.__PLUGINSYS__.PAPIInstance;
            const dispatch = bus.dispatchEvent.bind(bus);
            bus.dispatchEvent = e => { events.add(e.type); return dispatch(e); };
            world.customElements.define('probe-view', Element);
            world.pearPluginKit.addImmersiveLayout({name:'Probe',component:'probe-view'});
        }}}
    };
    world.window = world;
    await runInNewContext(host.replace(entry, 'fixture'), world, {timeout:2000});
    if (!parent.ready) throw Error('Could not initialize the Pear bridge test fixture.');
    const send = data => listener.dispatchEvent(Object.assign(new Event('message'), {source:parent,data}));
    const sdk = world.pearPluginKit;
    send({type:'run',index:0});
    sdk.useRouter().push('/ugc/plugins/ce/probe-view');
    send({type:'state',state:{...state,mini:true,playing:true,volume:0.8,position:1,duration:91,
        id:'2',title:'Next',repeat:'all',shuffle:true,speed:1.25}});
    send({type:'state',state});
    const roots = {
        sdk, CiderApp:world.CiderApp, CiderAudio:world.CiderAudio, MusicKit:world.MusicKit,
        __PLUGINSYS__:world.__PLUGINSYS__, navigator:world.navigator,
        context:sdk.definePluginContext({identifier:'probe',SettingsElement:'probe-view'}),
        modal:sdk.createModal(), router:sdk.useRouter(), music:sdk.useMusicKit()
    };
    return {roots, events, tags, components:new Set(world.__PLUGINSYS__.App.Components)};
}
