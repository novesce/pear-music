// SPDX-License-Identifier: GPL-3.0-only
//! Adapted from novesce's nap-atmos CPU renderer. See ../README.md.
use anyhow::{Context, Result, bail, ensure};
use oadec_engine::{
    Format,
    api::Source,
    damf,
    hrir::Hrir,
    integrity::Verdict,
    output::{Container, PcmForm},
    render::{LFE_DB, RenderTo, virtual_layout},
};
use oadec_render::{Direction, HrirSet, binaural::nominal_direction};
use serde_json::{Value, json};
use std::{
    fs,
    io::{self, BufWriter},
    path::Path,
    process::{Command, Stdio},
};
use tempfile::NamedTempFile;

#[derive(Clone, Copy)]
pub(crate) enum Mode {
    Binaural,
    Stereo,
}

const RATE: u32 = 48_000;
const MAX_SECONDS: u32 = 30 * 60;
const MAX_TRACK: u64 = 512 * 1024 * 1024;
const MAX_CONTAINER: u64 = 16 * 1024 * 1024 * 1024;
const NO_OBJECTS: &str =
    "No supported Atmos objects found. Choose a TrueHD Atmos or E-AC-3 JOC track.";

// The KEMAR bank contains one interleaved stereo pair per non-LFE speaker,
// each with 256 taps in oadec's virtual 7.1.4 order. See ../README.md.
fn headphones() -> Result<Hrir> {
    let directions = virtual_layout()
        .speakers
        .iter()
        .filter(|s| !s.lfe)
        .map(|s| {
            let (azimuth, elevation) = nominal_direction(s).context("Unknown virtual speaker")?;
            Ok(Direction {
                azimuth,
                elevation,
                distance: 1.,
            })
        })
        .collect::<Result<Vec<_>>>()?;
    let samples = include_bytes!("../assets/kemar-7.1.4.f32le")
        .as_chunks::<4>()
        .0
        .iter()
        .map(|word| f32::from_le_bytes(*word))
        .collect();
    Ok(Hrir {
        set: HrirSet::new(RATE, 256, directions, samples)?,
        name: "KEMAR 7.1.4".to_owned(),
        source: "MIT KEMAR normal pinna".to_owned(),
        license: "Bill Gardner and Keith Martin, MIT Media Laboratory, 1994".to_owned(),
    })
}

// Choose an explicit file demuxer so a mislabeled file cannot open a
// playlist or request remote media. Both tools receive an absolute path.
fn demux(input: &Path, kind: &str, dir: &Path) -> Result<NamedTempFile> {
    let flags = [
        "-v",
        "error",
        "-protocol_whitelist",
        "file",
        "-max_streams",
        "128",
        "-f",
        kind,
        "-i",
    ];
    let info = Command::new("ffprobe")
        .args([
            "-select_streams",
            "a",
            "-show_entries",
            "stream=index,codec_name,profile,codec_tag_string,sample_rate,duration",
            "-of",
            "json",
        ])
        .args(flags)
        .arg(input)
        .stdin(Stdio::null())
        .stderr(Stdio::null())
        .output()
        .context("Run ffprobe from the ffmpeg package")?;
    ensure!(
        info.status.success(),
        "Cannot read this local media container"
    );
    let metadata: Value = serde_json::from_slice(&info.stdout)?;
    // A declared Atmos profile helps select among alternative language
    // tracks. The actual bitstream must still pass oadec's object decoder.
    let stream = metadata["streams"]
        .as_array()
        .context(NO_OBJECTS)?
        .iter()
        .filter(|s| matches!(s["codec_name"].as_str(), Some("eac3" | "truehd")))
        .filter(|s| !matches!(s["codec_tag_string"].as_str(), Some("enca" | "drms")))
        .filter(|s| s["sample_rate"] == "48000")
        .min_by_key(|s| !s["profile"].as_str().unwrap_or_default().contains("Atmos"))
        .context("No unprotected 48 kHz E-AC-3 or TrueHD track in this file")?;
    if let Some(duration) = stream["duration"]
        .as_str()
        .and_then(|s| s.parse::<f64>().ok())
    {
        ensure!(
            duration <= f64::from(MAX_SECONDS),
            "Choose a track up to 30 minutes long"
        );
    }
    let index = stream["index"]
        .as_u64()
        .context("Missing audio track index")?;
    let track = NamedTempFile::new_in(dir)?;
    let status = Command::new("ffmpeg")
        .args(["-nostdin", "-xerror"])
        .args(flags)
        .arg(input)
        .args([
            "-map",
            &format!("0:{index}"),
            "-c:a",
            "copy",
            "-f",
            stream["codec_name"].as_str().context(NO_OBJECTS)?,
            "-fs",
            &MAX_TRACK.to_string(),
            "-t",
            &(MAX_SECONDS + 1).to_string(),
            "pipe:1",
        ])
        .stdin(Stdio::null())
        .stdout(Stdio::from(track.as_file().try_clone()?))
        .stderr(Stdio::null())
        .status()
        .context("Run ffmpeg to extract the local track")?;
    ensure!(
        status.success(),
        "Cannot extract the unprotected audio track"
    );
    Ok(track)
}

