// SPDX-License-Identifier: GPL-3.0-only
import {execFileSync} from "node:child_process";
const repo = process.argv[2];
const rev = "710ce3fdce6954acb14423b613cbd900e567ecf8";
export function source(file) {
    return execFileSync("git", ["--no-replace-objects", "-C", repo, "show", rev + ":src/" + (file.startsWith("/") ? file.slice(1) : "utils/" + file) + (file.endsWith(".tsx") ? "" : ".ts")],
                        {encoding: "utf8"});
}
export function part(src, from, until) {
    const i = src.indexOf(from), j = src.indexOf(until, i + from.length);
    if (i < 0 || j < 0) throw Error("Missing upstream block " + from);
    return src.slice(i, j);
}
