# Rebuild Pear’s glass renderer

The conversion covers Pear’s five glass looks for the sidebar, player and dialogs.
It reads [SaMaili’s Linux renderer](https://github.com/SaMaili/liquid-glass-renderer/tree/255d1a1412f5eae789fd0a5bf3444fd57b378b59)
at a fixed revision. Normal Pear builds use the checked-in C# and embedded GLSL.
Only the developer tools compile the original Rust renderer.

## Run the conversion

Use a trusted checkout on little-endian Linux with Python 3, Cargo, rustc
with edition 2024 support, the .NET 10 SDK, the GL and EGL development
libraries and a driver with OpenGL 4.5. Run from the Pear repository root.

```sh
git clone https://github.com/SaMaili/liquid-glass-renderer.git build/liquid-glass-renderer
git -C build/liquid-glass-renderer checkout --detach 255d1a1412f5eae789fd0a5bf3444fd57b378b59
python3 tools/glass/convert.py build/liquid-glass-renderer --verify
```

Use `--check --verify` to fail on a stale generated file without replacing it.
Use `--target /path/to/cache` to reuse a separate Cargo build. Verification
renders generated patterns in memory, without opening the player or reading
a music profile. Both renderers use the same driver for each comparison.
To select the device explicitly on a GLVND system, set
`__EGL_VENDOR_LIBRARY_FILENAMES` to the driver's JSON file. Set
`LIBGL_ALWAYS_SOFTWARE=1` for Mesa llvmpipe or `0` for hardware.

## What changes when regenerating

* `bindings.py` converts the GL and EGL declarations, constants and default
  vertex program in `gl.rs` and `lib.rs` into `src/GlassGL.g.cs`.
* `materials.rs` resolves light and dark recipes. **Regular** (`Default` in
  code) uses the regular, dock and popover roles. **Clear**, **Frosted**,
  **Vivid** and **Crystal** override the material for all three roles.
  `materials.py` specializes them at 96 points and 1× raster scale.
  `src/GlassMaterial.g.cs` computes diffusion, raster-dependent values
  and mip counts in C#.
* `convert.py` translates the equal-radius continuous rectangle branch,
  sRGB transfer functions and opaque source-over composition into
  `src/GlassPass.g.cs`. It extracts the shape vertex shader and copies
  the three fragment programs referenced by that Rust path verbatim.
  The crate declares MIT in its [manifest](https://github.com/SaMaili/liquid-glass-renderer/blob/255d1a1412f5eae789fd0a5bf3444fd57b378b59/rust/glass-core/Cargo.toml).
  See the [license](../../third_party/liquid-glass-core/LICENSE).
* The hand-maintained C# in `GlassDevice.cs` and `GlassPipeline.cs` handles
  resource lifetime, cancellation, downsampling, shading and composition.
  Other Rust scenes, text, animation and multi-shape union are outside this
  converter's scope. Review those specializations when changing the pin.

## What the checks cover

`--verify` compares packed material bytes and mip counts for 33,864 inputs,
including every integer diffusion setting from 0% to 100% for all five
looks, three roles and both appearances.

The pixel test uses `reference.rs` to render 102 frames with the original
Rust `Frame::render_groups`. It compares every channel with the C# output
at full intensity and zero accent tint, before Avalonia clips or scales
the panel. Eight panel sizes cover gradients, noise, sharp edges and
fractional radii. Two small panels exercise all five looks to keep the
test lightweight. A one-bit difference fails the check. Results can vary
between drivers.

After `./build.sh`, run `tools/glass/check-flash.sh` to test the desktop UI.
This requires Xvfb, xauth, xdotool, FFmpeg, Python 3 and a D-Bus session
launcher. It uses a temporary home, private bus and virtual display.
It clicks History, Downloads and Shuffle, checks that those controls changed,
and compares two otherwise static areas over 120 frames.

For this revision, both the RTX 5050 Laptop GPU and Mesa llvmpipe
matched all 4,799,976 reference pixels over 102 frames per driver.
The 33,864 material cases matched byte for byte, including blur counts.
These checks cover the shared shader pipeline. Pear's final accent tint,
window composition and reduced CPU fallback are separate.
