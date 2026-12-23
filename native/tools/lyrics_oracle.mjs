// SPDX-License-Identifier: GPL-3.0-only
// Offline adapter for the pinned TypeScript reference. No Spotify session,
// lyrics service, or generated production code. Only numbers leave the parser.
import {readFileSync} from "node:fs";
import {createRequire, stripTypeScriptTypes} from "node:module";
import {resolve} from "node:path";
import {runInNewContext} from "node:vm";
import {source, part} from "./spicy_source.mjs";

const [repo, mode, file, style, merge = "off", pace = "0", minimal = "0"] = process.argv.slice(2);
const require = createRequire(resolve(repo, "package.json"));
const anim = source("Lyrics/Animator/Lyrics/LyricsAnimator");
const utils = name => source("Lyrics/Applyer/Utils/" + name);
const synced = source("Lyrics/Applyer/Synced/Syllable");
const emph = utils("Emphasize");
const atom = value => ({get: () => value});
const bloom = style === "bloom";
const common = {
    isBloomRenderer: () => bloom, $minimalLyricsMode: atom(minimal === "1"),
    $syllableMerge: atom(merge), $syllablePace: atom(pace === "1")
};
function load(blocks, globals = {}) {
    const ts = blocks.join("\n").replace(/^import .*$/gm, "").replace(/\bexport (default )?/g, "");
    return runInNewContext(stripTypeScriptTypes(ts), {...common, ...globals});
}

function layout() {
    const api = load([
        utils("StripZeroWidth"), source("Lyrics/EmptyLines"), source("Lyrics/ttml/parser"),
        source("Lyrics/ConvertTime"), source("Lyrics/isRtl"), utils("PickDisplayText"),
        utils("SplitLetters"), utils("IsLetterCapable"), utils("JoinSplitWords"),
        part(emph, "const getSubstractions", "export default function Emphasize"),
        part(synced, "const renderableSyllables", "const tagWordLetters"),
        part(source("Lyrics/lyrics"), "export const getLyricsBetweenShow", "\n"),
        "function finish(line, arr, index) {",
        part(synced, "const nextLineStartTime", "LyricsObject.Types.Syllable.Lines.push"),
        "return lineEndTime; }",
        "function emphasize(letters, lead, parts) {",
        part(emph, "const Substractions =", "const word = applyTo;"),
        "return times; }",
        "({parseTTML, renderableSyllables, planWords, pacedParts, emphasize, finish, getLyricsBetweenShow})"
    ], {
        XMLParser: require("fast-xml-parser").XMLParser,
        Logger: class {debug() {} info() {} warn() {} error() { throw Error("TTML parse failed"); }}
    });
    const doc = api.parseTTML(readFileSync(file, "utf8"));
    if (mode === "static") {
        if (doc?.Type !== "Static" || !doc.Lines.length) throw Error("Expected untimed TTML");
        for (const line of doc.Lines) console.log("L", -1000, 0, 0, 0, 0);
        return;
    }
    if (doc?.Type !== "Syllable") throw Error("Expected word-timed TTML");
    const rows = [];
    const write = (...values) => { if (mode === "layout") console.log(...values); };
    const pause = api.getLyricsBetweenShow();
    const ms = x => Math.round(1000*x);
    const dots = (a, b) => {
        if (b-a < pause) return;
        write("L", ms(a), ms(b), 0, 0, 1);
        rows.push({StartTime:a*1000,EndTime:b*1000,DotLine:true});
    };
    dots(0, doc.StartTime);
    for (const [i, line] of doc.Content.entries()) {
        for (const group of [line.Lead, ...line.Background ?? []]) {
            const bg = group !== line.Lead;
            const words = api.renderableSyllables(group.Syllables, false);
            const plans = api.planWords(words, false, bg);
            const end = bg ? group.EndTime : api.finish(line, doc.Content, i);
            write("L", ms(group.StartTime), ms(end), words.length, +bg, 0);
            rows.push({StartTime:group.StartTime*1000, EndTime:end*1000, BGLine:bg,
                       Syllables:{Lead:words.map(w=>({StartTime:w.StartTime*1000,EndTime:w.EndTime*1000}))}});
            words.forEach((w, j) => {
                const {Letters, Split} = plans[j];
                const times = Split ? api.emphasize(Letters, w, api.pacedParts(w, false, Letters.length)) : [];
                write("W", ms(w.StartTime), ms(w.EndTime), times.length);
                for (const [start, end] of times) write("C", start, end);
            });
        }
        if (i+1 < doc.Content.length) dots(line.Lead.EndTime, doc.Content[i+1].Lead.StartTime);
    }
    return rows;
}
if (mode === "layout" || mode === "static") layout();

