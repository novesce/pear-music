// SPDX-License-Identifier: GPL-3.0-only
//! Render Pear's panel cases through the upstream Rust renderer.
//! Each little-endian record contains width, height, radius, a count and
//! list of (look, diffusion) byte pairs, the source raster, then six
//! composited rasters per pair. All pixels are 0xAARRGGBB.
mod materials;

use liquid_glass_core::{
    Renderer,
    frame::Frame,
    material::recipe::RecipeRole,
    raster::{Scale, Viewport},
    scene::{Backdrop, Group, MaterialKind},
    shape::{Rectangle, affine_rectangle},
};
use materials::Look;
use std::{
    env, fs,
    io::{BufWriter, Write},
    path::Path,
};

#[derive(Clone, Copy)]
enum Pattern {
    Gradient,
    Checks,
    Noise,
    Line,
}

fn pixel(pattern: Pattern, x: u32, y: u32, width: u32, height: u32) -> [u8; 4] {
    let u = x * 255 / (width - 1);
    let v = y * 255 / (height - 1);
    let [r, g, b] = match pattern {
        Pattern::Gradient => [u, v, 255 - (u + v) / 2],
        Pattern::Checks => {
            if (x / 7 + y / 5) % 2 == 0 {
                [255, 64, 0]
            } else {
                [0, 23, 255]
            }
        }
        Pattern::Noise => {
            let n = (x + y * width).wrapping_mul(0x9e37_79b9);
            [n >> 24, (n >> 16) & 255, (n >> 8) & 255]
        }
        Pattern::Line => [u ^ v, if y == height / 3 { 255 } else { 0 }, 255 - u],
    };
    [r as u8, g as u8, b as u8, 255]
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let mut args = env::args_os().skip(1);
    let directory = args.next().ok_or("expected fixture directory")?;
    if args.next().is_some() {
        return Err("expected just one fixture directory".into());
    }
    fs::create_dir_all(&directory)?;
    let path = Path::new(&directory).join("reference.bin");
    let mut out = BufWriter::new(fs::File::create(path)?);
    // Keep the original default on every panel. Exercise each look on the
    // checkerboard and a diffusion limit on the smallest panel, reusing
    // their source rasters and GL contexts.
    const BASE: &[(Look, u8)] = &[(Look::Default, 50)];
    const PRESETS: &[(Look, u8)] = &[
        (Look::Default, 50),
        (Look::Clear, 20),
        (Look::Frosted, 85),
        (Look::Vivid, 45),
        (Look::Crystal, 0),
    ];
    const LIMITS: &[(Look, u8)] = &[
        (Look::Default, 50),
        (Look::Default, 0),
        (Look::Clear, 100),
        (Look::Frosted, 0),
        (Look::Vivid, 100),
        (Look::Crystal, 100),
    ];
    let cases = [
        (172, 94, 22.5_f32, Pattern::Gradient, BASE),
        (105, 77, 32.75, Pattern::Checks, PRESETS),
        (64, 143, 23.0, Pattern::Noise, BASE),
        (379, 82, 27.25, Pattern::Line, BASE),
        (41, 25, 11.875, Pattern::Line, LIMITS),
        (222, 837, 28.75, Pattern::Gradient, BASE),
        (1520, 112, 35.0, Pattern::Checks, BASE),
        (647, 527, 32.5, Pattern::Noise, BASE),
    ];
    out.write_all(b"LGF2")?;
    out.write_all(&(cases.len() as u32).to_le_bytes())?;
    for (width, height, radius, pattern, settings) in cases {
        let viewport = Viewport::new(width, height, Scale::One)?;
        let mut renderer = Renderer::new(viewport.pixels())?;
        let shape = affine_rectangle(
            viewport,
            Rectangle {
                origin: [0.0; 2],
                size: [width.into(), height.into()],
                radii: [radius.into(); 4],
                continuous: true,
            },
            [1.0, 0.0, 0.0, 1.0, 0.0, 0.0],
        )?;
        out.write_all(&width.to_le_bytes())?;
        out.write_all(&height.to_le_bytes())?;
        out.write_all(&radius.to_le_bytes())?;
        out.write_all(&[settings.len() as u8])?;
        for &(look, diffusion) in settings {
            out.write_all(&[look as u8, diffusion])?;
        }
        let mut source = Vec::with_capacity(viewport.pixels().pixels());
        for y in 0..height {
            for x in 0..width {
                let rgba @ [r, g, b, a] = pixel(pattern, x, y, width, height);
                out.write_all(&[b, g, r, a])?;
                source.push(rgba.map(|v| f32::from(v) / 255.0));
            }
        }
        let original = Frame::new(viewport, source)?;
        for &(look, diffusion) in settings {
            for role in [RecipeRole::Regular, RecipeRole::Dock, RecipeRole::Popover] {
                for light in [false, true] {
                    let mut frame = original.clone();
                    let prepared =
                        materials::resolve_look(width, height, light, role, look, diffusion)?;
                    let group = Group {
                        shapes: &[shape],
                        shape_tags: &[],
                        tints: &[],
                        material: prepared.material.material(MaterialKind::All)?,
                        opacity: 1.0,
                        smoothness: 0.0,
                        blur_levels: prepared.blur_levels,
                    };
                    frame.render_groups(&mut renderer, Backdrop::Original, &[group])?;
                    for pixel in frame.pixels() {
                        if !pixel.iter().all(|v| v.is_finite()) {
                            return Err("non-finite reference pixel".into());
                        }
                        let [r, g, b, a] = pixel.map(|v| (v.clamp(0.0, 1.0) * 255.0).round() as u8);
                        out.write_all(&[b, g, r, a])?;
                    }
                }
            }
        }
    }
    out.flush()?;
    Ok(())
}
