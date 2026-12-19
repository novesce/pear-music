// SPDX-License-Identifier: GPL-3.0-only
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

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
});