function motion() {
    const api = load([
        source("/modules/Spring"), source("Lyrics/Animator/CubicBezier"),
        part(anim, "export const GetSpline", "const getDotOpacityRange"),
        part(anim, "const createLetterSprings", "$rendererVisualStyle.subscribe"),
        part(anim, "const createWordSprings", "// NEW Dot Springs"),
        part(anim, "function getElementState", "let lastAnimateFrameTime"),
        part(anim, "const RefreshedEmphasis =", "const _letterWidthsEm"),
        part(anim, "type RefreshedFlameState =", "let _groupFlames"),
        part(anim, "const RefreshedSweep =", "type LineSweep ="),
        part(anim, "function getPacedShare", "function getSweepLetterPosition"),
        part(source("Lyrics/lyrics"), "export const preHiddenDotLineMs", "\n"),
        part(anim, "const RefreshedDots =", "function resetDotGroupBreath"),
        "function step(store, letter, StartTime, EndTime, wordEnd, ProcessedPosition, deltaTime) {",
        "const word = {StartTime,EndTime:wordEnd}, wordState = getElementState(ProcessedPosition,StartTime,wordEnd);",
        "const percentage = getProgressPercentage(ProcessedPosition,StartTime,EndTime);",
        "let targetScale,targetYOffset,targetGlow,targetGradientPos;",
        "if (letter) {",
        part(anim, "const ownProgress = getProgressPercentage(ProcessedPosition, letter.StartTime", "} else if (activeLetterIndex"),
        "targetGradientPos = -20+120*easeSinOut(percentage);",
        "} else {",
        part(anim, 'if (wordState === "Active") {\n              targetScale', "if (refreshedSimple) {"),
        "}",
        "const refreshedSimple = false; word.AnimatorStore = store;",
        part(anim, "word.AnimatorStore.Scale.SetGoal(targetScale);", 'setStyleIfChanged(word.HTMLElement, "scale"'),
        "return [currentScale,currentYOffset*(letter?2:1),Math.max(0,currentGlow),(targetGradientPos+20)/120]; }",
        "({step,createLetterSprings,createWordSprings,getRefreshedWaveStrength,getRefreshedFlame,",
        "getSweepReach,updateLineSweep,getSweepGradientPosition,RefreshedSweep,animateRefreshedDot})"
    ], {
        Spline: require("cubic-spline"), easeSinOut: require("d3-ease").easeSinOut,
        getLetterWidthsEm: letters => letters.map(l => l.width),
        setStyleIfChanged: (el,k,v,threshold,n) => { el[k] = n ?? Number(v); }
    });
    let batch = "";
    function emit(...values) {
        batch += values.join(" ") + "\n";
        if (batch.length > 65536) { process.stdout.write(batch); batch = ""; }
    }
    const spans = [{X:0,W:15,RowStart:true},{X:18,W:36},{X:58,W:44,RowEnd:true},
                   {X:102,W:64,RowStart:true,RowEnd:true}];
    const words = [[0,120,1],[100,290,6],[290,1500,4],[1600,3300,7]].map(
        ([StartTime,EndTime,WordLetters],i) => ({StartTime,EndTime,WordLetters,LetterGroup:i>=2}));
    for (const [i,s] of spans.entries()) s.Reach = api.getSweepReach(words[i],!!s.RowEnd);
    const sweep = {Spans:spans,Edges:[],Fade:api.RefreshedSweep.FadeEm*32};
    for (const hz of [60,120,165,240]) {
        for (const [letter, duration, tail] of [[0,60,0],[0,137,0],[0,915,0],[1,118,643],[1,240,0]]) {
            const springs = letter ? api.createLetterSprings() : api.createWordSprings();
            const start = 31, end = start + duration;
            for (let i=0; i<=3*hz; i++) {
                const t = 1000*i/hz;
                const unit = letter ? {StartTime:start,EndTime:end} : null;
                emit("S",letter,start,end,end+tail,t,1/hz,...api.step(springs,unit,start,end,end+tail,t,1/hz));
            }
        }
        for (const [count,duration] of [[2,1000],[5,1620],[6,3500],[7,2050]]) {
            const letters = Array.from({length:count},(_,i)=>({StartTime:21,width:(i+3)/10}));
            for (let i=0; i<=8*hz; i++) {
                const t = 1000*i/hz;
                const f = api.getRefreshedFlame(letters,t,api.getRefreshedWaveStrength(duration));
                if (f.Rest !== undefined) continue;
                emit("F",count,duration,t,...f.Scale,...f.X,...f.Y,...f.Glow);
            }
        }
        for (let i=0; i<6*hz; i++) {
            const t = i*1000/hz;
            api.updateLineSweep(sweep,words,t);
            emit("W",t,...spans.map((s,k)=>api.getSweepGradientPosition(sweep.Edges[k],s.X,s.W,sweep.Fade)));
            const group = {children:[0,1,2]};
            const dots = group.children.map(k=>{
                const el = {parentElement:group};
                api.animateRefreshedDot({StartTime:0,EndTime:6000},{HTMLElement:el},k,t);
                return el.opacity;
            });
            emit("D",t,group.transform,group.opacity,...dots);
        }
    }
    process.stdout.write(batch);
}
if (mode === "motion") motion();

