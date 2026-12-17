#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-only
// Read source as text. Never resolve modules or run files from the input tree.
import {readdirSync, readFileSync, lstatSync} from 'node:fs';
import {basename, join, resolve} from 'node:path';
import {pathToFileURL} from 'node:url';
import {parseArgs} from 'node:util';
import * as modules from 'node:module';
import {probeBridge} from './cider-probe.mjs';

function sources(root) {
    const files = new Map();
    let bytes = 0, entries = 0;
    function visit(full,name,depth) {
        if (++entries > 20000 || depth > 32) throw Error('Too many entries. Select a smaller source folder.');
        const info = lstatSync(full);
        if (info.isDirectory()) {
            for (const child of readdirSync(full).sort()) {
                if (child.startsWith('.') || ['node_modules','coverage','vendor'].includes(child)) continue;
                visit(join(full, child),name ? name+'/'+child : child,depth+1);
            }
        } else if (info.isFile() && /\.(?:[mc]?[tj]sx?|vue)$/i.test(name || full)) {
            if (info.size > 2**22 || (bytes += info.size) > 2**25) throw Error('Source exceeds 4 MiB per file or 32 MiB total.');
            files.set(name || basename(full),readFileSync(full,'utf8'));
        }
    }
    visit(root,'',0);
    if (!files.size) throw Error('No JS, TypeScript or Vue sources found.');
    return files;
}

// Token-level analysis handles comments, aliases and optional chaining without
// loading a compiler from a potentially untrusted plugin's node_modules.
function lex(text) {
    const tokens = [];
    const pattern = /\/\/[^\n]*|\/\*[\s\S]*?\*\/|"(?:\\[\s\S]|[^"\\\n])*"|'(?:\\[\s\S]|[^'\\\n])*'|`(?:\\[\s\S]|[^`\\])*`|[\w$]+|\?\.|\S/g;
    for (const m of text.matchAll(pattern)) {
        if (m[0].startsWith('//') || m[0].startsWith('/*')) continue;
        if (tokens.length > 300000) throw Error('Too many tokens. Select unminified sources.');
        tokens.push(m[0]);
    }
    return tokens;
}

