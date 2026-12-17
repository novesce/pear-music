// SPDX-License-Identifier: GPL-3.0-only
use anyhow::{Context, Result, ensure};
use serde_json::{Value, json};
use std::{
    env, fs,
    path::{Path, PathBuf},
    process::Command,
};

const TOOL: &str = env!("CARGO_BIN_EXE_pear-atmos");

#[test]
fn failures_leave_no_audio_and_never_replace_an_existing_path() -> Result<()> {
    let dir = tempfile::tempdir()?;
    let folder = dir.path();
    fs::write(folder.join("bad.ec3"), [0; 4096])?;
    fs::write(folder.join("old.wav"), b"original")?;
    #[cfg(unix)]
    std::os::unix::fs::symlink("missing", folder.join("dangling.wav"))?;
    let before = fs::read_dir(folder)?.count();
    for (args, code) in [
        (vec![], 2),
        (vec!["unknown", "bad.ec3", "new.wav"], 2),
        (vec!["stereo", "bad.ec3", "old.wav"], 1),
        (vec!["stereo", "bad.ec3", "new.wav"], 1),
        (vec!["binaural", "bad.ec3", "new.mp3"], 1),
        (vec!["binaural", "bad.ec3", "dangling.wav"], 1),
        (
            vec!["binaural", "https://example.invalid/a.ec3", "new.wav"],
            1,
        ),
    ] {
        let result = Command::new(TOOL).current_dir(folder).args(args).output()?;
        assert_eq!(result.status.code(), Some(code));
        assert!(result.stdout.is_empty());
        assert!(!result.stderr.is_empty());
        assert_eq!(fs::read_dir(folder)?.count(), before);
        assert_eq!(fs::read(folder.join("old.wav"))?, b"original");
    }
    Ok(())
}

// Cargo already fetched this exact revision to build the decoder. Its
// synthetic scenes stay outside the app and the distributed source tree.
fn fixtures() -> Result<PathBuf> {
    if let Some(root) = env::var_os("OADEC_ROOT") {
        return Ok(PathBuf::from(root).join("crates"));
    }
    let metadata = Command::new(env!("CARGO"))
        .args(["metadata", "--format-version=1", "--offline", "--locked"])
        .output()?;
    ensure!(
        metadata.status.success(),
        "Set OADEC_ROOT to the pinned oadec checkout."
    );
    let value: Value = serde_json::from_slice(&metadata.stdout)?;
    let manifest = value["packages"]
        .as_array()
        .context("No packages")?
        .iter()
        .find(|p| p["name"] == "oadec-engine")
        .context("Missing oadec-engine")?["manifest_path"]
        .as_str()
        .context("Missing manifest path")?;
    Ok(Path::new(manifest)
        .ancestors()
        .nth(2)
        .context("Missing crates directory")?
        .to_owned())
}

fn decode(source: &Path, mode: &str, codec: &str, frames: u32) -> Result<Vec<u8>> {
    let dir = tempfile::tempdir()?;
    let output = dir.path().join("out file.wav");
    let mut command = Command::new(TOOL);
    command.arg(mode).arg(source).arg(&output);
    let result = command.output()?;
    ensure!(
        result.status.success(),
        "{source:?}: {}",
        String::from_utf8_lossy(&result.stderr)
    );
    assert_eq!(String::from_utf8_lossy(&result.stdout).lines().count(), 1);
    assert_eq!(
        serde_json::from_slice::<Value>(&result.stdout)?,
        json!({"codec":codec, "mode":mode, "frames":frames})
    );
    assert_eq!(fs::read_dir(dir.path())?.count(), 1);
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        assert_eq!(output.metadata()?.permissions().mode() & 0o777, 0o600);
    }
    let mut reader = hound::WavReader::open(&output)?;
    assert_eq!(reader.duration(), frames);
    assert_eq!(
        reader.spec(),
        hound::WavSpec {
            channels: 2,
            sample_rate: 48_000,
            bits_per_sample: 32,
            sample_format: hound::SampleFormat::Float
        }
    );
    let mut peak = 0f32;
    for sample in reader.samples::<f32>() {
        let sample = sample?;
        assert!(sample.is_finite());
        peak = peak.max(sample.abs());
    }
    assert!(peak > 0. && peak <= 0.890001);
    let bytes = fs::read(&output)?;
    assert_eq!(command.output()?.status.code(), Some(1));
    assert_eq!(fs::read(output)?, bytes);
    Ok(bytes)
}

#[test]
#[ignore = "requires the oadec fixture checkout, ffmpeg and ffprobe"]
fn synthetic_object_scenes() -> Result<()> {
    let sources = fixtures()?;
    let scenes = sources.join("oadec-cli/tests/fixtures");
    let tones = sources.join("oadec-eac3/tests/fixtures");
    let dir = tempfile::tempdir()?;
    let wav = dir.path().join("out.wav");
    let damaged = dir.path().join("damaged.ec3");
    let mut bytes = fs::read(scenes.join("authored-scene.ec3"))?;
    bytes[1024] ^= 1;
    fs::write(&damaged, bytes)?;
    for input in [
        damaged,
        tones.join("eac3-20-coupled.ec3"),
        tones.join("eac3-71-tones.ec3"),
        scenes.join("truehd-20-44k.thd"),
        scenes.join("mlp-quad-48k.mlp"),
    ] {
        let result = Command::new(TOOL)
            .arg("stereo")
            .arg(input)
            .arg(&wav)
            .output()?;
        assert_eq!(result.status.code(), Some(1));
        assert!(!wav.exists() && result.stdout.is_empty());
    }
    for (raw, container, codec, frames) in [
        ("authored-scene.ec3", "JOC track.mp4", "E-AC-3 JOC", 96512),
        (
            "authored-scene.mlp",
            "TrueHD track.mka",
            "TrueHD Atmos",
            96000,
        ),
    ] {
        let input = scenes.join(raw);
        let remux = dir.path().join(container);
        let status = Command::new("ffmpeg")
            .args(["-nostdin", "-v", "error", "-i"])
            .arg(&input)
            .args(["-map", "0:a:0", "-c:a", "copy"])
            .arg(&remux)
            .status()?;
        assert!(status.success());
        let headphones = decode(&input, "binaural", codec, frames)?;
        let speakers = decode(&input, "stereo", codec, frames)?;
        assert!(headphones != speakers);
        assert!(headphones == decode(&remux, "binaural", codec, frames)?);
        assert!(speakers == decode(&remux, "stereo", codec, frames)?);
    }
    let heights = tones.join("joc-512-tones.ec3");
    for mode in ["binaural", "stereo"] {
        decode(&heights, mode, "E-AC-3 JOC", 36608)?;
    }
    Ok(())
}
