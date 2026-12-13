# AGENTS.md — Repository Guide for Coding Harnesses (T3 Code, Codex, Claude Code, Antigravity)

> **Product Name:** **Choralim** *(inspired by Lune's signature catalyst weapon in Clair Obscur: Expedition 33)*  
> **Repository:** `https://github.com/LongSeb/choralim`  
> **Target Platforms:** macOS (`arm64` + `x86_64`, CoreAudio / AU / VST3 / CLAP) & Windows (`x64` / `ARM64`, WASAPI Exclusive / optional ASIO / VST3 / CLAP)

---

## 1. Product Mission (Read This First)

This is a **commercial-grade, open-source guitar transcription and tablature studio** built to the engineering and aesthetic bar of **Neural DSP** and **Shure**.

Core user workflow & non-negotiable requirements:
1. **Per-String Guitar Calibration (6 & 7-String + Custom Tunings):** Users pick a preset (`E Standard`, `Drop D`, `Eb Standard`, `DADGAD`, `B Standard 7-Str`, `Drop A 7-Str`) or set every string's tuning manually, then pluck each string individually. The engine measures fundamental $f_0$, Fletcher stiff-string inharmonicity ($B$), pickup comb-filter notches, and attack/decay envelope so it accurately distinguishes identical pitches played on different strings/frets (e.g., `E4` on Str 1 Fret 0 vs. Str 2 Fret 5 vs. Str 3 Fret 9).
2. **Dual-Path Signal Chain & Third-Party Plugin Host (No Quad Cortex Needed):** Guitarists plug straight into an audio interface and monitor through **Neural DSP** (e.g., *Archetype: John Mayer X*) or other VST3/AU plugins at `< 6 ms` round-trip latency (**Tap B**), while the transcription engine receives a lossless, uncolored **Dry DI** split (**Tap A**) taken directly after the ADC. Also builds as a `0-sample` latency DAW plugin (VST3/AU/CLAP) for Insert Slot 1 before an amp sim.
3. **90–100% Starting Tab + Fast Human Editing:** On-device AI (`ChoralimNet-v1` via ONNX Runtime: CoreML on macOS, DirectML on Windows) + Viterbi HMM fretboard solver generates playable tabs, quietly flags only `< 85%` ambiguous string guesses, supports 1-click **Move to Alternate String** re-voicing, punch-in bar re-recording, and Guitar Pro (`.gp`), MusicXML, MIDI, and ASCII export.
4. **Phase 2 Acoustic / Microphone Input:** Room noise-floor profiling, microphone SNR readiness meter, and body-resonance whitening so acoustic guitars through any mic work with the same calibration workflow.

---

## 2. Single Sources of Truth in This Repo

Read these before designing or implementing any subsystem:

| Area | Canonical Document |
| :--- | :--- |
| **T3 Code Handoff & Phase 1 Sprint Plan** | `docs/HANDOFF_T3_CODE.md` |
| **Executive Product Proposal & Roadmap** | `docs/PROPOSAL.md` |
| **C++/JUCE 8 DSP, Calibration, ONNX ML & Plugin Host** | `docs/architecture/DSP_AND_ML_ARCHITECTURE.md` |
| **UI/UX Design System, Tokens, Themes & Anti-Slop Rules** | `docs/design/DESIGN_SYSTEM.md` |
| **Acoustic Benchmarks (`Choralim-Bench v1`), QA & Releases** | `docs/qa/QA_AND_RELEASE_PLAN.md` |
| **Clickable Phase 0 Desktop Prototype (Reference UX)** | `prototype/index.html`, `prototype/styles.css`, `prototype/app.js` |
| **Commercial Launch Site (GitHub Pages)** | `docs/index.html`, `docs/styles.css`, `docs/script.js` |

---

## 3. Locked Technical & Licensing Decisions

- **Desktop & Audio Stack:** C++20 + **JUCE 8** (CoreAudio / WASAPI Exclusive + opt-in ASIO CMake flag / VST3 / AU / CLAP) + embedded OS WebView (`WKWebView` on macOS, `WebView2` on Windows via JUCE 8 `WebBrowserComponent`) + **ONNX Runtime C++** (`CoreMLExecutionProvider` / `DmlExecutionProvider` / AVX2 CPU fallback).
- **Clean Core Isolation:** Keep all pure DSP, calibration physics, Viterbi HMM decoding, and Tab AST/export code inside `core/` (`libchoralim-core`, C++20, **zero JUCE headers**) so it compiles standalone, tests rapidly with Catch2, and stays cleanly reusable.
- **Recommended Open-Source Licensing Strategy (Approved: "Whatever is best"):**
  - Keep pure core libraries (`core/libchoralim-core`, `docs/`, `prototype/`) **Apache-2.0** (permissive + patent grant).
  - License the JUCE 8 native desktop app / plugin host shell (`app/`, `plugin/`) under **GPLv3** (matching JUCE 8's free open-source license, the same proven commercial-OSS pattern used by *Surge XT*, *Vital*, and *Cardinal*), preserving a clean path to commercial dual-licensing if a JUCE commercial license is acquired later.
- **Real-Time Audio Thread Rules (STRICT):** Zero heap allocations (`new`/`malloc`/`std::vector::push_back`), zero mutex locks, zero file/network I/O, zero exceptions on the audio callback thread. Communicate exclusively via lock-free SPSC ring buffers and atomics. Enforce with RTSan in CI.
- **Third-Party Plugin Crash Isolation:** Run VST3/AU/CLAP scanning (`choralim-scanner`) and hosted monitor plugins (`choralim-plugin-host`) out-of-process so a third-party plugin crash never drops Tap A Dry DI capture.

---

## 4. Aesthetic, Theme & Anti-Slop Guardrails

- **Design North Stars:** *Constellation Space* (obsidian darkroom `#000000`/`#0C0C0F`, `1px` hairline structural grids `rgba(255,255,255,0.085)`, `#F3F1EE` warm off-white, `Inter Tight` + `Inter` + `JetBrains Mono`) × *Neural DSP Archetype: John Mayer X* (studio-noir tactile restraint: brushed aluminum knobs, ruby/amber jewel lamps, dark-rosewood fretboard, 20% tactile hardware budget).
- **Theme Architecture Requirement:** All colors MUST come from semantic CSS custom properties (`var(--accent-primary)`, `var(--surface-1)`, etc. — never hardcoded hex values in components). Support switchable themes via `data-theme`:
  - `obsidian-amber` *(default studio-lighting theme)*
  - `royal-purple` *(stakeholder's favorite color — deep royal amethyst/velvet studio noir, NOT cheap cyberpunk neon; see Section 10 of `docs/design/DESIGN_SYSTEM.md`)*
- **Anti-Slop Gate:** Zero emojis as UI icons, zero sparkle/AI-magic marketing copy, zero fake progress animations, zero cluttered confidence badges on high-confidence notes. Every UI PR must pass the 10-rule checklist in `docs/design/DESIGN_SYSTEM.md`.

---

## 5. Verification Before Pushing

- Run JS syntax and link validation matching `.github/workflows/ci.yml` (`node --check` on JS files, no broken local Markdown/HTML links, no raw audio blobs > 10 MB committed to Git).
- Once Phase 1 C++ code lands (`CMakeLists.txt` present), `.github/workflows/ci.yml` automatically activates macOS Universal + Windows x64 CMake/Ninja builds, Catch2 unit tests, and golden-WAV accuracy regression gates.
- GitHub Actions only allows `hashFiles()` in **step-level** expressions. Using it in a `jobs.<id>.if:` fails the whole workflow at parse time ("No jobs were run").

---

## 6. Agent Model Roster (Owner-Set)

When spawning or resuming delegated agents, use these models unless the owner says otherwise:

| Role | Provider / Model |
| :--- | :--- |
| Raw coding (C++ core, JUCE app/plugin, tests, build/CI) | Gemini 4 Neon on `antigravity` / `gemini-4-neon` with `thought_level: high` |
| UI/UX, brand craft, and customer-facing polish (**permanent**) | Codex — `gpt-6.3-astra` |
| Anti-slop reviewer for everything customer-facing (`docs/` site, `prototype/`, `ui/`) | Codex — `gpt-6.3-astra` |
| Director / orchestrator | Codex — `gpt-6.3-astra` |

If Neon is quota-limited, use `claudeAgent` / `claude-opus-5-5` while it has credits. If both engineering providers exhaust their credits, use `codex_2` / `gpt-6.2-sol` with high effort for non-Astra assignments. Return engineering assignments to Neon once a successful run confirms availability. Let active work finish before changing its model and preserve work on disk when resuming. Keep every existing `gpt-6.3-astra` assignment on Astra throughout.