function sdkSurface(files, add) {
    const index = files.get('src/index.ts') ?? files.get('index.ts');
    const prefix = files.has('src/index.ts') ? 'src/' : '';
    if (!index) throw Error('Expected a PluginKit source checkout with src/index.ts or its src folder.');
    let modules = 0;
    for (const match of index.matchAll(/^export\s+\*\s+from\s+['"]\.\/(api\/\w+)['"]/gm)) {
        const file = prefix + match[1] + '.ts';
        if (!files.has(file)) throw Error('Missing SDK module ' + file);
        modules++;
        const t = lex(files.get(file));
        for (let i=0; i<t.length; i++) {
            if (t[i] === 'export') {
                const p = t[i+1] === 'async' ? i+2 : i+1;
                if (['function','class','const','let','var'].includes(t[p])) add('sdk.'+t[p+1],file);
            }
            if (file.endsWith('/AppleMusic.ts') && t[i] === 'static')
                add('sdk.AppleMusic.'+t[i+(['get','async'].includes(t[i+1]) ? 2 : 1)],file);
        }
    }
    if (!modules) throw Error('No PluginKit API re-exports found in the SDK entry.');
    const api = prefix + 'api/';
    for (const [file,group,pattern] of [
        ['ComponentNames.ts','component',/['"](\w+)['"]/g],
        ['ciderapi-types/PAPIEvents.ts','event',/['"]([\w:]+)['"]/g],
        ['ciderapi-types/vue-custom-elements.d.ts','tag',/^\s*['"](cider-[\w-]+)['"]\s*:/gm],
        ['ciderapi-types/lib/Dialog.d.ts','sdk.DialogAPI',/^export function (\w+)/gm],
        ['ciderapi-types/lib/ContextMenu.d.ts','sdk.ContextMenuAPI',/^export (?:declare )?(?:class|function|const) (\w+)/gm]
    ]) {
        const source = files.get(api + file);
        if (!source) { add('review.'+file,api+file); continue; }
        for (const m of source.matchAll(pattern)) add(group+'.'+m[1],api+file);
    }
}

const returns = new Map(Object.entries({
    'sdk.useCider':'CiderApp', 'sdk.useRouter':'router','sdk.useCiderAudio':'CiderAudio',
    'sdk.definePluginContext':'context', 'sdk.createModal':'modal',
    'sdk.useMusicKit':'music','MusicKit.getInstance':'music'
}));
const identifier = /^[a-zA-Z_$][\w$]*$/;
const literal = token => /^['"][\w:/@.-]+['"]$/.test(token) ? token.slice(1,-1) : '';
function pluginSurface(source, file, add) {
    if (/(?:\.d\.[cm]?ts|\.(?:test|spec)\.[cm]?[jt]sx?)$/.test(file)) return;
    const typed = /\.[mc]?ts$/.test(file) ||
        file.endsWith('.vue') && /<script\b[^>]*\blang=["']ts["']/i.test(source);
    if (file.endsWith('.vue')) {
        const body = source.replace(/<!--[\s\S]*?-->/g,'');
        const template = body.replace(/<(script|style)\b[^>]*>[\s\S]*?<\/\1>/gi,'');
        for (const m of template.matchAll(/<(cider-[\w-]+)\b/g)) add('tag.'+m[1],file);
        for (const m of template.matchAll(/<CComponent\b[^>]*?\sname=["'](\w+)["']/g)) add('component.'+m[1],file);
        source = [...body.matchAll(/<script\b[^>]*>([\s\S]*?)<\/script>/gi)].map(m=>m[1]).join('\n');
    }
    if (typed && modules.stripTypeScriptTypes) {
        try { source = modules.stripTypeScriptTypes(source); }
        catch { add('review.typescript',file); }
    }
    const t = lex(source), aliases = new Map();
    for (const key of ['CiderApp','CiderAudio','MusicKit','__PLUGINSYS__','navigator']) aliases.set(key,key);
    function names(start,end,prefix) {
        for (let p=start; p<end; p++) {
            if (t[p] === 'type') { p++; continue; }
            if (!identifier.test(t[p])) continue;
            const key = prefix + '.' + t[p];
            if (t[p+1] === 'as' || t[p+1] === ':') p+=2;
            aliases.set(t[p],key);
            add(key,file);
        }
    }
    for (let i=0; i<t.length; i++) {
        const word = t[i];
        if (word === 'import' && t[i+1] !== 'type') {
            let end=i+1;
            while (end<t.length && end<i+256 && !['from',';'].includes(t[end]) && !literal(t[end])) end++;
            const module = literal(t[end] === 'from' ? t[end+1] : t[end]);
            if (module === '@ciderapp/pluginkit') {
                if (t[i+1] === '{') names(i+2,end-1,'sdk');
                else if (t[i+1] === '*') aliases.set(t[i+3],'sdk');
                else add('review.import',file);
                i=end+1;
                continue;
            }
            if (module.startsWith('node:') || module === 'electron') add('blocked.node',file);
            if (module === '@ciderapp/pluginkit/mDNS') add('blocked.mDNS',file);
        }
        if (['fetch','WebSocket','XMLHttpRequest','EventSource'].includes(word) && t[i+1] === '(') add('blocked.network',file);
        if (word === 'require' && t[i+1] === '(') add('blocked.node',file);
        if (word === 'createElement' && t[i+1] === '(' && literal(t[i+2]).startsWith('cider-'))
            add('tag.'+literal(t[i+2]),file);
        if (!aliases.has(word)) continue;
        if (['.','?.'].includes(t[i-1]) && !['window','globalThis',')'].includes(t[i-2])) continue;
        const start = ['window','globalThis'].includes(t[i-2]) ? i-2 : i;
        let key=aliases.get(word), p=i+1, callable=false;
        while (p<t.length) {
            if (t[p] === '?.') p++;
            else if (t[p] === '.') p++;
            else if (!['(','['].includes(t[p])) break;
            if (t[p] === '(') {
                if (key === 'sdk.subscribeEvent' || key === 'sdk.subscribeEventOnce' || key === '__PLUGINSYS__.PAPIInstance.addEventListener')
                    add(literal(t[p+1]) ? 'event.'+literal(t[p+1]) : 'review.event',file);
                if (!returns.has(key)) { callable=true; break; }
                key=returns.get(key);
                if (t[p+1] !== ')') break;
                p+=2;
            } else if (t[p] === '[') {
                if (!literal(t[p+1]) || t[p+2] !== ']') { add('review.computed',file); break; }
                key+='.'+literal(t[p+1]);
                p+=3;
            } else if (identifier.test(t[p] || '')) key+='.'+t[p++];
            else break;
        }
        if (key.includes('.')) add(key,file);
        if (!callable && t[start-1] === '=') {
            if (['const','let','var'].includes(t[start-3])) aliases.set(t[start-2],key);
            if (t[start-2] === '}') {
                let left=start-3;
                while (left>=0 && start-left<128 && t[left]!=='{') left--;
                if (['const','let','var'].includes(t[left-1])) names(left+1,start-2,key);
            }
        }
    }
}

function classify(key, bridge) {
    const [group,...path] = key.split('.');
    if (group === 'blocked') return ['gap','outside the offline plugin bridge'];
    if (group === 'review') return ['review','resolve manually'];
    if (key.startsWith('modal.dialogElement.')) return ['review','native DOM method'];
    if (['tag','event','component'].includes(group)) {
        const found = bridge[group+'s'].has(path.join('.'));
        if (group === 'event') return found ? ['exposed','emitted by the probe'] : ['review','not observed in the probe'];
        return found ? ['limited','Pear renderer, check props and appearance'] : ['gap','no renderer registered'];
    }
    let obj=bridge.roots[group];
    for (const prop of path) {
        if (Array.isArray(obj)) return ['review','array contents depend on player state'];
        if (obj instanceof EventTarget && ['addEventListener','removeEventListener','dispatchEvent'].includes(prop)) continue;
        if (obj == null || !Object.hasOwn(obj,prop)) return ['gap','absent from the bridge fixture'];
        obj=obj[prop];
    }
    if (/(?:^|\.)v3(?:Turbo)?$/.test(key))
        return /=>\s*unavailable\(\)\s*$/.test(String(obj)) ? ['gap','throws unavailable'] :
            ['limited','verify supported routes and opt-in permissions'];
    if (/clipboard/.test(key)) return ['limited','plain text with approval'];
    if (/CiderAudio|Preset/.test(key)) return ['limited','simulated audio graph and optional spectrum'];
    if (/audioElement/.test(key)) return ['limited','player controls and timing without raw audio'];
    if (/ExternalMessages|useMessageListener/.test(key)) return ['limited','within one plugin'];
    if (/AppleMusic|MusicKit|musicKitStore|appleMusicStore|^music\.|queue/.test(key))
        return ['limited','player snapshot and permission-gated actions'];
    if (/Router|^router\.|goToPage/.test(key)) return ['limited','plugin-local navigation'];
    return ['exposed','name present'];
}

export async function inspect(root, sdk=false) {
    const bridge = await probeBridge();
    const files = sources(root), refs = new Map();
    const add = (name,file) => {
        if (!refs.has(name)) refs.set(name,new Set());
        refs.get(name).add(file);
    };
    if (sdk) sdkSurface(files,add);
    else for (const [file,source] of files) pluginSurface(source,file,add);
    const counts = {exposed:0, limited:0, gap:0, review:0};
    const findings = [...refs.keys()].sort().map(name => {
        const [status,detail]=classify(name,bridge);
        counts[status]++;
        return {name,status,detail,files:[...refs.get(name)].sort()};
    });
    return {mode:sdk?'sdk':'plugin', counts, findings,
        note:'Static references and a synthetic bridge probe only. No plugin was run. Behavior, permissions and dynamic calls need verification.'};
}

async function main() {
    const {values,positionals} = parseArgs({allowPositionals:true, options:{
        sdk:{type:'boolean'},json:{type:'boolean'},strict:{type:'boolean'},help:{type:'boolean'}
    }});
    if (values.help || positionals.length !== 1) {
        console.log('Usage: node tools/cider-compat.mjs [--sdk] [--json] [--strict] SOURCE_PATH');
        if (!values.help) process.exitCode=2;
        return;
    }
    const report=await inspect(positionals[0],values.sdk);
    if (values.json) console.log(JSON.stringify(report,null,2));
    else {
        console.log(report.note);
        console.log(Object.entries(report.counts).map(([key,n])=>n+' '+key).join(' · '));
        if (!report.findings.length) console.log('No recognized references. Inspect the unbundled source manually.');
        for (const {status,name,detail,files} of report.findings)
            console.log(status.padEnd(8),name,'—',detail,'—',JSON.stringify(files[0]),files.length>1?'+'+(files.length-1):'');
    }
    if (values.strict && (report.counts.gap || report.counts.review || !report.findings.length)) process.exitCode=1;
}

if (process.argv[1] && pathToFileURL(resolve(process.argv[1])).href === import.meta.url)
    main().catch(error=>{console.error(error.message);process.exitCode=2;});
