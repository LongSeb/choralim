# Engineering Handoff Brief — T3 Code Harness (Phase 0 → Phase 1)

> **Prepared By:** Product Director & Discovery Team  
> **Current Tag / Milestone:** `v0.1.0-proposal` (Phase 0 Complete)  
> **Repository:** [`https://github.com/LongSeb/intone`](https://github.com/LongSeb/intone)  
> **Live Pages:** [`https://longseb.github.io/intone/`](https://longseb.github.io/intone/) · Prototype: [`https://longseb.github.io/intone/prototype/index.html`](https://longseb.github.io/intone/prototype/index.html)

This document is designed so you can hand the repository directly to **T3 Code** (or any autonomous coding harness) and begin Phase 1 engineering immediately with zero context loss.

---

## 1. Ready-to-Paste Kickoff Prompt for T3 Code

Copy and paste the block below directly into **T3 Code** once you open this repository:

```text
Read AGENTS.md, docs/HANDOFF_T3_CODE.md, docs/PROPOSAL.md, docs/architecture/DSP_AND_ML_ARCHITECTURE.md, docs/design/DESIGN_SYSTEM.md, and docs/qa/QA_AND_RELEASE_PLAN.md before writing code.

We have completed Phase 0 (pre-sales architecture, design system, QA harness spec, interactive HTML prototype in prototype/, and GitHub Pages launch site in docs/).

Your mission is to lead Phase 1 engineering as a commercial-grade macOS + Windows audio software team:
1. First, confirm with me if we are applying the final product rename (Artemis Fowl or Lune / Expedition 33 name) and whether to start with Milestone 1.1 (CMake + JUCE 8 + libintone-core scaffolding).
2. Build cleanly in atomic, testable PR-sized milestones matching docs/HANDOFF_T3_CODE.md:
   - Keep pure C++20 DSP/calibration/Viterbi/Tab-AST code inside core/libintone-core (Apache-2.0, zero JUCE headers) with Catch2 unit tests.
   - Keep the JUCE 8 native audio/plugin shell in app/ and plugin/ (GPLv3-compatible open-source build; ASIO opt-in via CMake flag, WASAPI Exclusive default on Windows, CoreAudio on macOS).
   - Enforce strict real-time audio-thread safety (zero heap allocs/locks/I/O in processBlock).
   - Maintain a theme-token-driven UI supporting both Obsidian Amber and a first-class Royal Purple studio theme (zero AI-slop aesthetics; iterate on UI/UX with me as features come online).
3. Propose your exact Milestone 1.1 file plan and wait for my go-ahead before generating code.
```

---

## 2. Stakeholder Context & Confirmed Preferences

Preserve these exact decisions across every sprint:

- **Primary User Persona:** Electric guitarist (primarily plays a **PRS** electric guitar) plugging directly into a desktop audio interface, monitoring through third-party amp plugins like **Neural DSP (*Archetype: John Mayer X*)** without an external hardware modeler (no Quad Cortex). Also wants future **acoustic guitar / microphone** transcription (Phase 2).
- **Core Differentiator:** **Per-string acoustic calibration** (6 & 7-string, standard/drop/open presets + arbitrary manual per-string tuning). Plucking each string calibrates exact $f_0$, stiff-string inharmonicity ($B$), magnetic pickup comb notches, and transient envelope so identical pitches on different strings/frets are accurately disambiguated.
- **Naming Status:** `Intone` is the Phase 0 working title. The stakeholder wants a more distinctive name referencing **Artemis Fowl** or **Lune (*Clair Obscur: Expedition 33*)**. Once chosen, execute a clean repo-wide rename (`Intone` → `<FinalName>`, GitHub repo rename, `*.profile.json` extension, CMake targets, docs/landing page).
- **UI/UX & Theming:** The Phase 0 Obsidian × Studio-Amber look (`prototype/` and `docs/`) is an approved starting point; UI/UX engineers will iterate further during Phase 1–2 builds. **Theme support is a first-class requirement**, specifically adding a tasteful **Royal Purple Studio Theme** (stakeholder's favorite color) alongside Obsidian Amber and future community themes via CSS token themes (`data-theme`).
- **License Decision ("Whatever is best"):**
  - **Core DSP/MIR/Tab libraries (`core/libintone-core`):** **Apache-2.0** (permissive, patent grant, reusable across tools).
  - **Native JUCE 8 Application & Plugin Host (`app/`, `plugin/`):** **GPLv3** so any contributor or CI runner can build JUCE 8 freely under JUCE's open-source license without paying commercial JUCE licensing fees (the proven industry pattern of *Surge XT*, *Vital*, and *Cardinal*), while keeping dual-licensing clean if commercialized later. Update root licensing documentation when Phase 1 `CMakeLists.txt` adds JUCE 8.

---

## 3. What Already Exists in the Repo (Phase 0 Inventory)

| Path | Contents | Status |
| :--- | :--- | :--- |
| `AGENTS.md` | Concise agent-harness rules, invariants, and architecture map | Ready |
| `docs/PROPOSAL.md` | Full executive pre-sales proposal & 24-week phased roadmap | Complete |
| `docs/architecture/DSP_AND_ML_ARCHITECTURE.md` | Full DSP, calibration physics ($B \propto L^{-2}$), `IntoneNet-v1` ONNX spec, Viterbi HMM, dual-path VST3/AU host, Phase 2 mic architecture | Complete |
| `docs/design/DESIGN_SYSTEM.md` | CSS tokens, 4-workspace layout, keyboard shortcuts, WCAG AA audit, 10-rule Anti-Slop gate, Section 10 Royal Purple theme spec | Complete |
| `docs/qa/QA_AND_RELEASE_PLAN.md` | `Intone-Bench v1` dataset protocol, ≥92% string+fret gates, 8-hour soak test, plugin crash-isolation matrix, signing/notarization | Complete |
| `prototype/` | Clickable HTML/CSS/JS desktop prototype with Karplus-Strong synth + live `getUserMedia` input, 6/7-string calibration, Neural DSP rack mockup, interactive tab editor & `.txt`/`.musicxml`/`.mid` export | Working Reference |
| `docs/index.html`, `styles.css`, `script.js`, `assets/hero-rig.jpg` | Commercial flagship landing page (GitHub Pages) featuring a Royal Purple flame-maple PRS studio hero photo | Live on GitHub Pages |
| `.github/workflows/` | `ci.yml` (active Phase 0 checks + auto-activating Phase 1 CMake/Catch2/macOS+Windows matrix), `release.yml`, `pages.yml` | Active |
| Root OSS files | `README.md`, `LICENSE`, `CONTRIBUTING.md`, `CODE_OF_CONDUCT.md`, `SECURITY.md`, `CHANGELOG.md`, Issue/PR templates | Complete |

---

## 4. Phase 1–3 Engineering Execution Roadmap for T3 Code

Build strictly in vertical, testable slices so every milestone compiles and passes CI on both macOS and Windows.

### Milestone 1.1 — Cross-Platform CMake + Core & JUCE 8 Shell (Weeks 1–2)
- Create root `CMakeLists.txt` (C++20, Ninja, FetchContent/CPM for JUCE 8 & Catch2 v3, `INTONE_ENABLE_ASIO=OFF` default with WASAPI Exclusive on Windows and CoreAudio on macOS).
- Scaffold target layout:
  ```text
  core/libintone-core/     # Pure C++20 DSP, Calibration, Viterbi, Tab AST (zero JUCE headers)
  app/                     # Standalone JUCE 8 host + WebBrowserComponent shell
  plugin/                  # JUCE 8 VST3 / AU / CLAP DAW insert target (0-sample dry passthrough)
  host/                    # Out-of-process intone-scanner & intone-plugin-host sandbox
  ui/                      # TypeScript + Canvas/WebGL2 WebView frontend (Obsidian Amber + Royal Purple themes)
  tests/                   # Catch2 unit tests + golden-WAV regression harness
  ```
- Implement lock-free SPSC ring buffer (`Tap A` Dry DI stream to analysis thread + `Tap B` direct monitor passthrough) with zero RT-thread allocations and Catch2 + RTSan verification.
- Verify `.github/workflows/ci.yml` auto-activates and passes green on macOS and Windows runners.

### Milestone 1.2 — Per-String Acoustic Calibration Engine (Weeks 3–5)
- Implement `CalibrationSession` in `core/libintone-core`:
  - 6-string and 7-string tuning state + preset library + arbitrary per-string MIDI/Hz targets.
  - Phase-reassigned 4096-pt STFT partial peak tracker (`< 0.1 Hz` accuracy).
  - SNR-weighted Huber IRLS solver for Fletcher stiff-string inharmonicity $B_{s,0}$ from $f_n = n f_0 \sqrt{1 + B n^2}$, plus $B_{\text{pred}}(s, k) = B_{s,0} \cdot 2^{\gamma_s k / 12}$ projection.
  - Magnetic pickup spatial comb-filter notch estimator + attack transient & spectral tilt profiling.
  - JSON serialization/deserialization of `*.intone-profile.json` per guitar/pickup/tuning.
- Unit-test against synthetic stiff-string signals and real recorded PRS/Strat/7-string DI WAV fixtures.

### Milestone 1.3 — Hybrid DSP + ONNX Transcription & Viterbi Fretboard Solver (Weeks 6–9)
- Integrate ONNX Runtime C++ (`CoreMLExecutionProvider` on macOS, `DmlExecutionProvider` on Windows, AVX2 CPU fallback).
- Implement Stage 1 dual-branch front-end (36 bins/oct VQT + causal HPSS + phase-reassigned STFT harmonic de-collision).
- Implement Stage 3 Acoustic + Biomechanical **Viterbi HMM** fretboard solver combining neural pitch/onset posteriors, log-space Fletcher $B$ likelihood, timbre Mahalanobis likelihood, and millimeter-scale left-hand ergonomics; emit Forward-Backward per-note confidence + Top-3 alternate string/fret candidates.
- Build `tests/bench/` offline golden-WAV CLI evaluator verifying **Onset F1 ≥ 95%**, **Pitch F1 ≥ 96%**, and **Calibrated String+Fret Accuracy ≥ 92%**.

### Milestone 1.4 — Production WebView UI, Theme Engine & Tablature Editor (Weeks 9–12)
- Port and evolve the `prototype/` UX into `ui/` mounted inside JUCE 8 `WebBrowserComponent` via a typed native bridge (binary telemetry frames for 60fps meters/waveforms/tuner; JSON-RPC for commands).
- Implement the **Theme Engine** (`data-theme="obsidian-amber"` and `data-theme="royal-purple"`, persisted in user prefs) with zero hardcoded component hex colors.
- Implement full keyboard-first Tablature Editor (`0`–`24` fret input, `Alt+↑/↓` 1-click alternate-string re-voicing, technique annotations, punch-in bar re-record) and native exporters: **Guitar Pro (`.gp`/`.gp5`)**, **MusicXML 4.0**, **MIDI/MPE**, and **ASCII Tab**.

### Milestone 2.1 — Crash-Isolated VST3/AU/CLAP Host & DAW Plugin (Weeks 13–18)
- Build `intone-scanner` (out-of-process plugin discovery) and `intone-plugin-host` (shared-memory audio + IPC crash-isolated runner) so third-party plugins (**Neural DSP Archetype: John Mayer X**, Gojira X, Helix Native, AmpliTube, FabFilter, Valhalla) run on **Tap B** at `< 6 ms` round-trip without risking **Tap A** Dry DI capture.
- Ship simultaneous Dry DI + Wet Monitor dual-track recording and PDC timestamp alignment.
- Complete the **Mode B DAW Plugin** (`VST3` / `AU` / `CLAP`) with `0-sample` dry passthrough and `AudioPlayHead` tempo/bar sync; verify with `auval` and `pluginval` Level 10.

### Milestone 3.1 — Phase 2 Acoustic / Microphone Mode & Commercial `v1.0.0` (Weeks 19–24)
- Add ambient noise-floor & RT60 capture, Mic Readiness SNR meter, analysis-only MMSE-STSA suppressor, multi-string LPC/cepstral body-resonance whitening, and nylon/steel string priors.
- Configure macOS Universal Developer ID signing/notarization, Windows Authenticode signing, Sparkle/WinSparkle signed updates, and publish `v1.0.0` via `.github/workflows/release.yml`.

---

## 5. First-Session Checklist for T3 Code

When starting in T3 Code:
1. Pull `main` from `https://github.com/LongSeb/intone`.
2. Ask the user for their final **Product Name** choice (Artemis Fowl or Lune / Expedition 33 reference) — if decided, run the rename before creating CMake targets so binaries, bundle IDs, and filenames start clean.
3. Begin **Milestone 1.1** (CMake + `libintone-core` + JUCE 8 shell + Catch2 CI).
4. Treat the user's real PRS guitar DI recordings as the ultimate truth set alongside `Intone-Bench v1`.
