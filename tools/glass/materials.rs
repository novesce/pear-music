// SPDX-License-Identifier: GPL-3.0-only
//! Resolve Pear's three surfaces using the upstream liquid-glass-core crate.
//! Standalone input lines: "Regular Light 800 600". Each binary output record
//! is the 320-byte uniform, the 28-byte extension and one u32 LE mip count.
use liquid_glass_core::{
    Result, Size,
    material::{
        BackgroundStyle,
        recipe::{PreparedSdrMaterial, RecipeRole, SdrRecipe},
        spec::Dimensions,
    },
    overlay::Appearance,
    scene::MaterialKind,
};
use std::io::{self, BufRead, Write};

pub fn resolve(
    width: u32,
    height: u32,
    light: bool,
    role: RecipeRole,
) -> Result<PreparedSdrMaterial> {
    let appearance = if light {
        Appearance::Light
    } else {
        Appearance::Dark
    };
    // Match the material on narrow and wide panels. The recipe's optical
    // control size is fixed in points, while the raster remains dynamic.
    let recipe = SdrRecipe {
        role,
        appearance,
        dimensions: Dimensions {
            minimum: Some(96.0),
            largest_area_minimum: Some(96.0),
        },
        diffusion: 0.5,
        tint: None,
        style: BackgroundStyle::default(),
    };
    recipe.build_for_raster(Size::new(width, height)?, 1.0, None)
}

#[allow(dead_code)] // Also included as a module by the rendering reference.
fn main() -> std::result::Result<(), Box<dyn std::error::Error>> {
    let mut out = io::BufWriter::new(io::stdout().lock());
    for line in io::stdin().lock().lines() {
        let line = line?;
        let words: Vec<_> = line.split_whitespace().collect();
        let [role, appearance, width, height] = words[..] else {
            return Err("Expected role, appearance, width and height".into());
        };
        let role = match role {
            "Regular" => RecipeRole::Regular,
            "Dock" => RecipeRole::Dock,
            "Popover" => RecipeRole::Popover,
            _ => return Err("Invalid role".into()),
        };
        let light = match appearance {
            "Light" => true,
            "Dark" => false,
            _ => return Err("Invalid appearance".into()),
        };
        let prepared = resolve(width.parse()?, height.parse()?, light, role)?;
        let packed = prepared.material.material(MaterialKind::All)?;
        out.write_all(packed.uniforms)?;
        out.write_all(packed.extension)?;
        out.write_all(&prepared.blur_levels.to_le_bytes())?;
    }
    out.flush()?;
    Ok(())
}