fn inspect(input: &Path) -> Result<&'static str> {
    let len = fs::metadata(input)?.len();
    ensure!(
        len > 0 && len < MAX_TRACK,
        "Audio track must be nonempty and smaller than 512 MiB"
    );
    let source = Source::file(input);
    let probe = oadec_engine::probe(&source)?;
    let report = probe.report.json()?.context(NO_OBJECTS)?;
    let (codec, hz, seconds) = match probe.format {
        // A JOC programme can have an AC-3-compatible first frame.
        // Check the actual JOC payloads and require a successful object
        // decode, rather than inferring object audio from the core codec.
        Format::Eac3 | Format::Ac3 => {
            let count = report["joc"]["objects_per_payload"]
                .as_array()
                .context(NO_OBJECTS)?
                .iter()
                .filter_map(Value::as_u64)
                .max();
            ensure!(
                count.is_some_and(|n| n > 0)
                    && report["joc"]["parsed"].as_u64().is_some_and(|n| n > 0)
                    && report["joc"]["errors"] == 0
                    && report["emdf"]["oamd_ok"].as_u64().is_some_and(|n| n > 0)
                    && report["emdf"]["oamd_errors"] == 0,
                NO_OBJECTS
            );
            ("E-AC-3 JOC", &report["sample_rate"], &report["duration"])
        }
        Format::TrueHd => {
            ensure!(report["has_16ch_presentation"] == true, NO_OBJECTS);
            // A presentation flag alone does not prove that the file carries
            // a valid object timeline. Verify the actual OAMD payloads.
            let metadata = oadec_engine::api::oamd(&source)?;
            let summary = metadata.json()?;
            ensure!(
                metadata.clean()
                    && summary["payloads"].as_u64().is_some_and(|n| n > 0)
                    && summary["program"]["objects"]
                        .as_u64()
                        .is_some_and(|n| n > 0),
                NO_OBJECTS
            );
            (
                "TrueHD Atmos",
                &report["sampling_frequency"],
                &report["duration_seconds"],
            )
        }
        _ => bail!(NO_OBJECTS),
    };
    ensure!(hz == RATE, "Choose a 48 kHz track");
    ensure!(
        seconds
            .as_f64()
            .is_some_and(|n| n > 0. && n <= f64::from(MAX_SECONDS)),
        "Choose a track up to 30 minutes long"
    );
    Ok(codec)
}

fn decode(input: &Path, output: &Path, mode: Mode) -> Result<Value> {
    let codec = inspect(input)?;
    let form = PcmForm::of(Container::Wav);
    let (mode, target) = match mode {
        Mode::Binaural => (
            "binaural",
            RenderTo::binaural(headphones()?, Some(LFE_DB), form),
        ),
        Mode::Stereo => (
            "stereo",
            RenderTo::speakers(
                oadec_render::layout("2.0").context("Missing stereo layout")?,
                form,
            ),
        ),
    };
    let source = Source::file(input);
    let options = damf::Options {
        render: Some(target),
        ..Default::default()
    };
    let delivery = oadec_engine::decode_objects(&source, output, &options, &mut io::sink())?;
    let findings = delivery.findings()?;
    ensure!(
        findings.verdict() == Verdict::Clean,
        "Damaged or incomplete object track"
    );
    Ok(json!({"codec": codec, "mode": mode}))
}