if (mode === "voices") {
    const rows = layout();
    let moving = false;
    for (const l of rows) {
        const el = {isConnected:true, open:false};
        el.classList = {contains: () => el.open};
        l.HTMLElement = el;
    }
    const target = source("Scrolling/ScrollTarget");
    const api = load([
        part(anim,"function getElementState","let lastAnimateFrameTime"),
        target.slice(target.indexOf("const PIN_LOOKAHEAD")),
        part(anim,"let bgGroupsMarked", "// Bloom interlude."),
        part(source("Lyrics/Animator/Shared"),"const BlurMultiplier", "\n"),
        "function blur(arr, ProcessedPosition, index) {",
        part(anim,"const applyBlur =", "/* const applyDistance"),
        "applyBlur(arr,index,BlurMultiplier); }",
        "({getElementState, PickScrollLineIndex, markBackgroundGroups, blur})"
    ], {
        isLyricsListMoving: () => moving, promoteLineToGPU: () => {},
        setClass(el, _, active) { el.open = active; return true; },
        setStyleIfChanged(el,_,v) { el.blur = parseFloat(v); }
    });
    const samples = new Set();
    const last = Math.max(...rows.map(l=>l.EndTime));
    for (let i=0; i*1000<last*120; ++i) samples.add(i*1000/120);
    for (const row of rows)
        for (const t of [row.StartTime,row.EndTime])
            for (const d of [-1,0,1]) samples.add(t+d);
    let frame = 0, output = "";
    for (const time of [...samples].sort((a,b)=>a-b)) {
        moving = ++frame % 23 === 0;
        api.markBackgroundGroups(rows,time,true);
        let focus = -1;
        const states = rows.map((l,i)=>{
            const state = api.getElementState(time,l.StartTime,l.EndTime);
            if (state === "Active") focus = i;
            return ["NotSung","Active","Sung"].indexOf(state);
        });
        if (focus !== -1) api.blur(rows,time,focus);
        const index = frame % rows.length;
        output += [time,+moving,api.PickScrollLineIndex(rows,time) ?? -1,focus,index,
                   focus === -1 ? 0 : rows[index].HTMLElement.blur,states.join(""),
                   ...rows.filter(l=>l.BGLine).map(l=>+l.HTMLElement.open)].join(" ")+"\n";
        if (output.length>65536) { process.stdout.write(output); output=""; }
    }
    process.stdout.write(output);
}
