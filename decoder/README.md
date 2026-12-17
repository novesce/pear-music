# Pear Atmos

`pear-atmos` decodes the object audio in a local, unprotected TrueHD Atmos or
E-AC-3 JOC track and renders a two-channel WAV on the CPU. Choose `binaural`
for headphones or `stereo` for speakers. Rendering finishes before playback.
The helper has no account, network or GPU requirements.

## Build and run

Use Rust 1.99 or newer. Run these commands in the `decoder` directory.
The first build fetches the dependencies in [Cargo.lock](Cargo.lock).
MP4 and Matroska input also needs `ffmpeg` and `ffprobe` on your path.

```sh
cargo build --locked --release
./target/release/pear-atmos binaural "track.mka" "headphones.wav"
./target/release/pear-atmos stereo "track.ec3" "speakers.wav"
```

The three arguments are the render mode, input file and new output path.
A successful render exits with code 0 and prints one JSON line such as
`{"codec":"E-AC-3 JOC","frames":96512,"mode":"binaural"}`.
The other codec label is `TrueHD Atmos`. Each frame contains a left and a
right sample. Incorrect arguments return code 2. A failed render returns
code 1 with a diagnostic on standard error.

## Input and output

* Use a 48 kHz object track up to 30 minutes long. Raw `.ec3`, `.eac3`,
  `.thd`, `.truehd` and `.mlp` files must be smaller than 512 MiB.
* A `.mka`, `.mkv`, `.mp4`, `.m4a`, `.m4v` or `.mov` container may be up to
  16 GiB. The helper uses FFmpeg to copy one qualifying audio stream,
  preferring the first one marked Atmos. The extracted stream has the
  same limit as raw input. The demuxer accepts local files only.
* The decoder checks for actual object metadata and a clean decode.
  Ordinary stereo and surround tracks, faulty streams and unsupported
  object programs fail. The helper has no decryption path.
* Headphones use a virtual 7.1.4 layout with KEMAR ear responses and
  oadec's LFE gain. Speaker mode uses oadec's 2.0 Lo/Ro downmix.
  The WAV contains 48 kHz IEEE float32 samples. If the peak exceeds
  0.89, both channels receive the same constant attenuation.
* The output directory must exist and have space for the temporary
  render, an extracted stream for container input and a second WAV if
  attenuation is needed. Pear stages files in a private directory,
  checks every sample and publishes a new file with owner-only access
  on Linux. Existing files and symlinks are never overwritten.

## Verification

```sh
cargo fmt --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked --release
cargo test --locked --release -- --include-ignored
```

The last command also exercises the pinned oadec project's synthetic
TrueHD and JOC scenes, 5.1.2 height signals, plain 7.1 and stereo streams,
and corrupted data. It compares the raw renders with MP4 and Matroska
remuxes made by FFmpeg. The test locates the source checkout using
offline Cargo metadata. Set `OADEC_ROOT` to that checkout if your Cargo
cache cannot resolve the metadata offline.

## Source and credits

The packaged helper includes [third-party notices](THIRD-PARTY-NOTICES.txt)
for the Linux x86-64 Rust dependencies. After changing `Cargo.lock`, build
the helper with Cargo, review the dependency licenses, then regenerate and
check the notice in this directory. The generator reads the local Cargo
cache offline. Only maintainers regenerating notices need Python 3.

```sh
python3 notices.py > THIRD-PARTY-NOTICES.txt
git diff -- THIRD-PARTY-NOTICES.txt
```

* This helper is released under the project's [GPL-3.0-only](../LICENSE).
  Its file handling, checks and headphone rendering are adapted from
  [novesce's nap-atmos](https://github.com/novesce/nap/blob/dd4fd594ebdeaab7f37547632c3c45b0f6fcf1fa/nap-atmos/src/immersive.rs)
  under GPL-3.0-only. The helper builds independently of NAP.
* [oadec 0.14.0](https://github.com/blast1see/oadec/tree/9592dc198e078647ff8e9ea0c5ed90c45185571d)
  by blast1see supplies the GPL-3.0-only decoder and renderer.
  The FFmpeg tools are installed separately. This project ships no
  encoded test material.
* The [ear responses](assets/kemar-7.1.4.f32le) derive from the normal-pinna
  KEMAR measurements by **Bill Gardner and Keith Martin, MIT Media
  Laboratory, 1994**. See the [original data notice](assets/MIT-KEMAR-data.txt).
  The bank comes unchanged from [NAP's KEMAR export](https://github.com/novesce/nap/blob/dd4fd594ebdeaab7f37547632c3c45b0f6fcf1fa/THIRD_PARTY.md).
  It has 256 interleaved stereo taps at 48 kHz for each of 11 directions,
  in virtual 7.1.4 order excluding LFE. Its SHA-256 digest is
  `34dc3c0bf28a0bb4aa3f6288afd0c7621b32417d9f41696ef27711a4d24991e8`.
