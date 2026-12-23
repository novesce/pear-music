// SPDX-License-Identifier: GPL-3.0-only
// Check coverage of the comparison notes, not implementation equivalence.
import {readFileSync} from "node:fs";
import {source} from "./spicy_source.mjs";

const notes = readFileSync(new URL("./lyrics-options.md", import.meta.url), "utf8");
const sections = ["Advanced", "Appearance", "Background", "BugReport", "Interface", "Lyrics",
                  "Playback", "Reviewer"].map(name => "/components/ReactComponents/SettingsPanel/" + name + "Section.tsx");
sections.push("/components/DynamicBG/Seasonal/WinterSnowSettings.tsx", "experiments");
const keys = new Set();
for (const file of sections) {
    const ids = [...source(file).matchAll(/^ {4,}id: "(\w+)",/gm)];
    if (!ids.length) throw Error("Missing option IDs in " + file);
    for (const [, id] of ids) keys.add(id);
}
const missing = [...keys].filter(id => !notes.includes("`" + id + "`"));
if (missing.length) throw Error("Unclassified options: " + missing.join(", "));
console.log(keys.size + " setting and experiment IDs accounted for in lyrics-options.md");
