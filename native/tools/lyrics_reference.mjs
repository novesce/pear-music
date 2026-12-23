// SPDX-License-Identifier: GPL-3.0-only
// Replay the original TypeScript from a pinned checkout without a browser,
// a Spotify session, npm packages or network requests. Input is numeric only.
import {part, source} from "./spicy_source.mjs";
import {readFileSync} from "node:fs";
import {stripTypeScriptTypes} from "node:module";
import {runInNewContext} from "node:vm";

const [repo, style] = process.argv.slice(2);
const clock = source("Gets/GetProgress");
const anim = source("Lyrics/Animator/Lyrics/LyricsAnimator");
const apply = source("Lyrics/Applyer/Synced/Line");
const target = source("Scrolling/ScrollTarget");
const blocks = [
    part(clock, "interface SyncedPosition", "export const requestPositionSync"),
    "function poll(startedAt, position) {",
    "const SpotifyPlatform = { PlayerAPI: { _contextPlayer: {getPositionState: () => Promise.resolve({position})} } };",
    part(clock, "const getLocalPosition = () =>", "const getNonLocalPosition = () =>"),
    "return getLocalPosition(); }",
    part(clock, "export default function GetProgress", "export function _DEPRECATED"),
    part(source("Lyrics/Animator/Shared"), "const timeOffset", "const DurationTimeOffset"),
    part(anim, "function getElementState", "let lastAnimateFrameTime"),
    target.slice(target.indexOf("const PIN_LOOKAHEAD")),
    source("Lyrics/ConvertTime"),
    part(source("Lyrics/lyrics"), "export const getLyricsBetweenShow", "\n"),
    "function lineEnd(line, arr, index) {",
    part(apply, "const nextLineStartTime", "LyricsObject.Types.Line.Lines.push"),
    "return ConvertTime(lineEndTime); }",
    "function processTime(position) {",
    part(anim, "const ProcessedPosition = position +", "const refreshedSimple"),
    "return ProcessedPosition; }",
    "({lineEnd, ConvertTime, getLyricsBetweenShow, getElementState, getProgressPercentage, processTime,",
    "PickScrollLineIndex, GetProgress, poll, anchor(p) {syncedPosition = p;}})"
];
let now, playing, id, offset;
const input = JSON.parse(readFileSync(0, "utf8"));
const duration = input.duration;
const js = stripTypeScriptTypes(blocks.join("\n").replace(/\bexport (default )?/g, ""));
const ref = runInNewContext(js, {
    Date: {now: () => now}, isBloomRenderer: () => style === "bloom",
    $minimalLyricsMode: {get: () => false}, lyricsOffsetMs: () => offset,
    SpotifyPlayer: {GetDuration: () => duration, GetContentType: () => "track", GetId: () => id, GetUri: () => id},
    Spicetify: {Player: {isPlaying: () => playing}}
});
const lines = [];
const rest = ref.getLyricsBetweenShow();
if (input.lines[0].StartTime >= rest)
    lines.push({StartTime:0, EndTime:ref.ConvertTime(input.lines[0].StartTime), DotLine:true});
input.lines.forEach((line, index, arr) => {
    lines.push({StartTime:ref.ConvertTime(line.StartTime), EndTime:ref.lineEnd(line, arr, index)});
    const next = arr[index + 1];
    if (next && next.StartTime - line.EndTime >= rest)
        lines.push({StartTime:ref.ConvertTime(line.EndTime), EndTime:ref.ConvertTime(next.StartTime), DotLine:true});
});

console.log(duration, lines.length);
for (const line of lines) console.log(line.StartTime, line.EndTime, +!!line.DotLine);
let batch = "";
function frame(t, sampled, pos, running, delay, anchorTime = sampled) {
    now = t;
    playing = running;
    offset = delay;
    ref.anchor({StartedSyncAt: anchorTime, Position: pos, TrackUri: id});
    const ms = ref.GetProgress(), processed = ref.processTime(ms);
    const active = lines.findIndex(l => ref.getElementState(processed, l.StartTime, l.EndTime) === "Active");
    const line = lines[active];
    const fill = line ? ref.getProgressPercentage(processed, line.StartTime, line.EndTime) : 0;
    const scroll = ref.PickScrollLineIndex(lines, ms) ?? -1;
    batch += [id,t,sampled,pos,+running,offset,ms,processed,active,fill,scroll].join(" ") + "\n";
    if (batch.length > 65536) { process.stdout.write(batch); batch = ""; }
}
// Poll every 50 ms. Render independently at display cadence. Repeated
// frames use the same time-stamped report, just like a held player anchor.
for (const hz of [60,120,165,240]) {
    id = hz;
    for (let f = 0; f * 1000 <= duration * hz; ++f) {
        const t = Math.round(f*1000/hz), p = t - t%50;
        frame(10000+t, 10000+p, p, true, 0);
    }
}
// Exact boundaries and their adjacent milliseconds, including long pauses.
id = 300;
let t = 10000;
for (const l of lines)
    for (const p of [l.StartTime, l.EndTime])
        for (const delta of [-1,0,1]) frame(++t, t, Math.max(0, p+delta), false, 0);
// Jitter, offset changes, pause/resume at the same position and seeks.
id = 301;
for (let i = 0; i < 600; ++i) {
    t = 10000 + i*10;
    const pause = i >= 120 && i < 250;
    const pos = i >= 450 ? 800 + (i-450)*10 : i >= 350 ? duration-1200+(i-350)*10 :
        i >= 120 ? 1200+Math.max(0,i-250)*10 : i*10 + (i%4)*3;
    now = t;
    playing = !pause;
    const held = await ref.poll(t, pos);
    frame(t, t, pos, playing, i < 100 ? 250 : i < 300 ? 0 : -150, held.StartedSyncAt);
}
id = 302;
for (const [at, position, running] of input.trace ?? []) {
    // Real players report the same position over several polls. Let the
    // original local-source logic decide when to keep the old anchor.
    now = at;
    playing = running;
    const held = await ref.poll(at, position);
    for (const dt of [0, 8]) frame(at + dt, at, position, running, 0, held.StartedSyncAt);
}
process.stdout.write(batch);
