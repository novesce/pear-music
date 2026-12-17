#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Compare every sample of the C port against Pear's C# renderer, offline."""
import array
import ctypes as c
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


class Options(c.Structure):
    _fields_ = [('seconds', c.c_int), ('tempo', c.c_int), ('loudness', c.c_int),
                ('adaptive', c.c_bool), ('energy', c.c_bool),
                ('enabled', c.c_bool), ('apple', c.c_bool), ('skips', c.c_bool),
                ('albums', c.c_bool), ('playlists', c.c_bool), ('live', c.c_bool), ('dj', c.c_bool)]


root = Path(__file__).resolve().parents[1]
os.chdir(root)
subprocess.run([sys.executable, 'tools/mix_port.py', '--check'], check=True)
with tempfile.TemporaryDirectory(prefix='pear-mix-') as temp:
    d = Path(temp)
    (d / 'Reference.csproj').write_text(f"""<Project Sdk="Microsoft.NET.Sdk">
        <PropertyGroup>
          <TargetFramework>net10.0</TargetFramework><OutputType>Exe</OutputType>
          <ImplicitUsings>enable</ImplicitUsings><Nullable>enable</Nullable>
        </PropertyGroup>
        <ItemGroup>
          <Compile Include="{root.parent / 'src' / 'AutoMix.cs'}"/>
          <Compile Include="{root / 'tests' / 'mix-reference.cs'}"/>
        </ItemGroup>
        </Project>""")
    (d / 'NuGet.Config').write_text('<configuration><packageSources><clear /></packageSources></configuration>')
    subprocess.run(['dotnet', 'build', '-c', 'Release', '--nologo', '-v:q'], cwd=d, check=True)
    subprocess.run([os.getenv('CC', 'cc'), '-std=c11', '-D_GNU_SOURCE', '-fPIC', '-shared',
                    '-O3', '-march=native', '-I.', 'mix.c', 'runtime.c', 'topology.c', 'ring.c',
                    'assets.S', 'local.c', 'output.c', '-ljansson', '-lm', '-o', str(d / 'mix.so')], check=True)
    lib = c.CDLL(str(d / 'mix.so'))
    ptr = c.c_void_p
    lib.mix_new.restype = ptr
    lib.mix_new.argtypes = [c.c_int]
    for f in [lib.mix_free, lib.mix_last_beat, lib.mix_frames]:
        f.argtypes = [ptr]
    lib.mix_request.argtypes = [ptr, c.c_int, c.c_int, c.c_int, Options]
    lib.mix_render.argtypes = [ptr, ptr, ptr, ptr, c.c_size_t]
    count, peak, current = 0, 0, 0
    with subprocess.Popen(['dotnet', str(d / 'bin/Release/net10.0/Reference.dll')],
                          stdout=subprocess.PIPE) as command:
        while header := command.stdout.read(32):
            hz, action, deck, fade, adaptive, n, beat, length = struct.unpack('<8i', header)
            if current != hz:
                if current:
                    lib.mix_free(m)
                m = lib.mix_new(hz)
                assert m
                current = hz
            a, b, expected = [command.stdout.read(n*8) for _ in range(3)]
            out = array.array('f', [0]) * (2*n)
            lib.mix_request(m, action, deck, fade, Options(4, 70, 60, bool(adaptive), True))
            lib.mix_render(m, a, b, out.buffer_info()[0], n)
            assert (lib.mix_last_beat(m), lib.mix_frames(m)) == (beat, length)
            delta = max(abs(x-y) for x,y in zip(memoryview(expected).cast('f'),out,strict=True))
            assert delta < 0.00005, (hz,action,delta)
            peak, count = max(peak, delta), count+2*n
        assert command.wait() == 0 and count > 0
    lib.mix_free(m)
    print(f'C and C# agree on {count:,} channel samples. Peak absolute error {peak:.3g}.')
