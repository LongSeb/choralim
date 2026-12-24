# Choralim — Quality Assurance, Acoustic Validation & Commercial Release Engineering Plan

| Metadata | Value |
| :--- | :--- |
| **Product** | **Choralim** — Studio-Grade Guitar-to-TAB Transcription & Calibration Workstation |
| **Repository** | `https://github.com/longseb/choralim` |
| **Owner** | Principal QA, Acoustic Validation & Release Engineering Lead |
| **Target Platforms** | macOS 13+ Universal (`arm64` / `x86_64` — Standalone, AU, VST3) · Windows 10/11 (`x64` / `ARM64` — Standalone, VST3) |
| **Document Status** | Active — v1.0 Engineering Baseline (`2026-12-12`) |

---

## Executive Summary

Choralim operates in the most unforgiving domain in consumer and pro-audio software: **real-time polyphonic guitar pitch, string/fret, and articulation transcription running alongside third-party amp simulators at sub-2 ms audio buffers**. Musicians tolerate zero audio dropouts during a take, zero DAW/host crashes caused by third-party plugins, and expect tablature that reflects *where on the neck they actually played*—not just enharmonically equivalent notes scattered across unplayable fret positions.

This document defines the commercial-grade verification architecture, quantitative acoustic release gates, real-time audio & plugin-host stability test matrices, cross-platform code-signing/notarization pipelines, and automated test pyramid required to ship every Choralim release at Shure / Neural DSP reliability standards.

---

## 1. Acoustic Accuracy & Calibration Validation Harness

### 1.1 Ground-Truth Benchmark Corpus (`Choralim-Bench v1`)

Every transcription engine release is evaluated against **Choralim-Bench**, a versioned, multi-instrument, multi-tuning ground-truth audio dataset captured at **96 kHz / 24-bit WAV** (downsampled deterministically via Sox/r8brain to 48 kHz and 44.1 kHz during evaluation).

#### Instrument, Pickup, Tuning & Signal-Chain Matrix