/// Stage beside the destination for an atomic, no-overwrite publication.
pub(crate) fn render(input: &Path, output: &Path, mode: Mode) -> Result<Value> {
    let dir = output
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or_else(|| Path::new("."));
    ensure!(dir.is_dir(), "Output folder does not exist");
    ensure!(
        output
            .extension()
            .is_some_and(|s| s.eq_ignore_ascii_case("wav")),
        "Output must be a new .wav file"
    );
    ensure!(
        output
            .symlink_metadata()
            .is_err_and(|e| e.kind() == io::ErrorKind::NotFound),
        "Output already exists"
    );
    let input = input.canonicalize().context("Open a local audio file")?;
    let source = fs::metadata(&input)?;
    ensure!(
        source.is_file() && source.len() <= MAX_CONTAINER,
        "Choose a regular file up to 16 GiB"
    );
    let ext = input
        .extension()
        .and_then(|x| x.to_str())
        .unwrap_or_default()
        .to_ascii_lowercase();
    // oadec opens its output by path. Stage in a private directory on
    // the destination filesystem before publishing with no-clobber.
    let mut staging = tempfile::Builder::new();
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        staging.permissions(fs::Permissions::from_mode(0o700));
    }
    let staging = staging.prefix(".pear-atmos-").tempdir_in(dir)?;
    let dir = staging.path();
    let track = match ext.as_str() {
        "thd" | "truehd" | "mlp" | "eac3" | "ec3" => None,
        "mkv" | "mka" => Some(demux(&input, "matroska", dir)?),
        "mp4" | "m4v" | "m4a" | "mov" => Some(demux(&input, "mov", dir)?),
        _ => bail!("Choose a local E-AC-3, TrueHD, MP4 or Matroska file"),
    };
    let wav = NamedTempFile::new_in(dir)?;
    let details = decode(
        track.as_ref().map_or(input.as_path(), |t| t.path()),
        wav.path(),
        mode,
    )?;
    drop(track);
    publish(wav, output, details)
}

fn publish(wav: NamedTempFile, output: &Path, mut details: Value) -> Result<Value> {
    let mut reader = hound::WavReader::open(wav.path())?;
    let spec = reader.spec();
    let frames = reader.duration();
    ensure!(
        spec.channels == 2
            && spec.sample_rate == RATE
            && spec.bits_per_sample == 32
            && spec.sample_format == hound::SampleFormat::Float
            && (1..=MAX_SECONDS * RATE).contains(&frames),
        "Invalid stereo output"
    );
    // Float object mixes can exceed full scale. Attenuate both channels by
    // one constant factor only when necessary, preserving dynamics.
    let mut peak = 0.0f32;
    for sample in reader.samples::<f32>() {
        let x = sample?;
        ensure!(x.is_finite(), "Non-finite audio sample");
        peak = peak.max(x.abs());
    }
    let gain = 0.89 / peak.max(0.89);
    let ready = if gain < 1. {
        reader.seek(0)?;
        let reduced = NamedTempFile::new_in(wav.path().parent().context("Missing render folder")?)?;
        let mut writer = hound::WavWriter::new(BufWriter::new(reduced.as_file()), spec)?;
        for sample in reader.samples::<f32>() {
            writer.write_sample(sample? * gain)?;
        }
        writer.finalize()?;
        reduced
    } else {
        wav
    };
    ready.persist_noclobber(output)?;
    details["frames"] = frames.into();

    Ok(details)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn invalid_input_never_publishes_a_partial_track_or_replaces_a_file() -> Result<()> {
        let tmp = tempfile::tempdir()?;
        let source = tmp.path().join("damaged.ec3");
        let dest = tmp.path().join("song.wav");
        fs::write(&source, [0u8; 4096])?;
        assert!(render(&source, &dest, Mode::Binaural).is_err());
        assert!(!dest.exists());
        assert_eq!(fs::read_dir(tmp.path())?.count(), 1);
        assert!(render(tmp.path(), &dest, Mode::Binaural).is_err());
        fs::write(&dest, b"keep this")?;
        assert!(render(&source, &dest, Mode::Binaural).is_err());
        assert_eq!(fs::read(dest)?, b"keep this");
        Ok(())
    }

    #[test]
    fn peak_protection_preserves_channel_balance_and_never_boosts_quiet_tracks() -> Result<()> {
        assert_eq!(headphones()?.set.directions().len(), 11);
        let dir = tempfile::tempdir()?;
        for (i, peak) in [0.3_f32, 1.2, f32::NAN].into_iter().enumerate() {
            let file = NamedTempFile::new_in(dir.path())?;
            let mut writer = hound::WavWriter::new(
                file.as_file(),
                hound::WavSpec {
                    channels: 2,
                    sample_rate: RATE,
                    bits_per_sample: 32,
                    sample_format: hound::SampleFormat::Float,
                },
            )?;
            for x in [peak, 0., 0., -peak * 0.5] {
                writer.write_sample(x)?;
            }
            writer.finalize()?;
            let out = dir.path().join(format!("test-{i}.wav"));
            let result = publish(file, &out, json!({}));
            if !peak.is_finite() {
                assert!(result.is_err() && !out.exists());
                continue;
            }
            assert_eq!(result?["frames"], 2);
            let actual = hound::WavReader::open(out)?
                .into_samples::<f32>()
                .collect::<Result<Vec<_>, _>>()?;
            let target = peak.min(0.89);
            assert!((actual[0] - target).abs() < 1e-6 && (actual[3] + target * 0.5).abs() < 1e-6);
            assert_eq!(actual[1..3], [0., 0.]);
        }
        Ok(())
    }
}
