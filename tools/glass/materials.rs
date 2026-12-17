// SPDX-License-Identifier: GPL-3.0-only
//! Resolve Pear's surfaces using the upstream liquid-glass-core crate.
//! Input lines: "Regular Light 800 600 [Default 50]". Each binary output
//! record is the 320-byte uniform, 28-byte extension and u32 LE mip count.
use liquid_glass_core::{
    Result, Size,
    material::{
        BackgroundStyle, YccColor,
        recipe::{LayerEffects, PreparedSdrMaterial, RecipeRole, SdrRecipe},
        spec::Dimensions,
    },
    overlay::Appearance,
    scene::MaterialKind,
};
use std::io::{self, BufRead, Write};

#[derive(Clone, Copy, Debug, Default)]
pub enum Look {
    #[default]
    Default,
    Clear,
    Frosted,
    Vivid,
    Crystal,
}

#[allow(dead_code)]
pub fn resolve(
    width: u32,
    height: u32,
    light: bool,
    role: RecipeRole,
) -> Result<PreparedSdrMaterial> {
    resolve_look(width, height, light, role, Look::Default, 50)
}

pub fn resolve_look(
    width: u32,
    height: u32,
    light: bool,
    role: RecipeRole,
    look: Look,
    diffusion: u8,
) -> Result<PreparedSdrMaterial> {
    let appearance = if light {
        Appearance::Light
    } else {
        Appearance::Dark
    };
    let diffusion = f32::from(diffusion) / 100.0;
    let mut style = BackgroundStyle::default();
    let mut layer = LayerEffects::default();
    let role = match look {
        Look::Default => role,
        Look::Clear => RecipeRole::Clear,
        Look::Frosted => {
            layer.blur_radius = Some(16.0);
            RecipeRole::Regular
        }
        Look::Vivid => {
            style.refraction_gain = 1.35;
            RecipeRole::AppIcons
        }
        Look::Crystal => {
            // Start with the switch's prismatic knob from controls.rs.
            // At 50% diffusion match the standard clear blur radius.
            style.refraction_gain = 3.4;
            style.key_fill_amount = Some(0.0);
            layer = LayerEffects {
                specular: false,
                highlight_offset: Some(0.0),
                shadow_opacity: Some(0.0),
                blur_radius: Some(0.18 + 1.14 * diffusion),
                refraction_depth: Some(1.0),
                aberration_amount: Some(14.0),
                aberration_height: Some(16.0),
            };
            RecipeRole::Clear
        }
    };
    // The optical control size stays fixed while the raster remains dynamic.
    let recipe = SdrRecipe {
        role,
        appearance,
        dimensions: Dimensions {
            minimum: Some(96.0),
            largest_area_minimum: Some(96.0),
        },
        diffusion,
        tint: None,
        style,
    };
    recipe.build_with_layer_effects(Size::new(width, height)?, 1.0, None, layer)
}

// Regular and Popover share the same face before diffusion. Export the
// unrounded YCC basis so C# can apply the fill before binary16 packing.
fn basis(light: bool) -> Result<Vec<u8>> {
    let (white, black, saturation) = if light {
        (1.03, 0.4, 1.2)
    } else {
        (1.125, 0.125, 1.3)
    };
    let matrix = YccColor {
        white,
        black,
        saturation,
        fill: [0.0; 4],
    }
    .matrix()?;
    let mut bytes = Vec::new();
    for row in &matrix[..3] {
        for i in [0, 1, 2, 4] {
            bytes.extend_from_slice(&row[i].to_le_bytes());
        }
    }
    Ok(bytes)
}

#[allow(dead_code)] // Also included as a module by the rendering reference.
fn main() -> std::result::Result<(), Box<dyn std::error::Error>> {
    let mut out = io::BufWriter::new(io::stdout().lock());
    if std::env::args().nth(1).as_deref() == Some("--basis") {
        out.write_all(&basis(false)?)?;
        out.write_all(&basis(true)?)?;
        return Ok(out.flush()?);
    }
    for line in io::stdin().lock().lines() {
        let line = line?;
        let words: Vec<_> = line.split_whitespace().collect();
        let [role, appearance, width, height, tail @ ..] = &words[..] else {
            return Err("Expected role, appearance, width and height".into());
        };
        let role = match *role {
            "Regular" => RecipeRole::Regular,
            "Dock" => RecipeRole::Dock,
            "Popover" => RecipeRole::Popover,
            _ => return Err("Invalid role".into()),
        };
        let light = match *appearance {
            "Light" => true,
            "Dark" => false,
            _ => return Err("Invalid appearance".into()),
        };
        let (look, diffusion) = match tail {
            [] => (Look::Default, 50),
            [name, amount] => (
                match *name {
                    "Default" => Look::Default,
                    "Clear" => Look::Clear,
                    "Frosted" => Look::Frosted,
                    "Vivid" => Look::Vivid,
                    "Crystal" => Look::Crystal,
                    _ => return Err("Invalid glass look".into()),
                },
                amount.parse()?,
            ),
            _ => return Err("Expected look and diffusion".into()),
        };
        let prepared = resolve_look(
            width.parse()?,
            height.parse()?,
            light,
            role,
            look,
            diffusion,
        )?;
        let packed = prepared.material.material(MaterialKind::All)?;
        out.write_all(packed.uniforms)?;
        out.write_all(packed.extension)?;
        out.write_all(&prepared.blur_levels.to_le_bytes())?;
    }
    out.flush()?;
    Ok(())
}