| Corpus Partition | Instrument & Pickup Configuration | Tunings Covered | Capture Chain / Monitoring | Playing Styles & Edge Cases | Min Duration |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **E6-SC-STRAT** | Fender Stratocaster (6-str) — Neck, Pos 4, Bridge single-coil | E Standard, Eb Standard, Drop D | Hi-Z DI (`1 MΩ`, Radial J48 / Apollo Hi-Z); Clean & High-Gain monitor split | Blues phrasing, double-stops, Hendrix-style thumb chords, 60 Hz hum resilience | 25 min |
| **E6-HB-LP** | Gibson Les Paul (6-str) — Neck & Bridge humbuckers | E Standard, Drop D, DADGAD | Hi-Z DI; Clean & High-Gain monitor split (Archetype: Gojira X / Plini X) | High-output bridge chugs, palm-muted pedaling, singing sustain, pinch harmonics | 25 min |
| **E6-SC-TELE** | Fender Telecaster (6-str) — Bridge twang & Neck | E Standard, Drop D, Open G | Hi-Z DI; Clean & Crunch monitor split | Hybrid picking, chicken-pickin' muted staccato, country pedal-steel bends | 20 min |
| **E7-ER-HUM** | 7-String Extended Range (26.5" scale, ceramic/alnico humbuckers) | B Standard (`B1`), Drop A (`A1`) | Hi-Z DI; High-Gain monitor split | Low `A1` (`55 Hz`) / `B1` (`61.7 Hz`) fundamentals, tight djent palm mutes, wide-voicing chords | 20 min |
| **AC-STEEL** | Dreadnought & OM Steel-String Acoustic | E Standard, Drop D, DADGAD | SDC (Neumann KM184 / Shure SM81 @ 12th fret), LDC, SM57 dynamic, + under-saddle piezo | Fingerpicking, aggressive strumming, percussive body slaps, open-string resonance | 25 min |
| **AC-NYLON** | Classical Nylon-String Guitar | E Standard, Drop D | SDC stereo pair + LDC cardioid (room RT60 0.35 s & treated booth) | Soft attack transients, rasgueado, tremolos, low-inharmonicity warm timbre | 15 min |
| **MON-BLEED** | Electric DI + Studio Monitor Playback (`82 dB SPL` @ 1 m) | E Standard, Drop A | Dry DI tap (pre-FX) while monitoring High-Gain amp sim live through monitors | Validates **pre-FX dry DI tap isolation** vs microphonic pickup bleed & sympathetic string feedback | 15 min |

> **Critical Architectural Validation (Clean DI vs. High-Gain Monitoring):**
> Choralim taps the **pre-FX dry DI signal** prior to the hosted amp/FX chain so players hear inspiring high-gain or ambient wet tones while transcription analyzes the unclipped, harmonic-clean string transient. The `MON-BLEED` partition explicitly verifies that monitoring through a saturated high-gain sim (e.g., *Neural DSP Archetype: Gojira X*) causes **< 0.5% accuracy delta** compared to silent/headphone monitoring.

#### Ground-Truth Annotation Protocol

1. **Multi-Modal Capture Synchronization:**
   - Primary Hi-Z DI or mic capture time-locked via word clock to a **hexaphonic reference pickup** (per-string isolated channels) *and* a **120 fps overhead fretboard camera** (LED flash sync marker at `t = 0.000 s`).
2. **Triple-Verified Label Schema (`.jams` + Guitar Pro `.gp` + MusicXML):**
   - Each note event records: `onset_sec` (±10 ms human-audited precision), `offset_sec`, `midi_pitch`, `cents_deviation`, `string_index` (`1..7`), `fret_number` (`0..24`), `velocity_norm`, and `technique_tags[]` (`bend_half`, `bend_full`, `pre_bend`, `release`, `slide_up`, `slide_down`, `hammer_on`, `pull_off`, `palm_mute`, `vibrato`, `natural_harmonic`, `pinch_harmonic`, `dead_note`).
3. **Per-Guitar Calibration Reference Sweeps:**
   - Every instrument/pickup combination includes a standardized **30-second Calibration Capture** (open strings + 5th/12th fret pluck sweeps) storing its string inharmonicity constant ($B_s$), spectral centroid profile, pickup comb-filtering signature, and noise floor—used to measure calibrated vs. uncalibrated uplift.

---

### 1.2 Quantitative Release Gates (Hard Go / No-Go Criteria)

No Release Candidate (`rc`) may be promoted to `stable` unless **all** hard gates pass across the full `Choralim-Bench` corpus with zero critical-partition regressions.

| Metric | Evaluation Standard | Hard Release Gate (Calibrated) | Uncalibrated Baseline Target | Regression Tolerance (PR CI) |
| :--- | :--- | :--- | :--- | :--- |
| **Note Onset F1** | `mir_eval.transcription` (±50 ms window) | **≥ 95.0%** *(tracked sub-metric: ≥ 90% @ ±25 ms)* | ≥ 93.5% | ≤ -0.3% vs. `main` |
| **Pitch F1** | Onset (±50 ms) + Pitch (±50 cents), polyphonic & monophonic | **≥ 96.0%** | ≥ 94.0% | ≤ -0.3% vs. `main` |
| **String + Fret Position Accuracy** | Exact `(string, fret)` match on correctly detected notes (incl. unison-fret ambiguity zones) | **≥ 92.0%** | ≥ 82.0% *(expected calibration uplift: +8–12 pp)* | ≤ -0.5% vs. `main` |
| **Technique Classification F1** | Macro-F1 across 8 core classes (bend, slide, H/O, P/O, palm mute, vibrato, harmonic, dead note) | **≥ 85.0%** | ≥ 80.0% | ≤ -0.5% vs. `main` |
| **Low-End Extended Range (`A1–D2`) Pitch F1** | `E7-ER-HUM` partition isolated | **≥ 93.0%** | ≥ 89.0% | ≤ -0.5% vs. `main` |
| **High-Gain Monitor Bleed Delta** | `MON-BLEED` (wet monitor @ 82 dB SPL) vs. silent headphone baseline | **≤ 0.5 pp drop** | ≤ 1.0 pp drop | ≤ +0.2 pp |
| **Calibration Convergence Time** | Guided open-string + reference-fret wizard end-to-end | **≤ 45 seconds** (≥ 98% first-pass lock) | N/A | N/A |
| **Real-Time Onset-to-Display Latency** | Audio transient in -> TAB glyph painted (48 kHz / 64 smpl) | **≤ 35 ms median / ≤ 55 ms p99** | N/A | ≤ +3 ms |

#### Unison-Fret Disambiguation Stress Suite

Standard pitch detectors fail at tablature because identical pitches (e.g., `E4 = 329.63 Hz`) exist at `(Str 1, Fret 0)`, `(Str 2, Fret 5)`, `(Str 3, Fret 9)`, `(Str 4, Fret 14)`, and `(Str 5, Fret 19)`. Choralim's validation harness computes an explicit **Ambiguous-Fret Confusion Matrix** comparing:
1. **Uncalibrated Mode:** Biomechanical Viterbi fretboard path model + generic inharmonicity prior.
2. **Calibrated Mode:** Viterbi model fused with per-string measured inharmonicity coefficient $B_s$ (which scales inversely with speaking length $L^2$ and varies strongly with wound vs. plain core stiffness) and per-pickup spectral envelope.

A release is blocked if calibration fails to yield at least a **+6.0 percentage point** improvement on isolated unison-fret test passages.

---

## 2. Real-Time Audio & Plugin-Host Stability QA

### 2.1 Zero-Dropout Real-Time Soak Tests

Audio glitches destroy musician trust immediately. Choralim enforces strict **lock-free, allocation-free, syscall-free real-time audio thread hygiene** (`processBlock` / CoreAudio `IOProc` / ASIO `bufferSwitch`).

#### Hardware & Driver Verification Matrix

| Interface | Transport / Driver | Primary Stress Configs | Extended Configs | Target OS |
| :--- | :--- | :--- | :--- | :--- |
| **Focusrite Scarlett 2i2 / 4i4 (4th Gen)** | USB-C · Focusrite ASIO / CoreAudio | `48 kHz / 64 smpl` · `96 kHz / 128 smpl` | `44.1 kHz / 32 smpl` | macOS & Windows |
| **Universal Audio Apollo Twin X / Solo** | Thunderbolt 3 · UAD ASIO / CoreAudio | `48 kHz / 64 smpl` · `96 kHz / 128 smpl` | `192 kHz / 256 smpl` | macOS & Windows |
| **Audient iD14 / iD44 MKII** | USB-C · Audient ASIO / CoreAudio | `48 kHz / 64 smpl` · `96 kHz / 128 smpl` | `48 kHz / 32 smpl` | macOS & Windows |
| **MOTU M2 / M4 / UltraLite-mk5** | USB-C · MOTU ASIO / CoreAudio | `48 kHz / 64 smpl` · `96 kHz / 128 smpl` | `96 kHz / 64 smpl` | macOS & Windows |
| **Apple Built-In CoreAudio** | MacBook Pro M1/M2/M3/M4 Built-In + AirPods/Headphone jack | `48 kHz / 64 smpl` · `96 kHz / 128 smpl` | Aggregate Device | macOS |
| **Windows WASAPI Exclusive & Shared** | Native Windows Audio Stack | `48 kHz / 128 smpl` (Exclusive) | `48 kHz / 256 smpl` (Shared) | Windows x64/ARM64 |

#### Soak Test Protocol & Pass Criteria

- **Duration:** **8 hours continuous execution** per flagship interface on both macOS and Windows with synthetic + looped real DI playback injected via hardware loopback, live transcription active, scrolling TAB UI rendering at 60/120 fps, and one hosted amp sim + reverb chain loaded.
- **Zero-Dropout Gate:** **0 XRuns / buffer underruns / sample slips** across the entire 8-hour run (verified via hardware sample-counter drift monitor + audio callback deadline telemetry).
- **Real-Time Safety Verification (CI + Lab):**
  - Compiled under Clang **RealtimeSanitizer (RTSan)** / custom `malloc`/`free`/mutex-lock interceptor wrapping the audio thread: **0 violations permitted**.
  - DSP CPU Ceiling: Audio thread callback execution time **< 25% of buffer deadline** (`< 333 µs` at `48 kHz / 64 smpl`) excluding third-party hosted plugins.
  - Memory Stability: Steady-state RSS delta **≤ 0.5 MB/hour** over 8 hours (zero leaks in audio, transcription worker, or WebView UI).
- **Device Hot-Plug & Sleep/Wake Resilience:** Unplugging USB/TB interface mid-session, switching sample rates externally (e.g., in UAD Console or Audio MIDI Setup), and closing/opening laptop lid must cleanly suspend audio without crashing, preserving all transcribed measures and recorded DI audio.

---

### 2.2 Third-Party VST3 / AU Plugin Compatibility & Crash-Isolation Matrix

Choralim hosts third-party guitar rigs so players can monitor through their favorite tones while Choralim transcribes the clean pre-FX DI. Third-party plugins are untrusted native binaries and **must never crash Choralim or lose a take**.

#### Tier-1 Commercial Plugin Validation Matrix

| Vendor | Plugin | Formats Tested | Auth / DRM Ecosystem | Key QA Focus Areas |
| :--- | :--- | :--- | :--- | :--- |
| **Neural DSP** | **Archetype: John Mayer X** | VST3, AU | iLok (Cloud / USB / Machine) | High-DPI WebGL/OpenGL UI scaling, oversampling latency reporting (PDC), preset recall |
| **Neural DSP** | **Archetype: Plini X** | VST3, AU | iLok | Stereo delay/reverb tail clearing on transport stop, transpose/pitch-shifter PDC alignment |
| **Neural DSP** | **Archetype: Gojira X** | VST3, AU | iLok | High-gain noise floor isolation from dry tap, MIDI expression pedal routing, pitch-whammy |
| **FabFilter** | **Pro-Q 4 / Pro-Q 3, Pro-R 2, Pro-L 2** | VST3, AU | License Key | Linear-phase high-latency PDC (`> 2048 smpl`), GPU accelerated analyzer alongside Choralim UI |
| **Valhalla DSP** | **VintageVerb, Delay, Supermassive** | VST3, AU | Keyfile | Ultra-low CPU soak stability, clean state serialization, rapid parameter automation |
| **Line 6** | **Helix Native** | VST3, AU | Line 6 License Manager | Complex dual-path DSP chains, dynamic latency changes when toggling blocks mid-playback |
| **IK Multimedia** | **AmpliTube 5** | VST3, AU | IK Product Manager | Large memory footprint (~1.5 GB), slow plugin initialization timeout handling, window resize |

#### Out-of-Process Crash Isolation & Sandboxing Verification

```mermaid
flowchart LR
    DI["Guitar Hi-Z DI Input"] --> Tap["Pre-FX Dry DI Tap<br/>(Lock-Free Ring Buffer)"]
    Tap --> Engine["Choralim Transcription Engine<br/>(Isolated Worker Process / Thread)"]
    Tap --> IPC["Shared-Memory Audio Bus<br/>(AudioIPC / Shm Ring)"]
    IPC --> Sandbox["Out-of-Process Plugin Host Worker<br/>(VST3 / AU Sandbox)"]
    Sandbox -->|"Wet Monitor Audio"| Out["Interface Monitor Output"]
    Sandbox -.->|"Crash / SIGSEGV / Hang > 2s"| Watchdog["Host Watchdog<br/>1. Auto-Bypass to Dry/Safe<br/>2. Preserve DI Take & TAB<br/>3. Offer 1-Click Plugin Reload"]
```

**Mandatory Host QA Tests:**
1. **Synthetic Crash Fault Injection:** Load `ChoralimFaultPlugin.vst3/.component` (internal QA fixture) and trigger `SIGSEGV`, `SIGABRT`, stack overflow, division-by-zero, and infinite-loop hang inside `processBlock` and inside the plugin editor UI thread.
   - **Pass Criteria:** Choralim main application stays responsive; ongoing DI recording and live TAB transcription continue uninterrupted; monitor path smoothly crossfades (5 ms ramp, zero DC pop) to dry bypass; user receives non-blocking recovery banner (`"Plugin crashed — audio bypassed safely. Reload?"`).
2. **Non-Blocking Plugin Scanner & Blacklisting:** Scanning 200+ installed VST3/AU plugins runs out-of-process with per-plugin timeout (15 s). Faulty/expired-iLok plugins are quarantined with clear diagnostics and never block app startup.
3. **Plugin Delay Compensation (PDC) Alignment:** Verify sample-accurate alignment between wet monitor output and metronome/backing track when hosting linear-phase or oversampled plugins (e.g., FabFilter Pro-L 2 / Neural DSP HQ mode).
4. **Choralim-as-a-Plugin Validation (When Choralim itself runs as AU/VST3 inside DAWs):**
   - Must pass **`auval -v aufx Intn LngS`** (strict Apple Audio Unit validation) with 0 warnings/errors.
   - Must pass **Tracktion `pluginval` at Strictness Level 10** across VST3 & AU on macOS and VST3 on Windows.
   - Tested in Logic Pro, Ableton Live 12, Reaper, Cubase 14, Pro Tools (via VST3/AU wrapper or future AAX), and Studio One.

---

## 3. Cross-Platform Packaging, Code Signing & Release Pipeline

### 3.1 macOS Universal Binary (`arm64` + `x86_64`)

- **Build Architecture:** Single Universal 2 Mach-O binary (`lipo` / CMake `CMAKE_OSX_ARCHITECTURES="arm64;x86_64"`), deployment target `macOS 13.0` (Ventura) or newer.
- **Distribution Artifacts:**
  1. `Choralim-<version>-macOS-Universal.dmg` — Styled drag-and-drop disk image containing `Choralim.app` (Standalone) + `/Applications` symlink for frictionless trial/standalone installs.
  2. `Choralim-<version>-macOS-Universal.pkg` — Signed `productbuild` installer with selectable components:
     - `Choralim Standalone` -> `/Applications/Choralim.app`
     - `Choralim Audio Unit (AU)` -> `/Library/Audio/Plug-Ins/Components/Choralim.component`
     - `Choralim VST3` -> `/Library/Audio/Plug-Ins/VST3/Choralim.vst3`
- **Inside-Out Signing & Hardened Runtime:**
  - Sign all nested `.dylib`, helper executables (out-of-process plugin host worker), `.component`, `.vst3`, and finally `Choralim.app` using `Developer ID Application` with `--options runtime --timestamp`.
  - **Entitlements Discipline:**
    - Main `Choralim.app`: `com.apple.security.device.audio-input` (required for microphone/interface access).
    - Out-of-process `ChoralimPluginHost` helper only: `com.apple.security.cs.disable-library-validation` (isolated to the plugin worker so third-party VST3/AU binaries signed by Neural DSP/FabFilter/etc. can load cleanly without weakening the main Choralim binary's library validation).
  - Sign `.pkg` with `Developer ID Installer` and `.dmg` with `Developer ID Application`.
- **Apple Notarization & Verification Gate:**
  - `xcrun notarytool submit <artifact> --keychain-profile "CHORALIM_NOTARY" --wait`
  - `xcrun stapler staple <artifact>`
  - Post-staple verification on clean macOS Sonoma & Sequoia VMs:
    - `codesign --verify --deep --strict --verbose=2 Choralim.app`
    - `spctl -a -vvv -t install Choralim-<version>-macOS-Universal.pkg`
    - `spctl -a -vvv -t execute /Applications/Choralim.app`

### 3.2 Windows (`x64` & `ARM64`)

- **Build Targets:** Native `x64` (MSVC / Clang-CL, AVX2 dispatch with SSE4.2 fallback) and `ARM64` (Snapdragon X / Windows on ARM).
- **Distribution Artifacts:**
  - Primary Enterprise/Studio Installer: `Choralim-<version>-Windows-x64.msi` (WiX Toolset v4) or signed Inno Setup executable `Choralim-<version>-Windows-x64-Setup.exe` installing:
    - Standalone App -> `%ProgramFiles%\Choralim\`
    - VST3 Bundle -> `%CommonProgramFiles%\VST3\Choralim.vst3`
    - Clean ARP (Add/Remove Programs) uninstaller preserving user calibration profiles in `%APPDATA%\Choralim` (with optional full-purge checkbox).
    - Evergreen WebView2 Runtime check/bootstrapper (if native WebView UI shell is enabled).
- **Authenticode Code Signing:**
  - Every PE binary (`Choralim.exe`, `ChoralimPluginHost.exe`, `Choralim.vst3/*.vst3`, helper DLLs) AND the outer `.msi`/`.exe` installer signed via **Azure Trusted Signing** or **EV HSM Certificate** (e.g., DigiCert KeyLocker) in GitHub Actions:
    - `signtool sign /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 <file>`
  - Verified in CI via `signtool verify /pa /v <file>` (enforcing valid RFC 3161 timestamp and zero SmartScreen unsigned warnings).

### 3.3 Versioning, Release Publishing, Auto-Update & Opt-In Telemetry

| Pillar | Specification |
| :--- | :--- |
| **Semantic Versioning** | Strictly **SemVer 2.0.0** (`MAJOR.MINOR.PATCH[-prerelease]`). Examples: `0.1.0-proposal`, `0.2.0-alpha.1`, `1.0.0-rc.1`, `1.0.0`. Pre-releases never auto-update `stable` channel users. |
| **Release Channels** | `stable` (default), `beta` (opt-in RC testing), `nightly` (CI artifacts from `main`, unsigned or dev-signed, clearly labeled). |
| **GitHub Releases & Supply Chain** | Triggered by annotated signed tags (`git tag -s v1.0.0`). Publishes installers, `SHA256SUMS.txt`, CycloneDX SBOM (`.sbom.json`), and GitHub Artifact Attestations (SLSA Build Level 2). |
| **Auto-Update Manifest** | **macOS:** Sparkle 2 `appcast.xml` signed with EdDSA (`ed25519` public key embedded in `Info.plist`). **Windows:** Signed JSON update feed / WinSparkle verifying SHA-256 + Authenticode signer thumbprint before launching installer. Supports percentage-based staged rollouts (10% -> 50% -> 100%) and instant rollback by reverting feed pointer. |
| **Crash Telemetry (Strictly Opt-In)** | **Disabled by default (`telemetry_enabled = false`).** Users are asked once on first launch with an explicit, un-checked opt-in checkbox (changeable anytime in *Settings -> Privacy*). When opted in, Crashpad captures a local minidump and displays a human-readable summary before upload. **Zero audio buffers, zero TAB/MIDI content, zero file paths containing usernames, and zero license keys are ever transmitted.** |

---

## 4. Automated Test Pyramid

```mermaid
flowchart TD
    L4["Layer 4: Manual Studio Sign-Off Checklist<br/>(Pre-Release Only · Real Guitars, Real Interfaces, DAW Hosts, Ear & Fretboard Audit)"]
    L3["Layer 3: UI & WebView E2E + Visual Regression (Playwright)<br/>(PR & Release · TAB Layout, Calibration Wizard, Theme Contrast, GP/XML/MIDI Export)"]
    L2["Layer 2: Offline Golden-WAV Accuracy Regression CI<br/>(Compact Suite on Every PR · Full Choralim-Bench Nightly & Pre-Release)"]
    L1["Layer 1: C++ / DSP Unit, Property & Real-Time Safety Tests (Catch2 + RTSan/ASan/UBSan)<br/>(Every Commit · Pitch, Onset, Viterbi, Ring Buffers, Serialization, Zero-Alloc RT)"]

    L1 --> L2 --> L3 --> L4
```

### Layer 1: C++ / DSP Unit & Real-Time Safety Tests (Catch2)
- **Scope:** Biquad/FIR filters, CQT/STFT windows, polyphonic pitch & inharmonicity estimators, onset peak-picking, Viterbi string/fret dynamic programming solver, lock-free SPSC/MPSC queues, `.gp` / MusicXML / MIDI serializers.
- **Sanitizers:** Executed in CI with AddressSanitizer (`ASan`), UndefinedBehaviorSanitizer (`UBSan`), ThreadSanitizer (`TSan` for lock-free ring buffers), and RealtimeSanitizer (`RTSan` for `processBlock`).
- **Execution Time Budget:** `< 90 seconds` on CI runners.

### Layer 2: Offline Golden-WAV Regression CI
- **PR Fast Gate (`Choralim-Bench-Mini`)** targets three minutes of multi-guitar recordings covering a clean Strat, humbucker LP, 7-string Drop A, acoustic steel and unison-fret passages. The [offline evaluator](../../tests/bench/README.md) runs `choralim-cli transcribe` for each recording. CI runs the labeled suite when its manifest or WAVs are present in `tests/fixtures/golden/`. A missing manifest, missing audio or failed transcription invalidates the run. The evaluator checks the three M1.3 gates and compares against `baseline_metrics.json` when supplied.
- **Synthetic checks** run through CTest with Python 3.10+ and a native build. These cover the CLI, scoring logic and generated WAVs without establishing accuracy on recorded guitars.
- **Recorded acoustic regression checks** use two fixed sets of GuitarSet pickup mixes. The [M1.3 results and reproduction steps](../../tests/bench/README.md#m13-dsp-regression-baselines) track DSP performance on uncalibrated guitars. Both sets currently miss the release thresholds. Calibrated electric DI validation remains outstanding.
- **Nightly / Pre-Release Full Gate (`Choralim-Bench v1`):** Full ~2.5-hour corpus executed on dedicated CI runner, generating HTML/Markdown accuracy scorecard, per-guitar confusion matrices, and latency histograms attached to release sign-off artifacts.

### Standalone take acceptance

The native test suite feeds a generated Drop A pluck through capture, background transcription and editing. It checks 44.1 kHz playback, the tuning snapshot, full-resolution WAV round trips, per-string MIDI and automatic stop. The WebView tests use a simulated host. Before signing off a hardware build, run the following on Windows and macOS.

1. Connect a guitar and choose the second input on a multi-input interface. With monitoring off, record a chord, a held note and a series of repeated plucks. Verify the recorded channel by listening back. Repeat at 44.1, 48 and 96 kHz.
2. Stop manually, then record a separate take to the two-minute limit. Confirm that transcription completes in both cases, including with the window hidden. Check that playback starts only on request.
3. Change the active profile. Confirm that the take keeps its original tuning. Move a note to an alternate position, type a two-digit fret and undo each change. Listen again to check that playback is unchanged.
4. Cancel each save dialog. Then save WAV and MIDI, reopen both in a DAW and compare note timing with the waveform. Check the per-string channels and verify that a same-string re-strike ends the earlier MIDI note.
5. Disconnect the interface during capture. Verify that captured audio can be saved, that a 44.1 kHz take plays at its original pitch and duration on a 48 kHz device, and that saving preserves the source rate and note timestamps. Close the app with a take present and choose **Keep working**. Check that the edits remain.

### Layer 3: UI & WebView Integration Tests (Playwright)
- **Scope:** Interactive TAB notation rendering, playhead/fretboard cursor synchronization, calibration flow state machine, dark/light studio theme contrast checks (WCAG AA), keyboard-first navigation, Undo/Redo, and export integrity (validating exported `.mid`, `.musicxml`, `.gp` against schema parsers).
- **Visual Regression:** Deterministic screenshot diffs across `1280x800`, `1920x1080`, and `2560x1440` (HiDPI 2x) viewports to enforce Choralim's studio-grade anti-slop UI bar.

### Layer 4: Manual Studio Sign-Off Checklist (Pre-Release Gate)

Before any `vX.Y.Z` tag is published to the `stable` channel, the QA Lead and Lead Session Guitarist must complete and attach this signed checklist to the GitHub Release issue:

- [ ] **Clean Install Verification:** Fresh macOS (Apple Silicon + Intel) and Windows (x64) VMs install cleanly with zero Gatekeeper or SmartScreen warnings.
- [ ] **Calibration UX & Accuracy Sanity:** Calibrate 1 single-coil guitar + 1 humbucker guitar + 1 acoustic guitar end-to-end; verify `< 45 s` calibration and visibly superior fret accuracy on 5th/9th/12th-fret unison riffs.
- [ ] **Real-World Play-Through:** Record a 3-minute mixed rhythm/lead take at `48 kHz / 64 smpl` on Focusrite Scarlett & UAD Apollo while monitoring live through *Neural DSP Archetype: John Mayer X* and *Gojira X* — 0 audible glitches, crisp live TAB sync.
- [ ] **Crash Recovery Drill:** Trigger forced crash in test plugin while recording; verify audio bypasses cleanly without pop and recorded DI + TAB remain intact.
- [ ] **DAW Host Matrix Pass:** Load Choralim VST3/AU inside Logic Pro, Ableton Live, Reaper, and Cubase; confirm `auval` + `pluginval` Level 10 pass, session save/recall, and export to Guitar Pro 8 / MuseScore.
- [ ] **Privacy & Auto-Update Check:** Confirm telemetry defaults to OFF on fresh profile; verify staged update check against beta feed succeeds and validates signature.
