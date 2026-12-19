// SPDX-License-Identifier: GPL-3.0-only
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { probeBridge } from '../tools/cider-probe.mjs';

const host = readFileSync(new URL('../src/Cider/host.js', import.meta.url), 'utf8');

test('Cider PluginKit 4.1.0 host hooks and preload bridges are exposed', () => {
    for (const ev of [
        'playback:state',
        'playback:track',
        'playback:time',
        'lyrics:update',
        'theme:change',
        'rpc:request',
        'settings:get',
    ]) {
        assert.ok(host.includes(`'${ev}'`), `missing hook event ${ev}`);
    }
    assert.ok(host.includes('sdk.hooks'));
    assert.ok(host.includes('handleProtocolURL'));
    assert.ok(host.includes('pluginInstall'));
    assert.ok(host.includes('nativeBridgeActions'));
});

test('Remaining PluginKit 1.x components and tags are registered and render in bridge', async () => {
    const bridge = await probeBridge();
    for (const comp of ['HLSVideo', 'PlaylistEditor', 'CreateStation', 'Queue3D', 'AppShell']) {
        assert.ok(bridge.components.has(comp), `missing component ${comp}`);
    }
    for (const tag of [
        'cider-hls-video',
        'cider-playlist-editor',
        'cider-am-playlist-editor',
        'cider-edit-playlist-modal',
        'cider-create-station',
        'cider-station-creator',
        'cider-create-station-button',
        'cider-queue-3d',
        'cider-am-queue-3d',
        'cider-amqueue-3d',
        'cider-queue-3d-view',
        'cider-app-shell',
        'cider-cider-shell',
    ]) {
        assert.ok(bridge.tags.has(tag), `missing custom element tag ${tag}`);
    }

    // Exercise RenderComponent for HLSVideo, PlaylistEditor, CreateStation, Queue3D.
    const { RenderComponent } = bridge.roots.__PLUGINSYS__.App;
    const makeHost = () => {
        const children = [];
        const listeners = new Map();
        return {
            isConnected: true,
            children,
            style: {},
            classList: { add() {} },
            setAttribute() {},
            append(...nodes) { children.push(...nodes); },
            replaceChildren(...nodes) { children.length = 0; children.push(...nodes); },
            addEventListener(k, fn) { (listeners.get(k) || listeners.set(k, []).get(k)).push(fn); },
            dispatchEvent(ev) { for (const fn of listeners.get(ev.type) || []) fn(ev); return true; },
        };
    };

    const hlsRoot = makeHost();
    RenderComponent({ component: 'HLSVideo', element: hlsRoot, props: { title: 'Live Clip', src: 'https://example.invalid/stream.m3u8' } });
    assert.ok(hlsRoot.children.length >= 3);
    assert.equal(hlsRoot.children[0].localName, 'video');

    let savedDraft = null;
    const editorRoot = makeHost();
    RenderComponent({
        component: 'PlaylistEditor',
        element: editorRoot,
        props: { name: 'Road Trip', items: [{ id: '1', name: 'Track One' }], onSave: p => { savedDraft = p; } },
    });
    const saveBtn = editorRoot.children.find(n => n.localName === 'button');
    assert.ok(saveBtn, 'PlaylistEditor should render Save button');
    saveBtn.click();
    assert.equal(savedDraft?.name, 'Road Trip');
    assert.equal(savedDraft?.items?.length, 1);

    let stationReq = null;
    const stationRoot = makeHost();
    RenderComponent({
        component: 'CreateStation',
        element: stationRoot,
        props: { item: { id: '42', attributes: { name: 'Midnight', artistName: 'Nova' } }, onCreate: p => { stationReq = p; } },
    });
    const stBtn = stationRoot.children.find(n => n.localName === 'button');
    assert.ok(stBtn, 'CreateStation should render Create button');
    stBtn.click();
    assert.equal(stationReq?.id, '42');
    assert.equal(stationReq?.artist, 'Nova');

    const q3dRoot = makeHost();
    RenderComponent({
        component: 'Queue3D',
        element: q3dRoot,
        props: { items: [{ id: '10', attributes: { name: 'First', artistName: 'A' } }, { id: '20', attributes: { name: 'Second', artistName: 'B' } }] },
    });
    assert.equal(q3dRoot.children.length, 2);
    const stage = q3dRoot.children[1];
    assert.equal(stage.children.length, 2);
    assert.ok(String(stage.children[0].style.transform).includes('perspective('));

    // Verify CiderApp.dialogs.pluginInstall requires host consent (fail-closed) and exposes RPC/nativeBridgeActions.
    const installRes = await bridge.roots.CiderApp.dialogs.pluginInstall({ url: 'cider-plugin://music.pear.demo' });
    assert.equal(installRes.approved, false);
    assert.equal(installRes.requiresHostConsent, true);
    assert.equal(installRes.identifier, 'music.pear.demo');
    assert.equal(typeof bridge.roots.CiderApp.RPC.play, 'function');
    assert.equal(typeof bridge.roots.CiderApp.nativeBridgeActions.togglePlayPause, 'function');
});
