# Choralim — Pre-Sales Product Proposal & Technical Blueprint

> **Document Version:** `0.1.0-proposal` · Pre-Sales Discovery & Architecture Review  
> **Prepared By:** Choralim Product Engineering Group (Product Director, Principal DSP/ML Architect, Principal UI/UX Lead, Principal QA & Release Engineer, Lead Solutions Engineer, Lead Web Experience Engineer)  
> **Target Platforms:** macOS (Apple Silicon & Intel · CoreAudio / AU / VST3) & Windows (x64 / ARM64 · ASIO / WASAPI / VST3)  
> **Repository:** [`github.com/LongSeb/choralim`](https://github.com/LongSeb/choralim) · License: Apache-2.0 (`core/`) / GPLv3 (`JUCE 8` native shell)  
> **Product Name:** **Choralim** *(confirmed for Phase 1)*

---

## 1. Executive Summary

Guitarists who write, arrange, or learn music face an unnecessary tax: playing a nuanced part takes thirty seconds, while manually transcribing it into accurate, playable tablature takes thirty minutes. Existing pitch-to-MIDI and AI tab tools consistently disappoint working musicians for three structural reasons:

1. **String & Fret Ambiguity:** The exact same pitch (for example, `E4` at `329.63 Hz`) can be played open on String 1, Fret 5 on String 2, Fret 9 on String 3, or Fret 14 on String 4. Uncalibrated pitch detectors guess positions blindly, producing unplayable tabs that require more time to fix than transcribing by hand.
2. **The Tone vs. Accuracy Dilemma:** Players plugging directly into an audio interface need amp sims like **Neural DSP Archetype: John Mayer X** to feel inspired while playing—yet amp distortion, compression, and reverb destroy the clean harmonic partials needed for accurate polyphonic transcription. Requiring an expensive hardware modeler (such as a Quad Cortex) ahead of the interface prices out the vast majority of players.
3. **Hostile "AI-Slop" UX:** Most modern audio-AI apps look like generic web dashboards—neon gradients, fake confidence meters, cloud-only uploads, and clumsy non-musical editors that creatives immediately distrust.

**Choralim** is designed as a flagship, commercial-grade open-source studio tool that solves all three problems from first principles:

- **Per-String Acoustic Calibration:** Guided 30–50 second calibration for any 6- or 7-string guitar in standard, drop, open, or completely custom per-string tunings. Choralim measures each string's fundamental frequency, stiff-string inharmonicity coefficient ($B$), magnetic pickup comb-filter notches, and transient signature so it knows *which string* produced a note—delivering **90–100% accurate starting tablature**.
- **Dual-Path Signal Chain & Native VST3/AU Plugin Host:** Choralim taps the pristine **Dry DI** directly after the audio interface ADC for calibration and on-device AI transcription, while simultaneously routing a `< 5.2 ms` real-time monitor path through your favorite third-party plugins (**Neural DSP**, Helix Native, AmpliTube, FabFilter, Valhalla). Choralim can also load directly inside any DAW as a `0-sample` latency VST3/AU insert before your amp sim.
- **Studio-Noir Craftsmanship:** Fusing the obsidian 1px-hairline precision of *Constellation Space* with the tactile, warm analog hardware restraint of *Neural DSP Archetype: John Mayer X*—100% on-device, private, and built for musicians who want an instrument, not a novelty.

---

## 2. Deliverables Included in This Pre-Sales Package

| Deliverable | Owner | Location | Purpose |
| :--- | :--- | :--- | :--- |
| **Executive Pre-Sales Proposal** | Product Director | [`docs/PROPOSAL.md`](PROPOSAL.md) | Unified product scope, architecture summary, roadmap, and stakeholder sign-off gates |
| **Interactive Desktop Prototype** | Lead Solutions Engineer | [`prototype/index.html`](../prototype/index.html) | Clickable HTML/CSS/JS app mockup with Web Audio guitar synth & live mic input, 6/7-string calibration, Neural DSP plugin chain, and editable tablature |
| **Commercial Launch Website** | Lead Brand & Web Engineer | [`docs/index.html`](index.html) | Full product showcase landing page (GitHub Pages ready) inspired by Constellation Space × Neural DSP |
| **DSP & ML Architecture Spec** | Principal DSP/ML Architect | [`docs/architecture/DSP_AND_ML_ARCHITECTURE.md`](architecture/DSP_AND_ML_ARCHITECTURE.md) | Acoustic physics ($B$ inharmonicity), `ChoralimNet-v1`, Viterbi HMM fretboard solver, dual-path plugin host, Phase 2 acoustic mic architecture |
| **Design System & UX Spec** | Principal UI/UX Lead | [`docs/design/DESIGN_SYSTEM.md`](design/DESIGN_SYSTEM.md) | Brand identity, CSS token system, 4-workspace layout, keyboard matrix, WCAG AA audit, 10-rule Anti-Slop PR gate |
| **QA, Validation & Release Plan** | Principal QA & Release Lead | [`docs/qa/QA_AND_RELEASE_PLAN.md`](qa/QA_AND_RELEASE_PLAN.md) | `Choralim-Bench v1` acoustic ground-truth corpus, ≥92% string+fret gate, plugin crash-isolation matrix, macOS notarization & Windows signing |
| **Open-Source Repo Governance** | Principal QA & Release Lead | Root + `.github/` | Apache-2.0 `LICENSE`, `CONTRIBUTING.md`, `CODE_OF_CONDUCT.md`, `SECURITY.md`, `CHANGELOG.md`, Issue/PR templates, CI & Release workflows |

---

## 3. Product Architecture Overview

### 3.1 Cross-Platform Application Stack

After evaluating Rust+Tauri, pure Qt, and pure C++ JUCE GUI, the team recommends the commercial audio standard used across modern flagship plugins and desktop rigs:

- **Audio Engine, DSP & Plugin Hosting:** **C++20 + JUCE 8**
  - Native **CoreAudio** + **AU / VST3 / CLAP** on macOS (Universal `arm64` + `x86_64`).
  - Native **WASAPI Exclusive (Event-Driven)** + optional **ASIO** (gated cleanly via CMake for open-source buildability) + **VST3 / CLAP** on Windows (`x64` / `ARM64`).
  - Core DSP/MIR library (`libchoralim-core`) isolated in pure C++20 with zero JUCE header dependencies for clean unit testing and open-source modularity.
- **UI Presentation Layer:** **Embedded OS WebView** (`WKWebView` on macOS, `WebView2` on Windows via JUCE 8 `WebBrowserComponent`) running a crisp TypeScript + high-DPI Canvas/WebGL2 tablature and telemetry surface. Zero Electron bloat (~40–60 MB installer footprint).
- **On-Device AI Inference:** **ONNX Runtime (C++)** executing `ChoralimNet-v1` (~4.6M params, ~9.2 MB FP16) locally via Apple **CoreML Execution Provider** (ANE/Metal) on macOS and **DirectML** (DX12 + AVX2 CPU fallback) on Windows. Zero cloud dependency, zero subscription requirement, complete studio privacy.

### 3.2 Solving String & Fret Ambiguity via Acoustic Calibration

Rather than guessing fret positions solely from pitch, Choralim exploits real guitar physics measured during a guided per-string calibration (`*.choralim-profile.json`):

```mermaid
flowchart LR
    A["Audio Interface ADC<br/>(Hi-Z DI · 48 kHz / 24-bit)"] --> B{"Lossless Zero-Copy Split"}
    B -->|"Tap A: Pristine Dry DI"| C["Per-String Calibration<br/>f0 · Fletcher B · Pickup Comb · Attack"]
    C --> D["Dual-Branch DSP + ChoralimNet-v1<br/>(VQT + Phase-Reassigned STFT + ONNX)"]
    D --> E["Acoustic + Biomechanical<br/>Viterbi HMM Fretboard Solver"]
    E --> F["Interactive Tablature Editor<br/>(90-100% Starting Tab + 1-Click Re-Voice)"]
    B -->|"Tap B: < 5.2 ms Monitor Bus"| G["Crash-Isolated VST3/AU/CLAP Host<br/>(Neural DSP · Helix · Reverb)"]
    G --> H["Studio Monitors / Headphones<br/>+ Optional Wet/Dry Dual Recording"]
```

1. **Fletcher Stiff-String Inharmonicity ($B$):** Real guitar strings deviate slightly sharp in upper harmonics according to $f_n = n f_0 \sqrt{1 + B n^2}$. Because $B \propto L^{-2}$ scales sharply with vibrating string length $L$ and wire core/winding diameter ($d^4$), playing `E4` on a thick wound string at Fret 14 produces a measurably different harmonic dispersion signature than playing `E4` open on a thin plain steel String 1.
2. **Magnetic Pickup Spatial Comb-Filtering:** A pickup at distance $x_p$ from the bridge creates harmonic nulls at $H_{\text{PU}}(n; k) \propto |\sin(n \pi x_p / L(k))|$. As you fret higher up the neck, $L(k)$ shortens and those spectral notches shift predictably.
3. **Biomechanical Viterbi Decoding:** Combining acoustic likelihood with millimeter-scale left-hand ergonomics (fret-span stretch costs, position-shift inertia, open-string release) resolves polyphonic chords and fast passages cleanly, while flagging only the rare `<85%` ambiguous notes with a quiet amber underline and instant 1-click alternate-string swaps.

### 3.3 Solving the "No Quad Cortex" Plugin Chain Problem

Choralim operates in **two seamless modes** so guitarists never compromise tone for transcription accuracy:

- **Mode A — Choralim Standalone with Built-In VST3 / AU / CLAP Host:** Plug directly into a Focusrite Scarlett, UAD Apollo, Audient, or any USB/Thunderbolt interface. Choralim splits the clean DI right after the ADC: **Tap A** feeds the transcription engine cleanly, while **Tap B** runs through hosted plugins like **Neural DSP Archetype: John Mayer X** inside an out-of-process crash-isolated sandbox (`choralim-plugin-host`) at **~5.15 ms round-trip latency** (`48 kHz / 64 smpl`). If a third-party plugin ever crashes, your dry DI capture and tab session remain completely unaffected.
- **Mode B — Choralim as a DAW Plugin (VST3 / AU / CLAP / AAX):** Drop Choralim into Insert Slot 1 of your DAW track *before* Neural DSP. Choralim passes audio bit-identically with **0 samples of added latency**, syncs automatically to your DAW's tempo map and transport (`AudioPlayHead`), and captures calibrated tabs straight from your session takes.

### 3.4 Phase 2 — Acoustic Guitar & Microphone Input

Direct electric DI delivers the highest baseline accuracy in Phase 1. Phase 2 extends the exact same calibration workflow to **any acoustic guitar or external microphone** (condenser, dynamic SM57, piezo/blended):

- **Room & Noise-Floor Profiling:** 3-second ambient capture during calibration computes an SNR readiness score and configures a gentle analysis-only spectral noise suppressor.
- **Acoustic Body-Resonance Whitening:** Multi-string LPC/cepstral estimation separates fixed guitar body formants from per-string harmonic structure.
- **Nylon vs. Steel Acoustic Priors:** Dedicated inharmonicity regression curves account for lower-stiffness nylon strings and wider pick/finger attack envelopes, communicating transparent accuracy confidence tiers based on mic quality and room dryness.

---

## 4. Design Direction & Anti-Slop Philosophy

Choralim's visual language merges two benchmarks chosen directly for creative trust:

- **From Constellation Space (`constellation.space`):** Pure obsidian canvas (`#000000` / `#060608`), crisp `1px` structural hairlines (`rgba(255,255,255,0.085)`), warm off-white ink (`#F3F1EE`), `Inter Tight` + `Inter` + `JetBrains Mono` precision telemetry, and disciplined numbered workflows (`01`–`04`).
- **From Neural DSP (*Archetype: John Mayer X*):** Studio-noir warmth—anodized brushed-aluminum rotary knobs, glowing ruby/amber faceted jewel pilot lamps, warm vacuum-tube amber accent light (`#FFD9B8 → #FFAE78 → #FF7A2E`), and an uncluttered, photorealistic dark-rosewood fretboard.

**The 20% Tactile Budget:** 80% of the UI stays razor-flat and silent so your score and audio signal own the screen; 20% (knobs, meters, pilot lamps, plugin slots, fretboard) carries physical hardware craft. Every pull request is gated by the **10-Rule Anti-Slop Review Checklist** in [`DESIGN_SYSTEM.md`](design/DESIGN_SYSTEM.md) (zero neon purple/cyan gradients, zero sparkle emojis, zero fake AI loaders, WCAG 2.1 AA verified contrast).

---

## 5. Quality Targets & Release Benchmarks

Full protocol in [`docs/qa/QA_AND_RELEASE_PLAN.md`](qa/QA_AND_RELEASE_PLAN.md). No Phase 1 commercial release ships unless all automated and studio-hardware gates pass:

| Metric / Gate | Release Target | Verification Method |
| :--- | :--- | :--- |
| **Note Onset F1** (`±50 ms`) | **≥ 95.0%** | `Choralim-Bench v1` hexaphonic + 120 fps camera ground truth |
| **Pitch Estimation F1** | **≥ 96.0%** | Offline golden-WAV regression CI |
| **Calibrated String + Fret Accuracy** | **≥ 92.0%** *(≥ +6 pp over uncalibrated)* | Unison-fret disambiguation subset (6 & 7-string, custom tunings) |
| **Expressive Technique Macro-F1** | **≥ 85.0%** | Bends, slides, H/P, palm mutes, vibrato, harmonics |
| **Tap B Monitor Round-Trip Latency** | **< 6.0 ms** (`5.15 ms` budget @ `48 kHz / 64 smp`) | Audio loopback analyzer across Scarlett, Apollo, Audient, MOTU |
| **Real-Time Audio Soak Stability** | **0 dropouts / 8 hrs**, 0 heap allocs on RT thread | RTSan CI + macOS CoreAudio / Windows ASIO & WASAPI soak |
| **Third-Party Plugin Compatibility** | **100% crash-isolated pass** | Neural DSP (Mayer X, Plini X, Gojira X), Helix Native, AmpliTube, FabFilter, Valhalla |
| **Native Packaging & Trust** | Signed & notarized installers | macOS Developer ID + `notarytool`; Windows Authenticode + SHA256SUMS + SLSA |

---

## 6. Phased Commercial Roadmap

```mermaid
flowchart TD
    P0["Phase 0: Pre-Sales & Discovery<br/>(COMPLETE — v0.1.0-proposal)"] --> P1
    P1["Phase 1: Core Electric DI Studio<br/>(Weeks 1–10 · v0.2 – v0.4 Alpha)"] --> P2
    P2["Phase 2: Plugin Host, DAW Plugin & Editor Polish<br/>(Weeks 11–18 · v0.5 – v0.8 Beta)"] --> P3
    P3["Phase 3: Acoustic Mic Engine & Commercial Launch<br/>(Weeks 19–24 · v1.0.0 GA)"]
```

### Phase 0 — Pre-Sales Proposal, Prototype & OSS Foundation *(Complete)*
- Technical DSP/ML architecture, Design System, QA & Release Plan.
- Interactive HTML desktop prototype (`prototype/index.html`) and flagship product landing page (`docs/index.html`).
- Commercial open-source repository scaffolding on `github.com/longseb/choralim` (Apache-2.0, CI/Release workflows, issue/PR templates).

### Phase 1 — Core Electric DI Engine & Calibration Studio *(Weeks 1–10)*
- CMake/C++20 + JUCE 8 cross-platform shell (`macOS Universal` + `Windows x64`), CoreAudio & WASAPI Exclusive/ASIO drivers.
- `libchoralim-core`: Per-string 6/7-string calibration engine (`f0`, Fletcher $B$, pickup comb profile, `*.choralim-profile.json`).
- `ChoralimNet-v1` ONNX inference pipeline + Viterbi HMM fretboard solver achieving ≥92% calibrated string/fret accuracy on `Choralim-Bench v1`.
- First-pass Tablature Editor with keyboard editing, 1-click alternate-string re-voicing, and `.gp` / MusicXML / MIDI / ASCII export.

### Phase 2 — Dual-Path VST3/AU Plugin Host & DAW Plugin *(Weeks 11–18)*
- Out-of-process crash-isolated VST3/AU/CLAP plugin host (`choralim-plugin-host`) verified against Neural DSP Archetype series and major amp/FX suites.
- Dual-track Dry DI + Wet Monitor recording and punch-in bar re-recording.
- Choralim DAW Plugin targets (VST3 / AU / CLAP) with `0-sample` dry passthrough and `AudioPlayHead` beat-grid sync.
- Expressive technique refinement (bends, slides, hammer-ons/pull-offs, palm mutes, vibrato, harmonics).

### Phase 3 — Acoustic/Mic Compatibility & Commercial v1.0 GA *(Weeks 19–24)*
- Phase 2 Acoustic & Microphone calibration (ambient noise floor capture, Mic Readiness meter, body-resonance whitening, nylon/steel string priors).
- Apple Developer ID notarization, Windows Authenticode signing, Sparkle/WinSparkle signed auto-updates, and `v1.0.0` public GitHub Release.

---

## 7. Reviewing the Interactive Deliverables

Before greenlighting Phase 1 engineering, please test both interactive pre-sales artifacts in any modern desktop browser:

1. **Interactive Desktop App Prototype** — open [`prototype/index.html`](../prototype/index.html):
   - Toggle **6-String / 7-String**, select presets or manual per-string tunings, and run **Per-String Calibration** (works with built-in Web Audio plucked-string synthesis *or* click **Use Live Input** to test with your real guitar/microphone!).
   - Inspect the **02 Signal Chain** Dry DI Split and turn the tactile knobs on the hosted **Neural DSP · Archetype: John Mayer X** slot, add/bypass additional VST3/AU plugins, and press **Strum Test Chord**.
   - Record or play back a take in **03 Record & Tab**, click any fret in the tablature staff to edit it, press **Move to Alternate String** to re-voice identical pitches across strings, and test live **ASCII / MusicXML export**.
2. **Product Launch Landing Page** — open [`docs/index.html`](index.html):
   - Review the Constellation Space × Neural DSP brand direction, studio-noir hero visual, interactive `01–05` workflow explorer, and open-source launch messaging.

---

## 8. Open Decisions for Stakeholder Sign-Off

To transition from `v0.1.0-proposal` into Phase 1 sprint execution, please confirm or adjust these five product decisions:

1. **Brand Name:** Keep **Choralim** (proposed) or substitute another name?
2. **Open-Source License:** Confirm **Apache-2.0** (permissive, commercial-friendly with patent grant) vs. **GPLv3 / AGPLv3** (copyleft, note: JUCE open-source license aligns with GPLv3 unless a commercial JUCE license is held for closed/Apache distribution—we will confirm exact JUCE licensing strategy before Phase 1 C++ commits!).
3. **Phase 1 First Priority Scope:** Confirm launching **Standalone + VST3/AU Host (for Neural DSP)** first, followed immediately by the **Choralim DAW Plugin**, or shipping both simultaneously in Beta?
4. **ASIO vs. WASAPI on Windows:** Ship **WASAPI Exclusive** out of the box in open-source CI builds with an opt-in **ASIO** CMake build flag (and official signed ASIO releases)?
5. **Visual & UX Feedback:** Share any adjustments from clicking through [`prototype/index.html`](../prototype/index.html) and [`docs/index.html`](index.html) (layout density, fret/tab sizing, calibration flow, knob feel, or copy).
