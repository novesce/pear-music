// SPDX-License-Identifier: GPL-3.0-only
use std::{env, path::Path, process::ExitCode};

mod render;

const USAGE: &str = "Usage: pear-atmos <binaural|stereo> INPUT OUTPUT.wav";

fn main() -> ExitCode {
    let args: Vec<_> = env::args_os().skip(1).collect();
    let [mode, input, output] = args.as_slice() else {
        eprintln!("{USAGE}");
        return ExitCode::from(2);
    };
    let mode = match mode.to_str() {
        Some("binaural") => render::Mode::Binaural,
        Some("stereo") => render::Mode::Stereo,
        _ => {
            eprintln!("{USAGE}");
            return ExitCode::from(2);
        }
    };
    match render::render(Path::new(input), Path::new(output), mode) {
        Ok(details) => {
            println!("{details}");
            ExitCode::SUCCESS
        }
        Err(error) => {
            eprintln!("pear-atmos: {error:#}");
            ExitCode::FAILURE
        }
    }
}
