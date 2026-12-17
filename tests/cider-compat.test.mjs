// SPDX-License-Identifier: GPL-3.0-only
import assert from 'node:assert/strict';
import test from 'node:test';
import {existsSync,mkdirSync,mkdtempSync,rmSync,symlinkSync,writeFileSync} from 'node:fs';
import {join,dirname} from 'node:path';
import {tmpdir} from 'node:os';
import {inspect} from '../tools/cider-compat.mjs';

function fixture(t,files) {
    const root=mkdtempSync(join(tmpdir(),'pear-compat-'));
    t.after(()=>rmSync(root,{recursive:true,force:true}));
    for (const [name,data] of Object.entries(files)) {
        const file=join(root,name);
        mkdirSync(dirname(file),{recursive:true});
        writeFileSync(file,data);
    }
    return root;
}

test('PluginKit scan identifies import aliases, restrictions, literal events and Vue tags',async t=>{
    const root=fixture(t,{
        'plugin.js':`
            import {AppleMusic as player, subscribeEvent, useCiderAudio, v3} from '@ciderapp/pluginkit';
            // player.fakeComment()
            const message = "player.fakeString()";
            const audio = useCiderAudio();
            audio?.context.createAnalyser();
            player.play();
            player[unknown]();
            player.noSuchAction();
            subscribeEvent('app:ready', callback);
            navigator.clipboard.writeText(message);
            fetch('https://example.invalid/never-requested');
        `,
        'page.vue':`<template><cider-amtime/><CComponent name="AMQueue"/><cider-future-tag/>
          <!-- <cider-ignored/> --></template><script setup>
          import * as kit from '@ciderapp/pluginkit';
          kit.DialogAPI.createAlert('check');
        </script>`,
        'node_modules/ignored/index.js':'CiderApp.fakePackage()'
    });
    const report=await inspect(root);
    const rows=Object.fromEntries(report.findings.map(r=>[r.name,r.status]));
    assert.equal(rows['sdk.AppleMusic.play'],'limited');
    assert.equal(rows['sdk.AppleMusic.noSuchAction'],'gap');
    assert.equal(rows['CiderAudio.context.createAnalyser'],'limited');
    assert.equal(rows['sdk.DialogAPI.createAlert'],'exposed');
    assert.equal(rows['navigator.clipboard.writeText'],'limited');
    assert.equal(rows['event.app:ready'],'exposed');
    assert.equal(rows['review.computed'],'review');
    assert.equal(rows['blocked.network'],'gap');
    assert.equal(rows['tag.cider-amtime'],'limited');
    assert.equal(rows['component.AMQueue'],'limited');
    assert.equal(rows['tag.cider-future-tag'],'gap');
    assert.ok(['gap','limited'].includes(rows['sdk.v3']));
    assert.doesNotMatch(JSON.stringify(report),/fakeComment|fakeString|fakePackage|ignored|never-requested/);
    assert.deepEqual(await inspect(root),report);
});

test('SDK scan follows root re-exports and compares event emissions, declarations and renderers',async t=>{
    const root=fixture(t,{
        'src/index.ts':"export * from './api/AppleMusic';\nexport type * from './api/Types';",
        'src/api/AppleMusic.ts':'export class AppleMusic { static get nowPlayingItem() {} static futureAction() {} }',
        'src/api/Types.ts':'export const ignored = 1;',
        'src/api/ComponentNames.ts':'export type ComponentNames = "AMQueue" | "FutureComponent";',
        'src/api/ciderapi-types/PAPIEvents.ts':"export type PAPIEvents = 'immersive:opened' | 'miniplayer:closed' | 'future:event'",
        'src/api/ciderapi-types/vue-custom-elements.d.ts':"'cider-lyrics-button': NoProps;",
        'src/api/ciderapi-types/lib/ContextMenu.d.ts':'export declare function createMenu(): void;',
        'src/api/ciderapi-types/lib/Dialog.d.ts':'export function createDialog(): void;'
    });
    const report=await inspect(root,true);
    const rows=Object.fromEntries(report.findings.map(r=>[r.name,r.status]));
    assert.equal(rows['event.immersive:opened'],'exposed');
    assert.equal(rows['event.miniplayer:closed'],'exposed');
    assert.equal(rows['event.future:event'],'review');
    assert.equal(rows['sdk.AppleMusic.nowPlayingItem'],'limited');
    assert.equal(rows['sdk.ignored'],undefined);
    assert.deepEqual(report.findings.filter(r=>r.status==='gap').map(r=>r.name),
        ['component.FutureComponent','sdk.AppleMusic.futureAction']);
});

test('source is never executed, including package scripts and symbolic links',async t=>{
    const outside=fixture(t,{'outside.js':'CiderApp.outside()'});
    const marker=join(outside,'executed');
    const root=fixture(t,{
        'package.json':JSON.stringify({scripts:{prepare:'exit 1'}}),
        'main.mjs':"import {writeFileSync} from 'node:fs'; writeFileSync("+JSON.stringify(marker)+",'unsafe');"
    });
    symlinkSync(join(outside,'outside.js'),join(root,'link.js'));
    const result=await inspect(root);
    assert.deepEqual(result.findings.map(r=>r.name),['blocked.node']);
    assert.equal(existsSync(marker),false);
});
