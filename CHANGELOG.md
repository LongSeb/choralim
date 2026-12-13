# Changelog

All notable changes to **Choralim** will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

---

## [Unreleased]

### Added
- **Tuner & Calibrate** shows the nearest chromatic pitch before and after calibration. During calibration it guides each pluck and explains problems with level, noise, pitch and ringing.
- In **Record**, choose one string for a single-string exercise or keep **All strings** for normal playing. The CLI accepts the same choice with `--string 3`, for example.
- The guitar benchmark can compare microphone and pickup recordings of the same performances.
- The standalone recording preview captures up to two minutes of mono dry input. Stopping starts background transcription using the recording-time tuning. Playback and WAV export retain the original sound.
- The tab editor supports fret changes, alternate fingerings, delete, undo, redo, ASCII copy and per-string MIDI export.
- The M1.3 command-line tool analyzes mono guitar WAVs offline and returns timed notes with string, fret, confidence and alternate positions. It accepts saved calibration profiles or tuning presets.
- The transcription engine supports optional ONNX Runtime inference. The default build uses the DSP detector. Trained weights are separate.
- The benchmark evaluator checks onset F1, pitch F1 and string/fret accuracy against labeled takes.
- The native app and DAW insert can calibrate six- and seven-string guitars from dry input. The guided session measures the noise floor, checks open-string plucks and offers a fretted verification pass at the 12th fret.
- Local `*.choralim-profile.json` files store per-string pitch, inharmonicity, pickup and envelope measurements. The DAW insert can recall a calibrated profile from project state.
- The standalone app has input channel, audio device, sample rate and buffer controls.
- Catch2 coverage includes synthetic guitar signals, profile round trips, dry passthrough and allocation checks on the audio thread.

### Fixed
- Transcription checks for duplicate pitches and ringing resonances. Held notes now end when the next fingering needs their string or exceeds the hand's reach or finger limit.
- Removed two invalid job conditions that prevented GitHub Actions from starting CI. The macOS Universal build now runs on macOS 15.

### Planned
- Project recall, punch-in, technique annotations, Guitar Pro and MusicXML export.
- Out-of-process VST3/AU plugin host worker with automatic crash bypass and Plugin Delay Compensation (PDC).
- RTSan verification and the `Choralim-Bench-Mini` golden-WAV CI gate.

---

## [0.1.0-proposal] - 2026-12-12

Initial commercial-grade open-source architecture proposal, interactive studio prototype, and QA/release governance baseline for **Choralim**.

### Added
- **QA & Release Engineering Plan** (`docs/qa/QA_AND_RELEASE_PLAN.md`): Defined `Choralim-Bench v1` multi-guitar acoustic benchmark corpus, quantitative accuracy release gates (Onset F1 ≥ 95%, Pitch F1 ≥ 96%, Calibrated String+Fret Accuracy ≥ 92%, Technique F1 ≥ 85%), 8-hour zero-dropout real-time soak protocol, third-party VST3/AU crash-isolation matrix, macOS Universal signing/notarization & Windows Authenticode pipelines, and 4-layer automated test pyramid.
- **Open-Source Governance & Licensing:** Added Apache-2.0 `LICENSE`, `CONTRIBUTING.md` (including real-time safety & anti-slop UI bar), `CODE_OF_CONDUCT.md` (Contributor Covenant v2.1), `SECURITY.md` (disclosure policy & audio plugin sandboxing notes), and `CHANGELOG.md`.
- **GitHub Collaboration & Automation:** Added structured Issue Templates (`bug_report.md` with audio interface/sample-rate/buffer/plugin/guitar telemetry fields, `feature_request.md`, `config.yml`), `PULL_REQUEST_TEMPLATE.md`, `.gitignore`, and GitHub Actions workflows (`ci.yml` and `release.yml`).

[Unreleased]: https://github.com/longseb/choralim/compare/v0.1.0-proposal...HEAD
[0.1.0-proposal]: https://github.com/longseb/choralim/releases/tag/v0.1.0-proposal
