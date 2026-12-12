# Contributing to Choralim

Thank you for your interest in contributing to **Choralim** (`https://github.com/longseb/choralim`) — an open-source, studio-grade guitar-to-TAB transcription and calibration workstation built for working musicians, producers, and audio engineers.

We welcome contributions across DSP/MIR engineering, real-time audio & plugin hosting, studio-grade UI/UX, acoustic ground-truth datasets, and documentation. Because Choralim targets commercial pro-audio reliability, every contribution is held to clear engineering and craft standards.

---

## Ways to Contribute

| Domain | Examples of High-Impact Contributions |
| :--- | :--- |
| **DSP & MIR Transcription** | Polyphonic pitch estimation, onset detection, string inharmonicity ($B_s$) modeling, Viterbi fretboard path optimization, articulation classifiers (bends, slides, palm mutes, harmonics). |
| **Real-Time Audio & Plugin Hosting** | Lock-free ring buffers, CoreAudio / ASIO / WASAPI backends, out-of-process VST3/AU crash isolation, Plugin Delay Compensation (PDC), `pluginval` / `auval` compliance. |
| **UI / UX & Interactive Notation** | High-DPI SVG/Canvas TAB rendering, live fretboard & playhead sync, calibration wizard flows, keyboard-first editing, Guitar Pro (`.gp`) / MusicXML / MIDI exporters. |
| **Acoustic Benchmark Datasets** | Annotated DI / mic captures (96 kHz / 24-bit WAV + verified `.jams`/`.gp` ground truth) across diverse guitars, pickups, extended-range tunings, and acoustic instruments. |
| **QA, Docs & Release Engineering** | Hardware/interface compatibility reports, third-party plugin test matrices, CI automation, tutorials, and packaging refinements. |

---

## Engineering & Craft Standards

### 1. Real-Time Audio Thread Safety (Non-Negotiable)
Code executing on the real-time audio callback thread (`processBlock` / `IOProc` / `bufferSwitch`) **must never**:
- Allocate or deallocate heap memory (`new`, `delete`, `malloc`, `std::vector::push_back`, `std::string`).
- Acquire blocking locks (`std::mutex`, OS semaphores, priority-inverting primitives).
- Perform disk I/O, logging, Objective-C message dispatch, or system calls.
- Throw or catch C++ exceptions.

All communication between the audio thread, transcription worker, and UI must pass through bounded lock-free SPSC/MPSC queues or atomic snapshots.

### 2. Acoustic Accuracy & Calibration Discipline
Any pull request modifying transcription DSP, pitch tracking, calibration math, or fret assignment **must**:
- Include unit tests (Catch2) covering edge cases (unison frets, low `A1`/`B1` extended range, palm-muted transients, bends).
- Report before/after metrics on the offline golden-WAV suite (`Choralim-Bench-Mini`), verifying zero regressions beyond CI tolerances (see [QA_AND_RELEASE_PLAN.md](docs/qa/QA_AND_RELEASE_PLAN.md)).

### 3. The Anti-Slop UI & Design Bar
Choralim's interface is modeled after precision studio hardware and reference audio tools (Neural DSP, FabFilter, Teenage Engineering, Logic Pro). Every UI pull request must meet this visual and ergonomic bar:
- **Zero Generic Slop:** No gratuitous purple/neon AI gradients, no floating decorative glassmorphism cards, no bloated hero banners inside workspace views, and no unaligned spacing.
- **Studio Legibility:** Crisp typography, deliberate contrast ratios (WCAG AA minimum) legible in dimly lit control rooms, clean tabular numerals for meters/BPM/frets, and 60/120 fps frame pacing.
- **Musician Ergonomics:** Keyboard-first navigation, low visual noise during recording, and unmistakable visual state for dry DI tap vs. wet monitor bypass, calibration lock, and active record arm.
- **Proof Required:** Every UI PR must attach clean **before/after screenshots or short screen recordings** verified at both standard (`1x`) and HiDPI (`2x`) scaling.

---

## Development Roadmap & Local Setup

Choralim is developed in structured phases so contributors can immediately engage with the current codebase while preparing for the native DSP engine:

### Phase 0 — Interactive Prototype, Architecture & QA Spec *(Current)*
- Clone the repository:
  ```bash
  git clone https://github.com/longseb/choralim.git
  cd choralim
  ```
- Inspect the interactive web prototype, architecture docs (`docs/`), and QA plan (`docs/qa/QA_AND_RELEASE_PLAN.md`).
- Validate formatting, HTML/JS structure, and documentation links locally before opening a PR.

### Phase 1 — Native C++20 / Audio Engine & WebView Shell *(Upcoming)*
- **Prerequisites:**
  - **macOS:** Xcode 15+, CMake 3.28+, Ninja, Apple Silicon or Intel Mac (macOS 13+).
  - **Windows:** Visual Studio 2022 (MSVC v143 / C++20) or Clang-CL, CMake 3.28+, Ninja, Windows 10/11 SDK.
  - **UI / Tests:** Node.js 20 LTS (Playwright UI tests & WebView bundle), Python 3.11+ (offline acoustic evaluation & `mir_eval` scoring scripts).
- **Planned Build & Test Commands:**
  ```bash
  cmake -B build -G Ninja -DCHORALIM_BUILD_TESTS=ON -DCHORALIM_ENABLE_SANITIZERS=ON
  cmake --build build --parallel
  ctest --test-dir build --output-on-failure
  ```

---

## Pull Request Workflow

1. **Discuss First for Large Changes:** Open a GitHub Issue or Discussion before starting major architectural or DSP changes so we can align on design and avoid wasted effort.
2. **Fork & Branch:** Create a focused branch from `main` using descriptive names (`feat/viterbi-inharmonicity`, `fix/scarlett-48k-xrun`, `docs/calibration-guide`).
3. **Commit Style:** Follow [Conventional Commits](https://www.conventionalcommits.org/):
   - `feat(dsp): add per-string inharmonicity estimator`
   - `fix(host): guard VST3 latency change during transport stop`
   - `docs(qa): update plugin compatibility matrix`
   - `test(bench): add Drop A 7-string golden fixture`
4. **Keep PRs Focused:** One logical change per PR. Fill out every section of `.github/PULL_REQUEST_TEMPLATE.md`.
5. **CI Must Pass:** Ensure all GitHub Actions checks (hygiene, linting, unit tests, golden-WAV checks) are green prior to requesting review.

---

## Acoustic Dataset Contributions

If you are contributing audio recordings or calibration sweeps to `Choralim-Bench`:
- Recordings must be **your original performance** and clearly licensed under **CC-BY-4.0** or **CC0-1.0** (no copyrighted commercial stems or covers).
- Do **not** commit large raw WAV files directly to Git history; open an issue tagged `dataset` so maintainers can coordinate Git LFS / external benchmark archive ingestion.
- Include instrument metadata (guitar model, pickup position, string gauge, tuning, interface, sample rate/bit depth).

---

## Licensing & Code of Conduct

- All contributions to Choralim are licensed under the **Apache License, Version 2.0** (see [LICENSE](LICENSE)) under the inbound=outbound model (Section 5 of Apache-2.0).
- By participating in this repository, you agree to abide by our [Code of Conduct](CODE_OF_CONDUCT.md).
- For security vulnerabilities, **never** open a public issue; follow [SECURITY.md](SECURITY.md).
