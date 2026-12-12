<div align="center">

<img src="docs/assets/hero-rig.jpg" alt="Choralim Studio — Royal purple flame-maple PRS electric guitar and minimalist matte-black audio interface knob under studio light" width="100%" />

# CHORALIM

**Precision guitar tablature. Calibrated to your instrument.**

*An open-source guitar transcription studio in development for macOS and Windows.*

[![Status](https://img.shields.io/badge/stage-M1.2%20calibration-FF8F45?style=flat-square&labelColor=0C0C0F)](CHANGELOG.md)
[![Platforms](https://img.shields.io/badge/platforms-macOS%20%7C%20Windows-F3F1EE?style=flat-square&labelColor=0C0C0F)](docs/architecture/DSP_AND_ML_ARCHITECTURE.md)
[![Core license](https://img.shields.io/badge/core-Apache--2.0-4FDC8B?style=flat-square&labelColor=0C0C0F)](LICENSE)
[![CI](https://img.shields.io/github/actions/workflow/status/longseb/choralim/ci.yml?style=flat-square&labelColor=0C0C0F&label=ci)](https://github.com/longseb/choralim/actions)

[Product Launch Page](docs/index.html) · [Interactive App Prototype](prototype/index.html) · [Pre-Sales Proposal](docs/PROPOSAL.md) · [DSP & ML Architecture](docs/architecture/DSP_AND_ML_ARCHITECTURE.md) · [Design System](docs/design/DESIGN_SYSTEM.md) · [Releases](https://github.com/longseb/choralim/releases)

</div>

---

## What works in Milestone 1.2

An E4 can be the open high E, the fifth fret of the B string, or the ninth fret of the G string. Each position has a different overtone pattern. Choralim measures those differences on your guitar and saves them in a local profile for the tuning and pickup you used.

The standalone app monitors your input while a separate worker analyzes the dry signal. In a DAW, put the Choralim insert before your amp sim. It passes audio through unchanged and reports zero samples of latency.

Automatic transcription, tablature editing and third-party amp hosting are on the [roadmap](docs/HANDOFF_T3_CODE.md). The [accuracy and latency targets](docs/qa/QA_AND_RELEASE_PLAN.md) still need validation on recorded guitars and audio hardware.

### Build and test

Use Git, CMake 3.22 or newer, Ninja and a C++20 toolchain. The first configure downloads dependencies. On Windows, open an x64 Visual Studio developer prompt. On macOS, use the Xcode toolchain and substitute `macos-universal-release` for `windows-x64-release` in all three commands. For the DSP tests alone, use `core-only-tests`.

```sh
cmake --preset windows-x64-release
cmake --build --preset windows-x64-release
ctest --preset windows-x64-release --output-on-failure
```

Find the app under `build/<preset>/app/Choralim_artefacts/Release/` and the insert under `build/<preset>/plugin/ChoralimPlugin_artefacts/Release/`.

### Calibrate a guitar

1. Connect your guitar to a Hi-Z input. In the standalone app, select your interface and channel. In a DAW, route the dry guitar to the track.
2. Open **Calibrate**. Choose six or seven strings, select a tuning or adjust individual notes, and match the pickup and scale length to your guitar.
3. Start calibration and keep the strings quiet while the app measures the noise floor. Follow the prompts from the lowest string to the highest. Let each note ring, then mute it before the next pluck.
4. If you enabled the optional 12th-fret pass, press the string down at fret 12 for those prompts. A natural harmonic leaves the speaking length unchanged and won't measure the fretted string.
5. Save the profile under a name you can recognize when you switch guitars, tunings or pickups.

### Check recorded guitar inputs

The native suite skips the external recording test when `CHORALIM_DI_FIXTURE_DIR` is unset. To run it, point that environment variable at a folder of mono dry DI WAVs. Use lowercase filenames such as `prs_e-standard_s6.wav`, `strat_e-standard_s1.wav` or `seven_b-standard-7_s7.wav`. String 1 is the high string.

Record at 44.1–192 kHz with A4 at 440 Hz. Leave the first 200 ms quiet, pluck once between 200 and 450 ms, and let the note ring for at least 750 ms. Each file must be at least 1.25 seconds long. The [fixture test](tests/test_plugin_di_fixtures.cpp) reports the filename and measurements on failure.

```powershell
$env:CHORALIM_DI_FIXTURE_DIR = 'D:\choralim-di'
ctest --preset windows-x64-release -R 'plugin.External dry DI' --output-on-failure
```

### Test the WebView controls

From the repository root, run the following with Node.js 20 or newer. These tests send simulated JUCE events to the real UI and require no audio device.

```sh
npm ci --prefix tests/ui --ignore-scripts
npm test --prefix tests/ui
```

## Browser demos

| Experience | File | What You Can Try Right Now |
| :--- | :--- | :--- |
| **Interactive app prototype** | [`prototype/index.html`](prototype/index.html) | Try a six- or seven-string tuning, compare dry and processed chords with built-in Web Audio effects, and edit a four-bar take. Export ASCII tab, MusicXML, MIDI or JSON. |
| **Product site** | [`docs/index.html`](docs/index.html) | Move an E4 between three strings in a one-bar phrase, then hear the open strings of six different tunings. |

> **Local preview tip:** Open `prototype/index.html` or `docs/index.html` directly in Chrome, Safari, Arc, or Edge—or serve the repository root locally (`npx serve .` or `python -m http.server 8080`) if you want to enable browser microphone/audio-interface access (`getUserMedia`) inside the prototype.

---

## Planned System Architecture

```
  Electric / Acoustic Guitar
              │
              ▼
  Audio Interface ADC (CoreAudio / ASIO / WASAPI Exclusive · 48 kHz / 64 smp)
              │
              ▼
  ┌────────────────────────── Lossless Zero-Copy Split ──────────────────────────┐
  │                                                                              │
  ▼  TAP A — Pristine Dry DI                                                     ▼  TAP B — Monitor Bus (< 5.2 ms)
  Per-String Calibration Engine                                                  Crash-Isolated VST3 / AU / CLAP Host
  (f0 · Fletcher Inharmonicity B · Pickup Comb)                                  (Neural DSP · Helix · Reverb · EQ)
  │                                                                              │
  ▼                                                                              ▼
  Dual-Branch DSP + On-Device ChoralimNet-v1 (ONNX: CoreML / DirectML)             Studio Monitors / Headphones
  │                                                                              + Optional Wet/Dry Dual Recording
  ▼
  Acoustic + Biomechanical Viterbi HMM Fretboard Solver
  │
  ▼
  Interactive Tablature Editor  ──►  .gp  ·  .musicxml  ·  .mid  ·  .txt
```

Deep-dive technical documentation:
- **[Engineering Handoff Brief (T3 Code / Phase 1)](docs/HANDOFF_T3_CODE.md)** & **[AGENTS.md](AGENTS.md)** — Ready-to-paste Phase 1 kickoff prompt, C++/JUCE 8 milestone plan, licensing strategy, and Royal Purple theme spec.
- **[Executive Pre-Sales Proposal](docs/PROPOSAL.md)** — Product vision, architecture summary, phased roadmap, and sign-off checklist.
- **[DSP, Audio & ML Architecture](docs/architecture/DSP_AND_ML_ARCHITECTURE.md)** — Acoustic physics, `ChoralimNet-v1`, Viterbi decoding, crash-isolated plugin hosting, latency budgets, and Phase 2 acoustic mic engine.
- **[Design System & UX Specification](docs/design/DESIGN_SYSTEM.md)** — Obsidian × Studio-Noir token system, 4-workspace layout, keyboard shortcuts, WCAG AA contrast audit, and 10-rule Anti-Slop PR bar.
- **[QA, Acoustic Validation & Release Plan](docs/qa/QA_AND_RELEASE_PLAN.md)** — `Choralim-Bench v1` ground-truth corpus, ≥92% string+fret gates, 8-hour audio soak tests, macOS notarization, and Windows Authenticode signing.

---

## Repository Structure

```text
choralim/
├── core/libchoralim-core/                  # C++20 routing, tuning, calibration and profiles
├── app/                                    # JUCE standalone application
├── plugin/                                 # VST3 and Audio Unit insert
├── host/                                   # Scanner and worker stubs
├── ui/                                     # Shared embedded WebView
├── tests/                                  # Catch2 DSP and plugin tests
├── docs/
│   ├── index.html                           # Flagship product launch website (GitHub Pages)
│   ├── styles.css / script.js               # Site themes, tab example and tuning reference
│   ├── assets/hero-rig.jpg                  # Bespoke studio-noir hero visual
│   ├── PROPOSAL.md                          # Executive pre-sales product proposal
│   ├── architecture/DSP_AND_ML_ARCHITECTURE.md
│   ├── design/DESIGN_SYSTEM.md
│   └── qa/QA_AND_RELEASE_PLAN.md
├── prototype/
│   ├── index.html                           # Interactive clickable desktop app prototype
│   ├── styles.css                           # Constellation × Neural DSP studio tokens
│   └── app.js                               # Web Audio synth, input, effects and tab editor
├── .github/
│   ├── ISSUE_TEMPLATE/                      # Studio bug report & feature request templates
│   ├── PULL_REQUEST_TEMPLATE.md             # RT-safety, accuracy & anti-slop PR checklist
│   └── workflows/                           # CI validation & automated GitHub Releases
├── CHANGELOG.md
├── CODE_OF_CONDUCT.md
├── CONTRIBUTING.md
├── LICENSE                                  # Apache License 2.0
└── SECURITY.md
```

---

## Roadmap

- [x] **`v0.1.0-proposal` (Phase 0):** Pre-sales architecture, design system, QA harness spec, interactive HTML app prototype, commercial launch page, and OSS governance.
- [ ] **`v0.2 – v0.4` (Phase 1 — Core Electric DI Engine):** C++20/JUCE 8 macOS + Windows shell, 6/7-string acoustic calibration (`*.choralim-profile.json`), on-device `ChoralimNet-v1` + Viterbi solver, Tablature Editor + `.gp` / MusicXML / MIDI export.
- [ ] **`v0.5 – v0.8` (Phase 2 — Plugin Host & DAW Plugin):** Out-of-process VST3/AU/CLAP host verified with Neural DSP & major amp suites, Choralim VST3/AU DAW insert, punch-in re-recording, expressive technique detection.
- [ ] **`v1.0.0` (Phase 3 — Acoustic Mic & Commercial Launch):** Acoustic/microphone room calibration & body-resonance whitening, notarized macOS Universal & signed Windows installers.

---

## Contributing & Community

Choralim is built in the open for guitarists, DSP engineers, ML researchers, and studio designers. Whether you want to contribute C++ real-time DSP, acoustic test recordings for `Choralim-Bench`, Guitar Pro export parsers, or WebView UI refinements, start with **[CONTRIBUTING.md](CONTRIBUTING.md)**.

- Report audio/DSP bugs or propose features via **[GitHub Issues](https://github.com/longseb/choralim/issues)**.
- Review our **[Code of Conduct](CODE_OF_CONDUCT.md)** and **[Security Policy](SECURITY.md)**.
- Track versioned milestones on the **[Releases](https://github.com/longseb/choralim/releases)** page and **[CHANGELOG.md](CHANGELOG.md)**.

---

## License

Copyright © 2026 Sebi Torres (`@longseb`) and the Choralim Contributors.  
The core and WebView UI use [Apache-2.0](LICENSE). The native app, plugin and host sources carry [GPL-3.0-or-later](LICENSE-GPL-3.0) headers. See the source headers and the [build configuration](CMakeLists.txt) for third-party dependency notes.
