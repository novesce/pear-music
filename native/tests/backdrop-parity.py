#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Compare the actual C aurora() and C# LiquidGlass.Backdrop on synthetic inputs.

No window, network, user profile, or graphics driver is required. Both
programs read identical ARGB fixtures and return packed ARGB for every pixel.
"""
from pathlib import Path
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile

NATIVE = Path(__file__).resolve().parents[1]
# Exercise sub-cover dimensions, upscaling, odd extents, flat and full glass,
# different accent colors, high-frequency texture, and hard edge clamping.
CASES = [
    (13, 9, 0xFFD9FA60, 0, False),
    (61, 37, 0xFF39ACEB, 100, True),
    (64, 64, 0xFFFFADD3, 55, True),
    (127, 95, 0xFFD9FA60, 37, False),
    (293, 201, 0xFFFFADD3, 71, True),
    (449, 268, 0xFF0000FF, 100, True),
    (821, 633, 0xFFD9FA60, 100, False),
    (1140, 782, 0xFFD9FA60, 100, True),
]

C_RUNNER = r"""
#include "backdrop.inc"
#include "tools/palettes.h"
static struct controls controls;
static struct app state;
static struct graphics gpu;
static uint32_t swap_rb(uint32_t v)
{
    return (v & 0xff00ff00u) | ((v & 255) << 16) | ((v >> 16) & 255);
}
int main(void)
{
    uint32_t cfg[5];
    state.ui = &gpu;
    state.controls = &controls;
    controls.theme.value[WINDOW_FILL] = palette[0].colors[WINDOW_FILL];
    state.glass = 2;
    _Static_assert(COVER % COVER_SIDE == 0, "cover conversion");
    while (fread(cfg, sizeof cfg, 1, stdin) == 1) {
        unsigned w = state.width = cfg[0], h = state.height = cfg[1];
        state.accent = swap_rb(cfg[2]);
        state.intensity = cfg[3];
        state.have_song = cfg[4];
        if (!w || !h || w > 2048 || h > 2048) return 2;
        if (state.have_song) {
            uint32_t pixels[COVER_SIDE * COVER_SIDE];
            if (fread(pixels, sizeof pixels, 1, stdin) != 1) return 3;
            struct art *art = state.covers;
            COPY(state.current.art, "synthetic");
            COPY(art->url, "synthetic");
            art->ready = true;
            for (int y = 0; y < COVER; y++) for (int x = 0; x < COVER; x++) {
                // Repeat exact source pixels, so the native integer reduction
                // and the C# reference receive identical pre-blur RGB.
                int src = (y * COVER_SIDE / COVER) * COVER_SIDE + x * COVER_SIDE / COVER;
                art->pixels[y * COVER + x] = swap_rb(pixels[src]);
            }
        }
        state.background = calloc(w * h, sizeof(uint32_t));
        if (!state.background) return 4;
        gpu.last_w = 0;
        aurora(&state);
        for (size_t i = 0; i < w*h; ++i) state.background[i] = swap_rb(state.background[i]);
        if (fwrite(state.background, sizeof(uint32_t), w*h, stdout) != w*h) return 5;
        free(state.background);
    }
    return 0;
}
"""

CS_RUNNER = r"""
    static void Main()
    {
        using var input = new BinaryReader(Console.OpenStandardInput());
        using var output = Console.OpenStandardOutput();
        while (true)
        {
            int width;
            try { width = input.ReadInt32(); }
            catch (EndOfStreamException) { break; }
            int height = input.ReadInt32();
            uint accent = input.ReadUInt32();
            float amount = input.ReadInt32() * .01f;
            Vector3[]? art = null;
            if (input.ReadInt32() != 0) {
                uint[] pixels = new uint[CoverSide * CoverSide];
                for (int i = 0; i < pixels.Length; i++) pixels[i] = input.ReadUInt32();
                art = SoftenCover(pixels);
            }
            var pixelsOut = Backdrop(width, height, 0xff0c0b0fu, accent, art, amount);
            output.Write(System.Runtime.InteropServices.MemoryMarshal.AsBytes(pixelsOut.AsSpan()));
        }
    }
}
"""


def reference():
    """Compile original static methods without the unrelated rendering stack."""
    code = (NATIVE.parent / "src/LiquidGlass.cs").read_text(encoding="utf-8")
    methods = []
    for name in ("Soften", "Blur", "Rgb", "Pack", "Read", "SoftenCover", "Backdrop"):
        # A class-level closing brace or a single expression body ends a method.
        match = re.search(r"^    (?:private|internal) static \S+ " + name +
                          r"\([^;{]*?\)\s*(?:=>[^;]+;|\{.*?^    \})", code, re.M | re.S)
        if not match:
            raise RuntimeError(f"Missing static reference method {name}")
        methods.append(match.group())
    side = re.search(r"internal const int CoverSide = \d+;", code).group()
    return ("using System.Numerics;\nusing System.Buffers;\nstatic class Reference {\n" +
            side + "\n" + "\n".join(methods) + CS_RUNNER)


def inputs():
    raw = bytearray()
    for w, h, accent, strength, cover in CASES:
        raw += struct.pack("<5I", w, h, accent, strength, cover)
        if cover:
            for y in range(64):
                for x in range(64):
                    r = (x * 13 ^ y * 7) & 255
                    g = 255 if ((x // 7) + (y // 9)) % 2 else 0
                    b = 255 if x < 3 or y > 59 else (x * y) & 255
                    raw += bytes((b, g, r, 255))
    return bytes(raw)


def main():
    if sys.byteorder != "little":
        raise SystemExit("The native RGBA upload format requires little-endian pixels")
    sdk = shutil.which("dotnet") or str(Path.home() / ".dotnet/dotnet")
    with tempfile.TemporaryDirectory(prefix="pear-backdrop-") as temp:
        here = Path(temp)
        # Keep the production struct layout, helper macros and actual cover
        # filter. Exclude the unrelated window controls and widget drawing.
        ui = (NATIVE / "ui.c").read_text(encoding="utf-8")
        section = ui[:ui.index("bool ui_resize(")]
        if "static void aurora(" not in section or "backdrop(" not in section:
            raise RuntimeError("Native backdrop moved, update the harness")
        (here / "backdrop.inc").write_text(section, encoding="utf-8")
        (here / "runner.c").write_text(C_RUNNER)
        cc = shlex.split(os.getenv("CC", "cc"))
        flags = shlex.split(subprocess.check_output(
            ["pkg-config", "--cflags", "freetype2", "libpng", "xkbcommon"], text=True))
        subprocess.run([*cc, "-O3", "-march=native", "-std=c11", "-D_GNU_SOURCE",
                        "-I", NATIVE, *flags, "-ffunction-sections", "-fdata-sections",
                        "runner.c", NATIVE / "runtime.c", "-Wl,--gc-sections", "-lm",
                        "-o", "native"], cwd=here, check=True)
        (here / "Program.cs").write_text(reference(), encoding="utf-8")
        (here / "reference.csproj").write_text(
            '<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><OutputType>Exe</OutputType>'
            '<TargetFramework>net10.0</TargetFramework><Nullable>enable</Nullable>'
            '<ImplicitUsings>enable</ImplicitUsings></PropertyGroup></Project>')
        (here / "NuGet.Config").write_text(
            "<configuration><packageSources><clear/></packageSources></configuration>")
        env = dict(os.environ, DOTNET_CLI_HOME=temp, HOME=temp, DOTNET_CLI_TELEMETRY_OPTOUT="1",
                   DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1")
        subprocess.run([sdk, "build", "-c", "Release", "--disable-build-servers", "-v:q",
                        "-o", "ref"], env=env, cwd=here, check=True)
        data = inputs()
        managed = subprocess.check_output([sdk, "ref/reference.dll"], cwd=here, input=data, env=env)
        native = subprocess.check_output(["./native"], cwd=here, input=data, env=env)

    pixels = sum(w*h for w, h, *_ in CASES)
    if len(managed) != 4*pixels or len(native) != 4*pixels:
        raise SystemExit("Unexpected backdrop extent")
    cursor = maximum = changed = 0
    for w, h, _, strength, cover in CASES:
        end = cursor + 4*w*h
        peak = 0
        for j in range(cursor, end):
            if managed[j] == native[j]:
                continue
            if j % 4 == 3:
                raise SystemExit(f"Alpha mismatch at byte {j}")
            changed += 1
            peak = max(peak, abs(managed[j] - native[j]))
        print(f"{w}×{h}, {strength}%, cover={cover}, maximum RGB difference {peak}")
        maximum = max(maximum, peak)
        cursor = end
    print(f"{pixels:,} pixels, {changed:,} differing RGB components, max difference {maximum}/255")
    if maximum > 1:
        raise SystemExit("More than one 8-bit rounding step apart")


if __name__ == "__main__":
    main()
