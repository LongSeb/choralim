<div align="center">

<img src="docs/assets/hero-rig.jpg" alt="Choralim Studio — Royal purple flame-maple PRS electric guitar and minimalist matte-black audio interface knob under studio light" width="100%" />

# CHORALIM

**Precision guitar tablature. Calibrated to your instrument.**

*Commercial-grade, open-source guitar transcription studio with per-string acoustic calibration and a zero-latency VST3/AU plugin host for macOS and Windows.*

[![Status](https://img.shields.io/badge/stage-v0.1.0--proposal-FF8F45?style=flat-square&labelColor=0C0C0F)](https://github.com/longseb/choralim/releases)
[![Platforms](https://img.shields.io/badge/platforms-macOS%20%7C%20Windows-F3F1EE?style=flat-square&labelColor=0C0C0F)](docs/architecture/DSP_AND_ML_ARCHITECTURE.md)
[![License](https://img.shields.io/badge/license-Apache--2.0-4FDC8B?style=flat-square&labelColor=0C0C0F)](LICENSE)
[![CI](https://img.shields.io/github/actions/workflow/status/longseb/choralim/ci.yml?style=flat-square&labelColor=0C0C0F&label=ci)](https://github.com/longseb/choralim/actions)

[Product Launch Page](docs/index.html) · [Interactive App Prototype](prototype/index.html) · [Pre-Sales Proposal](docs/PROPOSAL.md) · [DSP & ML Architecture](docs/architecture/DSP_AND_ML_ARCHITECTURE.md) · [Design System](docs/design/DESIGN_SYSTEM.md) · [Releases](https://github.com/longseb/choralim/releases)

</div>

---

## Why Choralim Exists

Most audio-to-tab tools fail guitarists for two simple physical reasons:

1. **Same pitch, four different places on the neck.** An `E4` (`329.63 Hz`) can be played open on String 1, Fret 5 on String 2, Fret 9 on String 3, or Fret 14 on String 4. Generic pitch detectors guess fret positions blindly.
2. **Great tone ruins transcription—and dry DI ruins feel.** If you plug into an audio interface and monitor through **Neural DSP** plugins without a hardware modeler ahead of your interface, transcribing the distorted wet output destroys harmonic clarity.

**Choralim solves both at the physics and routing layer:**

- **Per-String Acoustic Calibration (6 & 7-String + Custom Tunings):** Select a tuning preset (`E Standard`, `Drop D`, `Eb Standard`, `DADGAD`, `B Standard 7-Str`, `Drop A 7-Str`) or dial in any custom note per string. Pluck each string once and Choralim fingerprints its exact fundamental $f_0$, stiff-string inharmonicity coefficient $B$ ($f_n = n f_0 \sqrt{1 + B n^2}$), magnetic pickup comb notches, and transient envelope—disambiguating identical pitches across strings with **≥ 92% calibrated string+fret accuracy**.
- **Dual-Path Signal Chain & Native VST3 / AU Plugin Host:** Choralim taps the **pristine Dry DI** immediately after your audio interface ADC for calibration and on-device AI transcription, while routing a **`< 5.2 ms` real-time monitor bus** through your own third-party plugins (Neural DSP *Archetype: John Mayer X*, *Gojira X*, *Helix Native*, *AmpliTube*, *FabFilter*, *Valhalla*). You hear your finished studio tone—Choralim hears clean strings.
- **DAW Plugin Ready:** Also designed to run as a `0-sample` latency VST3/AU insert in Slot 1 of your DAW track directly before your amp sim.
- **Built for Musicians to Finish Fast:** Gets you 90–100% of the way there automatically, highlights only the rare ambiguous notes with a quiet amber underline, supports 1-click **Move to Alternate String** re-voicing, punch-in bar re-recording, and exports to **Guitar Pro (`.gp`)**, **MusicXML**, **MIDI**, and **ASCII Tab**.
- **Acoustic & Microphone Roadmap (Phase 2):** Room noise-floor profiling, microphone SNR readiness metering, and body-resonance whitening to bring the same calibrated workflow to acoustic steel and nylon guitars through any studio mic.
- **100% On-Device & Private:** Runs locally via ONNX Runtime (`CoreML` on macOS, `DirectML` on Windows). No cloud uploads, no subscriptions, zero AI-slop aesthetics.

---

## Explore the Interactive Pre-Sales Build (`v0.1.0-proposal`)

You can inspect the full commercial proposal and click through both live web deliverables immediately—no build tools required:

| Experience | File | What You Can Try Right Now |
| :--- | :--- | :--- |
| **Interactive App Prototype** | [`prototype/index.html`](prototype/index.html) | 6/7-string custom tuning & guided per-string calibration (real Web Audio guitar synth **or live mic/interface input**), Dual-Path Dry DI Split + interactive **Neural DSP · Archetype: John Mayer X** plugin slot, live take recording & playback, interactive tab editor with **1-click alternate-string re-voicing**, and live `.txt` / `.musicxml` export. |
| **Commercial Launch Site** | [`docs/index.html`](docs/index.html) | Full product showcase inspired by *Constellation Space* and *Neural DSP*, including the interactive `01–05` workflow explorer and studio-noir visual system. |

> **Local preview tip:** Open `prototype/index.html` or `docs/index.html` directly in Chrome, Safari, Arc, or Edge—or serve the repository root locally (`npx serve .` or `python -m http.server 8080`) if you want to enable browser microphone/audio-interface access (`getUserMedia`) inside the prototype.

---

## System Architecture at a Glance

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
├── docs/
│   ├── index.html                           # Flagship product launch website (GitHub Pages)
│   ├── styles.css / script.js               # Launch site design tokens & interactive 01–05 explorer
│   ├── assets/hero-rig.jpg                  # Bespoke studio-noir hero visual
│   ├── PROPOSAL.md                          # Executive pre-sales product proposal
│   ├── architecture/DSP_AND_ML_ARCHITECTURE.md
│   ├── design/DESIGN_SYSTEM.md
│   └── qa/QA_AND_RELEASE_PLAN.md
├── prototype/
│   ├── index.html                           # Interactive clickable desktop app prototype
│   ├── styles.css                           # Constellation × Neural DSP studio tokens
│   └── app.js                               # Web Audio synth/mic engine, calibration, plugin host, tab editor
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
Licensed under the **[Apache License, Version 2.0](LICENSE)**.
