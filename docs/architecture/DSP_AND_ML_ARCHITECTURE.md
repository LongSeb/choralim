# Choralim — DSP, Audio Systems & On-Device ML Architecture Specification

**Document ID:** `CHORALIM-ARCH-001`  
**Status:** Baseline Architecture Specification (v1.0)  
**Target Platforms:** macOS 13+ (Apple Silicon `arm64` & Intel `x86_64` Universal Binary), Windows 10/11 (`x64` / `arm64`)  
**Distribution Targets:** Standalone Studio Application + Native DAW Plugins (`VST3`, `AU`, `CLAP`, `AAX`)  

---

## Table of Contents

1. [Cross-Platform Audio & Application Stack](#1-cross-platform-audio--application-stack)
2. [Real-Time Audio Engine & Threading Architecture](#2-real-time-audio-engine--threading-architecture)
3. [Per-String Calibration & Acoustic Fingerprinting Engine](#3-per-string-calibration--acoustic-fingerprinting-engine)
4. [Hybrid DSP + On-Device AI Transcription Pipeline](#4-hybrid-dsp--on-device-ai-transcription-pipeline)
5. [Dual-Path Signal Chain & Third-Party Plugin Integration](#5-dual-path-signal-chain--third-party-plugin-integration)
6. [Phase 2: Acoustic Guitar & Microphone Input Architecture](#6-phase-2-acoustic-guitar--microphone-input-architecture)
7. [System Architecture Diagrams](#7-system-architecture-diagrams)
8. [Latency & Performance Budgets](#8-latency--performance-budgets)

---

## 1. Cross-Platform Audio & Application Stack

### 1.1 Candidate Stack Evaluation

Building a commercial-grade guitar transcription studio requires solving four hard engineering constraints simultaneously:
1. **Ultra-low-latency audio I/O** (`< 6 ms` round-trip) across macOS CoreAudio and Windows ASIO / WASAPI Exclusive.
2. **Dual-role plugin architecture**: Choralim must both *host* third-party plugins (Neural DSP, Helix Native, AmpliTube) in Standalone mode and *compile as* a zero-latency `VST3`/`AU`/`CLAP`/`AAX` DAW plugin sharing the exact same DSP/ML codebase.
3. **Deterministic real-time audio execution** with zero GC pauses, zero heap allocations, and SIMD-vectorized DSP kernels.
4. **High-DPI, 60–120 FPS interactive tablature UI** (smooth scrolling score, real-time fretboard visualizer, waveform + pitch-bend curve overlays, low-confidence candidate editing).

| Engineering Criterion | Option A: C++20 + JUCE 8 (Native JUCE UI) | Option B: Rust (`cpal` / `nih-plug`) + Tauri | Option C (Recommended): **C++20 + JUCE 8 DSP/Host Core + Embedded WebView UI (React/TS + Canvas/WebGL2)** |
| :--- | :--- | :--- | :--- |
| **macOS CoreAudio & AU/VST3/CLAP** | Native, battle-tested across commercial DAWs & Neural DSP/FabFilter products | `cpal` CoreAudio backend lacks full aggregate/clock-drift handling; **no mature AU/VST3 plugin host crate** | **Identical to Option A**: production-grade CoreAudio HAL, AUv2/v3, VST3, CLAP (via `clap-juce-extensions`), AAX |
| **Windows ASIO & WASAPI Exclusive** | First-class ASIO 2.3 + WASAPI Exclusive Event-Driven support | `cpal` ASIO support is experimental; WASAPI Exclusive event mode requires custom Win32 work | **First-class** ASIO 2.3 + WASAPI Exclusive Event-Driven + multi-channel device routing |
| **Hosting 3rd-Party Plugins (Neural DSP, etc.)** | Built-in `AudioPluginFormatManager` (VST3, AU, AUv3) + custom CLAP host | **Major Blocker**: Would require writing a full VST3/AU/DPI/Cocoa/HWND windowing host from scratch (12+ engineer-months) | **Full native hosting** with native Cocoa (`NSView`) & Win32 (`HWND`) plugin editor embedding + out-of-process sandbox |
| **Choralim as DAW Plugin (VST3/AU/AAX)** | Single CMake target compiles Standalone + VST3 + AU + AAX | `nih-plug` supports VST3/CLAP only; **no native AU or AAX** (blocks Logic Pro & Pro Tools users) | **Single CMake codebase** targets Standalone, VST3, AU, CLAP, and AAX |
| **UI Velocity & Tab Rendering Quality** | Slow iteration; JUCE `Graphics` software rasterizer struggles with complex vector scores unless custom OpenGL/Metal written | High UI velocity; Canvas2D/WebGL2/SVG score rendering; rich ecosystem | **Best of both worlds**: JUCE 8 `WebBrowserComponent` (`WKWebView` on macOS, `WebView2` on Windows) + React 19 / TypeScript / Canvas2D-WebGL2 score engine |
| **On-Device ML Runtime Integration** | Native C++ ONNX Runtime (`libonnxruntime`) with CoreML EP & DirectML EP | `ort` crate wraps C++ ONNX Runtime via FFI (viable, minor friction with CoreML/DirectML linking) | **Direct C++ ABI** to ONNX Runtime (CoreML EP on macOS, DirectML EP on Windows) + zero-copy tensor buffer reuse |
| **Real-Time Memory Safety** | Disciplined RT-safe C++20 (static analysis, sanitizers, `clang-tidy`, RT-allocators) | Compile-time borrow checker (strong safety, though RT allocation discipline still manual) | RT-safe C++20 core + custom `realtime_assert` allocator traps in Debug/CI builds |
| **Binary Size & Licensing** | ~25–45 MB; JUCE 8 is GPLv3/AGPLv3 for open-source (commercial license optional for closed builds) | ~15–25 MB; MIT/Apache-2.0 | ~35–55 MB (including ONNX Runtime + FP16 model); OS-provided WebViews add **0 MB** browser bundle overhead |

### 1.2 Winning Stack Decision & Justification

**Selected Stack: C++20 + JUCE 8 (Audio, DSP, Plugin Host & DAW Plugin Target) + Embedded OS WebView UI (JUCE 8 `WebBrowserComponent` / React 19 + TypeScript + Canvas/WebGL2) + ONNX Runtime C++ (CoreML / DirectML).**

#### Why This Stack Wins Commercially & Technically
1. **Plugin Hosting + Multi-Format DAW Plugin Parity**: The single non-negotiable requirement of Choralim is hosting third-party amp sims (Neural DSP, Helix Native, AmpliTube) in Standalone mode *and* shipping Choralim itself as an AU (Logic Pro), VST3 (Ableton, Cubase, Reaper, FL Studio), CLAP (Bitwig, Reaper), and AAX (Pro Tools) plugin. JUCE 8 is the only cross-platform C++ framework that handles Cocoa/Win32 native plugin window scaling, HIDPI awareness, AU validation (`auval`), VST3 `IParameterChanges`, and DAW `AudioPlayHead` sync reliably across every major DAW.
2. **Modern Commercial Audio UI Pattern**: Shipping a Chromium bundle (Electron) adds 180+ MB and unacceptable memory/IPC overhead inside a DAW plugin. By using JUCE 8's native **`WebBrowserComponent`** (`WKWebView` on macOS, Edge `WebView2` on Windows) with binary resource serving and lock-free state streaming—the same architectural paradigm adopted across modern commercial audio suites—Choralim gets 60–120 FPS hardware-accelerated Canvas/WebGL2 tablature and fretboard rendering with zero browser runtime bloat.
3. **Platform-Specific Audio & Acceleration Alignment**:
   - **macOS (`arm64` + `x86_64` Universal Binary)**: CoreAudio HAL with `AudioWorkgroup` thread registration, native `AudioUnit` + `VST3` + `CLAP` hosting, and **ONNX Runtime CoreML Execution Provider** executing inference on Apple Silicon ANE/Metal GPU without touching CPU audio cores.
   - **Windows (`x64` / `arm64`)**: ASIO 2.3 for pro audio interfaces and **WASAPI Exclusive Event-Driven Mode** as a zero-driver-install low-latency fallback (sub-6 ms on modern interfaces), native `VST3` + `CLAP` hosting, and **ONNX Runtime DirectML Execution Provider** dispatching neural transcription to DX12 GPUs (NVIDIA, AMD, Intel Arc/iGPU) with deterministic AVX2/AVX-512 CPU fallback (`MLAS`).
4. **Open-Source Licensing Hygiene**:
   - **JUCE 8**: Open-source builds distribute under **GPLv3** (or AGPLv3); core DSP math, calibration engine, Tab AST, and Viterbi decoder live in a pure C++20 static library (`libchoralim-core`, MIT/Apache-2.0 licensed, zero JUCE headers) cleanly decoupled from the JUCE shell (`choralim-host` / `choralim-plugin`).
   - **Steinberg ASIO SDK**: Because the Steinberg ASIO SDK license prohibits redistributing ASIO headers under GPL, Choralim enables ASIO via an opt-in CMake build flag (`-DCHORALIM_ENABLE_ASIO=ON` with local SDK path) for signed official releases and developer builds, while open-source CI builds default cleanly to WASAPI Exclusive Event Mode + Steinberg-free VST3/CLAP.

### 1.3 Modular Repository & Library Boundaries

```text
choralim/
├── core/                  # Pure C++20 (MIT/Apache-2.0, zero JUCE/UI deps)
│   ├── dsp/               # VQT/CQT, high-res STFT, HPSS, pitch & partial tracker
│   ├── calibration/       # Fletcher B solver, pickup notch estimator, GuitarProfile JSON
│   ├── ml/                # ONNX Runtime C++ wrapper (CoreML / DirectML / CPU EP)
│   ├── decoder/           # Viterbi/HMM fretboard disambiguator, technique classifier
│   └── tab/               # Canonical Tab AST, rhythm quantizer, GP/MusicXML/MIDI/ASCII exporters
├── audio-engine/          # C++20 + JUCE 8: Audio I/O, lock-free queues, dual-path router, PDC
├── plugin-sandbox/        # Out-of-process VST3/AU/CLAP scanner & crash-isolated host worker
├── targets/
│   ├── standalone/        # Standalone desktop studio (Mode A)
│   └── daw-plugin/        # VST3 / AU / CLAP / AAX zero-latency capture plugin (Mode B)
└── ui/                    # React 19 + TypeScript + Canvas/WebGL2 Tab & Fretboard Engine
```

---

## 2. Real-Time Audio Engine & Threading Architecture

### 2.1 Threading Topology & Strict Real-Time Invariants

Choralim enforces a strict **Four-Domain Threading Model**. The Real-Time Audio Callback Thread is isolated from all ML inference, file I/O, and UI rendering:

| Thread Domain | OS Priority / Scheduling | Allowed Operations | Forbidden Operations |
| :--- | :--- | :--- | :--- |
| **1. RT Audio Thread** (`AudioCallback`) | macOS: CoreAudio `os_workgroup_t` (RT time-constraint); Windows: MMCSS `"Pro Audio"` (`AvSetMmThreadCharacteristicsW`) | SIMD DSP (`float32`), input trim, lossless Tap A/B split, lock-free SPSC ring push, atomic reads, hosted plugin `processBlock` (or SHM wake to sandbox) | `malloc`/`free`/`new`, `std::mutex`, syscalls, disk I/O, logging, Objective-C message sends, exceptions |
| **2. DSP + ML Analysis Worker** | High-priority normal thread (`QOS_CLASS_USER_INITIATED` / `THREAD_PRIORITY_ABOVE_NORMAL`), pinned off audio P-cores when possible | Pop from DI SPSC ring, VQT/STFT feature extraction, Fletcher $B$ peak refinement, ONNX Runtime inference (CoreML/DirectML), incremental Viterbi beam search | Blocking the RT Audio Thread |
| **3. Disk / Session I/O Thread** | Normal / Background priority | Dual-track WAV streaming (`Tap A` Dry DI + `Tap B` Wet Stereo) via lock-free disk FIFO, Guitar Profile persistence, `.gp`/MusicXML export | Any interaction with audio callback except lock-free FIFO drain |
| **4. UI / Main Message Thread** | Standard OS UI event loop (60–120 Hz `vsync`) | WebView rendering, Tab AST display, user edits, 60 Hz meter/tuner polling, plugin editor native windows | Direct DSP math or synchronous waits on ML inference |

### 2.2 Lock-Free Memory & Communication Primitives

- **Denormal Protection**: On audio callback entry, flush-to-zero (`FTZ`) and denormals-are-zero (`DAZ`) flags are enforced via `ScopedNoDenormals` (`_MM_SET_FLUSH_ZERO_MODE` / `_MM_SET_DENORMALS_ZERO_MODE` on x86_64; `FPCR.FZ = 1` on ARM64) to prevent 100× CPU spikes during decaying guitar tails.
- **Audio → Analysis SPSC Ring Buffer**:
  - Pre-allocated contiguous circular buffer sized to $2^{16}$ samples (`65,536` float32 samples = `1.365 s` at 48 kHz = `256 KB`), guaranteeing zero heap growth even if the OS briefly stalls the ML thread.
  - Cache-line padded atomic cursors (`alignas(64) std::atomic<uint64_t> writeIdx`, `alignas(64) std::atomic<uint64_t> readIdx`) using `memory_order_release` on producer advance and `memory_order_acquire` on consumer load to eliminate false sharing.
  - Side-channel **Metadata Ring** transfers sample-accurate monotonic frame timestamps, DAW `AudioPlayHead` state (`bpm`, `ppqPosition`, `timeSigNumerator/Denominator`, `isPlaying`, `isRecording`), and measured Tap B PDC offset once per audio block.
- **Audio ↔ UI Bridge**:
  - Control parameters (input gain, monitor mix, bypass, mute) use `std::atomic<float>` with one-pole zipper-free exponential smoothing on the audio thread.
  - Visual telemetry (peak/RMS meters, real-time strobe tuner cents, scrolling waveform, live tab events) is packed into compact binary frames (`ArrayBuffer`) and pushed to `WebBrowserComponent` at 60 Hz—never raw JSON strings per audio block.
- **CI Real-Time Allocation Guard**: Debug and CI integration tests link a custom global `operator new` / `malloc` hook enabled on the audio thread (`RTAllocGuard`) that hard-aborts immediately if any audio-thread code path triggers a heap allocation or lock contention.

---

## 3. Per-String Calibration & Acoustic Fingerprinting Engine

### 3.1 The Physics of String/Fret Disambiguation

A 24-fret, 6-string guitar in standard tuning has up to **4–5 physically distinct `(string, fret)` positions** for the exact same pitch. Consider **E4 ($f_0 = 329.63\text{ Hz}$)**:

| Position `(String, Fret)` | Typical Electric Gauge | Vibrating Length $L(k)$ ($L_0 = 648\text{ mm}$) | Core / Construction | Relative Inharmonicity $B(s,k)$ | Pickup Notch Ratio $x_p / L(k)$ (Bridge PU $x_p=42\text{ mm}$) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **String 1, Fret 0 (Open)** | `0.010"` ($0.254\text{ mm}$) | $648.0\text{ mm}$ | Plain steel, nut-terminated | $B_{1,0} \approx 3.8 \times 10^{-5}$ (**Baseline $1\times$**) | $0.0648$ (1st notch near partial $n \approx 15$) |
| **String 2, Fret 5** | `0.013"` ($0.330\text{ mm}$) | $485.5\text{ mm}$ | Plain steel, fretted | $B_{2,5} = 1.78 \, B_{2,0} \approx 1.8 \times 10^{-4}$ (**~4.7×**) | $0.0865$ (1st notch near $n \approx 11.6$) |
| **String 3, Fret 9** | `0.017"` ($0.432\text{ mm}$) | $385.3\text{ mm}$ | Plain steel, fretted | $B_{3,9} = 2.83 \, B_{3,0} \approx 7.6 \times 10^{-4}$ (**~20×**) | $0.1090$ (1st notch near $n \approx 9.2$) |
| **String 4, Fret 14** | `0.026"` wound (core $\approx 0.014''$) | $288.6\text{ mm}$ | Hex steel core + nickel wrap | $B_{4,14} = 5.04 \, B_{4,0} \approx 4.9 \times 10^{-4}$ (**~13×**) + wound timbre | $0.1455$ (1st notch near $n \approx 6.9$) |

Pitch alone cannot separate these four positions. **Choralim exploits four coupled physical invariants** calibrated directly from the user's actual guitar, strings, tuning, and pickup selection:

#### 1. Fletcher Stiff-String Inharmonicity & Length-Scaling Law
An ideal string has purely harmonic partials $f_n = n f_0$. A real steel or nylon guitar string possesses flexural rigidity $E I$, governed by the fourth-order Euler-Bernoulli stiff-string wave equation:

$$\frac{\partial^2 y}{\partial t^2} = \frac{T}{\mu} \frac{\partial^2 y}{\partial x^2} - \frac{E I}{\mu} \frac{\partial^4 y}{\partial x^4}$$

Solving for pinned boundary conditions yields **Fletcher's (1964) dispersion relation**:

$$f_n = n f_0 \sqrt{1 + B n^2}$$

where the dimensionless inharmonicity coefficient $B$ for a solid cylindrical wire of Young's modulus $E$, diameter $d$, area moment of inertia $I = \frac{\pi d^4}{64}$, tension $T$, and vibrating length $L$ is:

$$B = \frac{\pi^2 E I}{T L^2} = \frac{\pi^3 E d^4}{64 T L^2}$$

Two physical consequences make $B$ an extraordinary acoustic fingerprint:
- **Dramatic $d^4$ diameter sensitivity & plain/wound discontinuity**: Increasing plain wire gauge from `0.010"` to `0.017"` increases $d^4$ by $8.35\times$. Conversely, transitioning from a plain G string (`0.017"` solid) to a wound D string (`0.026"` overall, `0.014"` steel core) causes a sharp, predictable drop in $I_{\text{eff}}$ because the helical wrap contributes mass $\mu$ without proportionate bending stiffness.
- **Exact Fret-Scaling Law ($B \propto L^{-2}$)**: Fretting string $s$ at fret $k$ shortens the vibrating length geometrically under 12-TET:

$$L(k) = L_0 \cdot 2^{-k/12}$$

Substituting $L(k)$ into $B \propto L^{-2}$ (with empirical exponent $\gamma_s \approx 2.0$ absorbing minor string-action deflection tension shift $\Delta T(k)$) yields the **Predictive Inharmonicity Surface**:

$$B_{\text{pred}}(s, k) = B_{s,0} \cdot \left(\frac{L_0}{L(k)}\right)^{\gamma_s} = B_{s,0} \cdot 2^{\gamma_s k / 12}$$

For $\gamma_s = 2.0$, fretting at the 12th fret ($L = L_0 / 2$) **quadruples** $B$ ($B(s,12) = 4 B_{s,0}$), and fretting at fret 14 multiplies $B$ by $5.04\times$. In cents, the sharp stretch of partial $n$ is $\Delta c_n \approx \frac{600}{\ln 2} B n^2 \approx 865.6 \, B n^2$. At $n = 10$, String 1 open stretches by only `+3.3 cents`, whereas String 3 fret 9 stretches by `+65.8 cents`—easily measurable to `< 0.5 cent` precision on a clean DI signal.

#### 2. Magnetic Pickup Spatial Comb-Filtering
A magnetic pickup positioned at fixed distance $x_p$ from the bridge acts as a spatial velocity/displacement sampler with aperture width $w_p$, imposing a deterministic comb filter across partials $n$:

$$H_{\text{PU}}(n; k) \propto \left| \sin\left(\frac{n \pi x_p}{L(k)}\right) \right| \cdot \operatorname{sinc}\left(\frac{n w_p}{L(k)}\right)$$

As $L(k)$ shortens with fret $k$, the exact partial indices experiencing spectral notches ($n \approx m \cdot L(k) / x_p$) shift downward predictably. Even if two `(string, fret)` candidates happen to exhibit similar $B$ (e.g., an unusual custom wound G gauge), their different vibrating lengths $L(k)$ produce distinct harmonic notch signatures.

#### 3. Partial-Dependent Damping & Nut vs. Fret Termination
Open strings ($k = 0$) terminate against a rigid nut (bone/GraphTech/metal), yielding slower high-partial decay $\tau_s(n)$ than fretted notes ($k > 0$), where the fingertip behind the fret wire adds viscoelastic damping. Furthermore, wound strings exhibit higher internal frictional damping at high partials ($n > 8$) and distinctive broadband pick-scrape transients across the windings.

#### 4. Harmonic Spectral Tilt & Attack Transient Signature
String gauge, winding construction, and string-to-pickup magnet distance define a per-string spectral centroid, spectral slope (dB/octave), and high-frequency attack flux (2–10 kHz in the first 15 ms).

---

### 3.2 Guided Per-String Calibration Protocol

Calibration runs in **30–50 seconds** per guitar/tuning/pickup configuration and is cached indefinitely as a reusable profile:

1. **Instrument Setup**:
   - Select string count (`6-string`, `7-string`, extensible to `8-string`/baritone), scale length preset (e.g., `25.5"`, `24.75"`, multi-scale), pickup switch label (e.g., `Neck`, `Bridge`, `Pos 4`), and tuning preset (`E Standard`, `Drop D`, `Eb`, `Drop C`, `DADGAD`, `B Standard 7-String`, `Drop A`, or arbitrary per-string note + reference pitch $A_4 \in [415, 466]\text{ Hz}$).
2. **Step 1 — Silence & Noise Floor Capture (3 s)**:
   - Hands off strings. Measures RMS noise floor (dBFS), DC offset, and 50/60 Hz mains hum + odd harmonics (150/180 Hz, 250/300 Hz) to build a lightweight notch/SNR mask for analysis.
3. **Step 2 — Open-String Plucks (Required, ~25 s)**:
   - Guided UI prompts the guitarist from lowest string to highest string.
   - User plucks each open string **3 times** at normal playing velocity, letting each ring for `~1.5 s` before muting.
   - **Real-Time Quality Gate**: Automatically rejects plucks that clip (`> -0.5 dBFS`), exhibit severe fret buzz (excessive broadband aperiodicity), contain accidental sympathetic string rings, or deviate by `> ±35 cents` from target tuning (live strobe tuner guides quick retuning inline).
4. **Step 3 — 12th-Fret (or 5th-Fret) Verification Pass (Optional Pro Calibration, ~20 s)**:
   - User plays 1–2 plucks at Fret 12 (or Fret 5 if preferred) on each string.
   - Empirically solves the exact per-string scaling exponent $\gamma_s$ (accounting for neck relief/action tension rise), quantifies the open-vs-fretted high-partial damping ratio $\Delta \tau_{\text{fret},s}$, and triangulates effective pickup distance $\hat{x}_p / L_0$ by fitting observed notch shifts across two known lengths $L_0$ and $L(k_{\text{cal}})$.

---

### 3.3 Per-String Acoustic Feature Extraction Math

For each accepted calibration pluck on string $s$, the analysis window covers $t \in [0, 800\text{ ms}]$ post-onset:

1. **Sub-Cent Fundamental Estimation ($f_{0,s}$)**:
   - Coarse estimate via cumulative mean normalized difference (pYIN) over $t \in [30\text{ ms}, 180\text{ ms}]$ (skipping the initial 30 ms pitch-sharp pluck transient).
   - Refined jointly with partial tracking via phase-reassigned STFT (`N = 8192` Blackman-Harris window, zero-padded to `16384` @ 48 kHz → `2.93 Hz` bin spacing, parabolic + phase-derivative refinement to `< 0.05 Hz` accuracy).
2. **Robust Fletcher $B_s$ Solver**:
   - Squaring and dividing $f_n = n f_0 \sqrt{1 + B n^2}$ by $n^2$ yields an exact linear relationship in $n^2$:
     $$y_n = \left(\frac{f_n}{n}\right)^2 = \underbrace{f_0^2}_{\beta_0} + \underbrace{(f_0^2 B_s)}_{\beta_1} n^2$$
   - Across tracked partials $n \in \{1, \dots, N_{\max}\}$ (up to $N_{\max} = 16$ or $f_n \le 12\text{ kHz}$), solve **Iteratively Reweighted Least Squares (IRLS)** with Huber loss $\rho_\delta$ and SNR weights $w_n = \max(0, \text{SNR}_n - 12\text{ dB})^2$:
     $$(\hat{\beta}_0, \hat{\beta}_1) = \arg\min_{\beta_0, \beta_1} \sum_{n=1}^{N_{\max}} w_n \, \rho_\delta\!\left(y_n - \beta_0 - \beta_1 n^2\right)$$
   - Partials falling inside a magnetic pickup notch (low local SNR) are automatically down-weighted to near zero.
   - Final estimates: $\hat{f}_{0,s} = \sqrt{\hat{\beta}_0}$, $\hat{B}_{s,0} = \max(10^{-6}, \hat{\beta}_1 / \hat{\beta}_0)$, with uncertainty variance $\sigma^2_{\log B, s}$ derived from the IRLS covariance matrix and inter-pluck dispersion across the 3 takes.
3. **Harmonic Spectral Profile & Pickup Transfer Estimation**:
   - Measure median partial amplitudes $A_s(n)$ (dB relative to $A_s(1)$) over $t \in [40\text{ ms}, 200\text{ ms}]$.
   - Fit spectral tilt $m_s$ (dB/octave) and spectral centroid $C_s$ (Hz).
   - Estimate normalized pickup position $\hat{x}_p / L_0$ by maximizing correlation between observed negative residuals $A_s(n) - (A_0 + m_s \log_2 n)$ and $\log|\sin(n \pi r)|$ over $r \in [0.04, 0.30]$.
4. **Attack Transient & Decay Envelope**:
   - Attack rise time $\tau_{\text{atk}, s}$ (10%→90% RMS envelope) and high-frequency attack ratio $R_{\text{HF}, s} = E_{2\text{–}10\text{ kHz}} / E_{0.08\text{–}2\text{ kHz}}$ over $t \in [0, 15\text{ ms}]$.
   - Per-partial exponential decay rate $\alpha_s(n)$ (dB/s) via robust linear fit of $\log |X(t, f_n)|$ over $t \in [60\text{ ms}, 600\text{ ms}]$.

---

### 3.4 Guitar Profile Persistence (`*.choralim-profile.json`)

Calibration models are stored per instrument, string set, tuning, and pickup position in a versioned, human-inspectable JSON file:

```json
{
  "schema_version": "1.0.0",
  "profile_id": "fender-strat-sss-eb-pos4-20260512",
  "created_utc": "2026-05-12T18:30:00Z",
  "instrument": {
    "name": "Fender Stratocaster Custom Shop",
    "type": "electric_di",
    "string_count": 6,
    "scale_length_mm": 647.7,
    "pickup_position_label": "Position 4 (Neck + Middle)",
    "estimated_pickup_ratio_xp_L0": 0.214,
    "reference_a4_hz": 440.0
  },
  "input_environment": {
    "sample_rate_hz": 48000,
    "noise_floor_dbfs": -84.2,
    "mains_hum_hz": 60.0,
    "mains_hum_dbfs": -76.5,
    "input_trim_db": 0.0
  },
  "strings": [
    {
      "string_index": 6,
      "label": "E2",
      "midi_note": 40,
      "f0_hz": 82.41,
      "construction_inferred": "wound",
      "fletcher_B0": 7.85e-5,
      "log_B0_std": 0.09,
      "fret_scaling_gamma": 2.04,
      "spectral_tilt_db_per_oct": -5.8,
      "spectral_centroid_hz": 742.0,
      "attack_hf_ratio_db": -6.2,
      "attack_rise_ms": 4.1,
      "partial_amplitudes_rel_db": [0.0, 2.4, 1.1, -1.8, -6.4, -4.1, -9.2, -13.5, -16.1, -21.0],
      "partial_decay_db_per_s": [3.1, 3.8, 4.9, 6.2, 8.1, 10.4, 13.8, 18.2],
      "fretted_damping_delta_db_per_s": 2.4
    },
    {
      "string_index": 1,
      "label": "E4",
      "midi_note": 64,
      "f0_hz": 329.63,
      "construction_inferred": "plain",
      "fletcher_B0": 3.82e-5,
      "log_B0_std": 0.07,
      "fret_scaling_gamma": 1.98,
      "spectral_tilt_db_per_oct": -7.9,
      "spectral_centroid_hz": 1185.0,
      "attack_hf_ratio_db": -11.4,
      "attack_rise_ms": 2.9,
      "partial_amplitudes_rel_db": [0.0, -3.1, -7.2, -14.8, -11.5, -16.9, -22.4, -27.1],
      "partial_decay_db_per_s": [4.8, 6.1, 8.5, 11.9, 16.0, 21.3],
      "fretted_damping_delta_db_per_s": 3.7
    }
  ]
}
```

Profiles auto-associate with DAW plugin instances via saved `AudioProcessor::getStateInformation` chunks and support one-click switching when the player flips their guitar's 5-way pickup selector.

---

## 4. Hybrid DSP + On-Device AI Transcription Pipeline

Choralim runs a **Dual-Pass Architecture** sharing one unified feature and model stack:
- **Live Streaming Mode**: Causal/low-lookahead inference + fixed-lag Viterbi beam search (`~90 ms` end-to-end audio-to-screen latency) for real-time scrolling tablature while jamming.
- **Offline Refinement Pass**: Triggered automatically when the player hits Stop (or on imported audio). Runs full bidirectional context + global Viterbi decoding + phrase-level beat quantization in `< 0.15×` real-time (a 3-minute take refines in `< 20 seconds` locally with zero cloud upload).

The first M1.3 integration runs [offline transcription](../../core/libchoralim-core/include/choralim/core/transcription.hpp) on mono 48 kHz audio. It accepts a calibrated profile or a tuning preset. With no model selected it uses DSP to propose notes. The CLI keeps file access, resampling, analysis and decoding outside the audio callback. The live display and latency figures in this section are design targets.

### 4.1 Stage 1: Real-Time Polyphonic Front-End (DSP)

Because neural pitch estimation and Fletcher inharmonicity measurement have conflicting time-frequency trade-offs, Stage 1 runs **two synchronized spectral branches** at `48 kHz` (`hop = 256 samples = 5.33 ms`):

1. **Branch A — Variable-Q Transform (VQT) + Causal HPSS (for Neural Transcription)**:
   - Frequency range: $f_{\min} = 41.2\text{ Hz}$ (E1, covering 7-string Drop G / 8-string F#1 down to low bass range) to $f_{\max} = 8372\text{ Hz}$ (C9).
   - Resolution: **36 bins/octave** (`3 bins/semitone`, `33.3 cents/bin`) for sub-semitone pitch-bend and vibrato resolution; $\gamma_{\text{VQT}} = 12\text{ Hz}$ to keep low-string onset windows sharp (`< 35 ms` effective time spread at 82 Hz instead of CQT's sluggish 120 ms).
   - **Harmonic-Percussive Source Separation (HPSS)**: Sliding-window median filtering (causal 9-frame temporal median in Live mode; symmetric 17-frame in Offline mode) splits magnitude spectra into a crisp **Percussive Stream** $P(t,f)$ (pick strikes, palm thumps, dead notes) and **Harmonic Stream** $H(t,f)$ (pitched partials).
2. **Branch B — High-Resolution Reassigned STFT (for Fletcher $B$ & Pickup Notch Physics)**:
   - `4096`-point Hann/Blackman-Harris FFT (`85.3 ms` window, `2×` zero-padded to `8192`) updated every `256` samples (`5.33 ms`).
   - Provides narrow, constant-Hz resolution (`5.86 Hz` bin spacing, phase-reassigned to `< 0.1 Hz`) required to measure $f_n = n f_0 \sqrt{1 + B n^2}$ shifts on high partials ($n = 4 \dots 14$) without the high-frequency bin blurring inherent to CQT/VQT.
   - Multi-pitch partial separation uses **Harmonic Comb De-Collision**: when two simultaneous chord notes share a colliding partial (e.g., an octave or fifth where $2 f_{0,A} \approx f_{0,B}$), colliding partials are flagged and excluded from the IRLS $B$-estimator weight vector $w_n$ so chord polyphony never corrupts single-note $B$ estimates.

### 4.2 Stage 2: On-Device Neural Transcription Model

#### Model Architecture (`ChoralimNet-v1`)
A compact, hardware-friendly **FiLM-Conditioned Harmonic-Stacking Conv-Conformer** designed specifically for guitar DI and acoustic recordings (`~4.6M parameters`, `~9.2 MB` in FP16):

- **Input Tensor**: Stacked `[3, F=288, T]` VQT log-magnitude features (`Raw VQT`, `Harmonic HPSS`, `Percussive HPSS`) + 6-harmonic stacking channels (`h = 1, 2, 3, 4, 5, 6`) following Bittner et al. so harmonic overtones align vertically along the pitch axis.
- **Calibration Conditioning (FiLM Layers)**: The active `GuitarProfile` is encoded into a fixed vector $\mathbf{c} \in \mathbb{R}^{64}$ containing normalized per-string $[f_{0,s}, \log B_{s,0}, m_s, \hat{x}_p/L_0, \text{string\_count}]$. A small MLP projects $\mathbf{c}$ to per-channel affine scale/shift parameters $(\boldsymbol{\gamma}, \boldsymbol{\beta})$ injected into every residual convolutional block (`Feature-wise Linear Modulation`), allowing **one single shipped model** to adapt dynamically to 6-string, 7-string, Drop C, DADGAD, or custom micro-tunings without retraining.
- **Backbone**:
  - 4-stage Depthwise-Separable 2D Residual Conv front-end (preserves pitch axis, aggregates local harmonic/transient structure).
  - 4-layer **Chunked Streaming Conformer** along the time axis (causal attention with `4-frame = 21.3 ms` right-context lookahead in Live mode; full bidirectional attention in Offline mode).
- **Multi-Task Output Heads** (per `5.33 ms` frame):
  1. **Fine Pitch Contour Head**: `216` bins (`MIDI 28..99` at `1/3`-semitone resolution) for framewise multi-pitch activation + continuous bend/vibrato tracking.
  2. **Per-String Onset / Frame / Offset Head**: `[S_max=7, 25]` logits (open + frets 1–24 per string) providing the neural string-fret prior $P_{\text{NN}}(s, k \mid X_t, \mathbf{c})$.
  3. **Velocity & Articulation Head**: Continuous pick velocity `[0..1]` + multi-label logits for `{pick_attack, legato_hp, slide, palm_mute, harmonic, dead_note}`.

#### On-Device Inference Runtime
- **Training**: PyTorch 2.x (FP32/BF16 AMP) → exported via `torch.onnx.export` (Opset 17, static chunk shapes for ANE/GPU kernel caching) → FP16 weights + optional INT8 calibration.
- **Deployment** requires **ONNX Runtime C++ 1.24+** for execution provider reporting. The [model interface](../../core/libchoralim-core/include/choralim/core/transcription_model.hpp) defines the tensor layout and normalization for M1.3.
  - **macOS**: `CoreMLExecutionProvider` (dispatches Conv/Conformer ops to Apple Silicon Neural Engine / Metal GPU).
  - **Windows**: `DmlExecutionProvider` (DirectML over DX12 across NVIDIA, AMD, Intel GPUs) with automatic runtime benchmark on first launch; falls back to `CPUExecutionProvider` (`MLAS` AVX2/AVX-512) if GPU driver lacks FP16 DirectML efficiency.
- **Zero Cloud, 100% Private**: No audio ever leaves the user's machine; works offline on stage, in rehearsal rooms, or in NDA studio sessions.

#### Training Corpus & Physics-Informed Augmentation Strategy
To generalize across electric DI, arbitrary 6/7-string tunings, and varied playing styles without overfitting to standard-tuned acoustic data:

| Data Source | Role & Contribution | Labeling Fidelity |
| :--- | :--- | :--- |
| **IDMT-SMT-Guitar** | Clean electric DI + amp recordings, explicit playing techniques (bends, slides, vibrato, palm mutes, harmonics) | Exact string/fret + technique annotations |
| **EGDB (Electric Guitar DB)** | Clean electric DI + multiple rendered amp tones across real musical phrases | Per-string MIDI & tab alignment |
| **GuitarSet** | 360 polyphonic acoustic hexaphonic tracks (chords + solos) | Exact per-string hexaphonic audio + JAMS annotations |
| **Choralim Hexaphonic DI Corpus** *(Target internal/open dataset)* | 6-string & 7-string electric guitars captured simultaneously via magnetic DI + Roland GK-3 / piezo hexaphonic pickup across Standard, Drop D/C/A, Open tunings | Ground-truth per-string isolated stems + measured `GuitarProfile` |
| **Physics-Informed Synthetic Generator** *(40% of training batches)* | Extended Karplus-Strong & digital waveguide synthesis with **all-pass dispersion filters matched to exact Fletcher $B(s,k)$**, randomized scale lengths, arbitrary 6/7-string tunings, simulated magnetic pickup comb filters $H_{\text{PU}}(n;k)$, varied string wear/damping, and realistic pick/fret-noise convolution | Perfect `(string, fret, B, velocity, technique)` labels across arbitrary tunings |

---

### 4.3 Stage 3: Acoustic + Biomechanical String/Fret Disambiguator (Viterbi / HMM)

Once Stage 1 + Stage 2 emit polyphonic note events (onset $t_i$, offset, pitch $p_i$, velocity, high-res partial measurements $\hat{B}_i$ and spectral template $\mathbf{v}_i$), **Stage 3 solves the globally optimal fretboard fingering** via a Hidden Markov Model decoded with Viterbi search.

#### State Space Formulation
At each rhythmic event frame $i$ containing $M_i \in \{1, \dots, S\}$ simultaneous notes with pitches $\{p_{i,1}, \dots, p_{i,M_i}\}$, a candidate state is a valid assignment of notes to strings and frets:

$$Q_i = \{(s_1, k_1), \dots, (s_{M_i}, k_{M_i})\}$$

subject to **hard physical constraints**:
1. **Pitch match**: $p_{\text{open}}(s_m) + k_m = p_{i,m}$ and $0 \le k_m \le K_{\max}$ (e.g., 22 or 24 frets).
2. **One note per string**: $s_a \ne s_b$ for all $a \ne b$.
3. **Human hand feasibility pruning**: Excluding open strings ($k = 0$), the active fretted physical span in millimeters $d_{\text{mm}}(k_{\min}, k_{\max}) \le d_{\text{max}}$ (default `135 mm`, approximately 5 frets at fret 1 or 7 frets at fret 12), and at most 4 distinct non-barre fretted positions.

#### Joint Acoustic + Neural Emission Log-Likelihood
The emission score $\mathcal{E}(Q_i)$ sums across all notes $m \in Q_i$:

$$\mathcal{E}(Q_i) = \sum_{(s,k) \in Q_i} \Big[ w_{\text{NN}} \log P_{\text{NN}}(s, k \mid X_i, \mathbf{c}) + w_B \log P_B(\hat{B}_{i,m} \mid s, k) + w_{\text{timb}} \log P_{\text{timb}}(\mathbf{v}_{i,m} \mid s, k) \Big]$$

1. **Fletcher Inharmonicity Likelihood (Log-Space Gaussian)**:
   Because $B$ spans two orders of magnitude and estimation error is multiplicative, likelihood is evaluated in log-space with SNR-adaptive variance:
   $$\log P_B(\hat{B} \mid s, k) = -\frac{\left(\ln \hat{B} - \ln B_{\text{pred}}(s, k)\right)^2}{2 \left(\sigma^2_{\log B, s} + \sigma^2_{\text{meas}}(\text{SNR}, N_{\text{clean}})\right)}$$
   where $B_{\text{pred}}(s, k) = B_{s,0} \cdot 2^{\gamma_s k / 12}$. When a note is very short (`< 50 ms` staccato) or has `< 3` uncollided partials, $\sigma^2_{\text{meas}} \to \infty$ automatically, gracefully deferring to neural, timbre, and biomechanical terms without introducing noise.
2. **Pickup Notch & Timbre Likelihood**:
   $$\log P_{\text{timb}}(\mathbf{v} \mid s, k) = -\frac{1}{2} \left(\mathbf{v} - \boldsymbol{\mu}_{\text{pred}}(s, k)\right)^\top \boldsymbol{\Sigma}_s^{-1} \left(\mathbf{v} - \boldsymbol{\mu}_{\text{pred}}(s, k)\right)$$
   where $\boldsymbol{\mu}_{\text{pred}}(s, k)$ combines the calibrated per-string spectral tilt, open-vs-fretted damping delta $\Delta \tau_{\text{fret},s} \cdot \mathbb{I}(k > 0)$, and predicted pickup notch attenuation $\log |\sin(n \pi \hat{x}_p / L(k))|$.

#### Biomechanical Transition Cost Matrix $A(Q_{i-1} \to Q_i)$
Transition log-probability penalizes physically awkward left-hand trajectories using **millimeter fretboard geometry** rather than naive fret-count differences (because frets 1–5 span `162 mm` whereas frets 12–16 span `72 mm`):

$$x_{\text{mm}}(k) = L_0 \left(1 - 2^{-k/12}\right)$$

$$\log A(Q_{i-1} \to Q_i) = -\Big[ \lambda_{\text{shift}} \frac{|\bar{x}_i - \bar{x}_{i-1}|}{\max(\Delta t_i, 0.08\text{ s})^{0.6}} + \lambda_{\text{span}} \cdot \text{SpanCost}(Q_i) + \lambda_{\text{cross}} \cdot \text{StringJump}(Q_{i-1}, Q_i) - \lambda_{\text{legato}} \cdot \mathbb{I}_{\text{same-str, legato}} \Big]$$

- **Time-Scaled Hand Shift**: Moving 100 mm down the neck is cheap over a `500 ms` rest but heavily penalized inside a `90 ms` 16th-note run.
- **Open-String Relief**: Open strings ($k = 0$) carry zero left-hand position anchor, allowing natural repositioning of the fretting hand during open-string pedal-tone riffs.
- **Legato / Slide Continuity Bonus**: If Stage 2 flags a hammer-on, pull-off, or slide (`no pick transient`), transitions staying on the *exact same string* receive a strong positive log-bonus $\lambda_{\text{legato}}$.
- **Player Style Priors** *(User-configurable presets)*: `Balanced`, `Open/Acoustic` (favors frets 0–4), `Box/Lead` (favors minimal hand shift in mid-neck positions).

#### Decoding & Per-Note Confidence Scoring
- **Live Mode**: Fixed-lag Viterbi beam search (`beam_width = 16`, lookahead `250 ms` / `2` events). Notes render immediately in tentative state and lock once committed past the lookahead window.
- **Offline Pass**: Exact Forward-Backward + Viterbi decoding over phrase segments bounded by rests `> 400 ms`.
- **Confidence Metric Surfacing**: For every transcribed note $m$, Choralim computes the exact **marginal posterior probability** $P(s^*, k^* \mid \mathbf{X}_{1:T})$ via the Forward-Backward algorithm (or calibrated top-1 vs top-2 path margin $\Delta \mathcal{L} = \mathcal{L}^{(1)} - \mathcal{L}^{(2)}$):
  - **High (`>= 0.85`)**: Crisp standard ink.
  - **Medium (`0.60 – 0.84`)**: Subtle amber underline; hovering/clicking displays **Top-2 / Top-3 physical alternatives** (e.g., `Str 2 Fret 5 (71%)` vs `Str 3 Fret 9 (26%)`) with one-click swap and automatic local re-decoding of neighboring notes.
  - **Low (`< 0.60`)**: Highlighted for quick guitarist verification.

---

### 4.4 Stage 4: Expressive Technique Detection, Quantization & Export

#### Expressive Technique Classifiers
Each decoded note carries a synchronized `5.33 ms`-frame pitch contour $p(t)$, RMS envelope $E(t)$, and spectral descriptors analyzed by hybrid DSP rules + Stage 2 articulation heads:

| Technique | Primary Acoustic & Kinematic Signature | Tab Representation |
| :--- | :--- | :--- |
| **String Bend** (`1/4`, `1/2`, `Full`, `1.5`) | Smooth, continuous post-onset pitch rise $\Delta p(t) \ge +35\text{ cents}$ with **no re-attack transient** and no discrete fret-wire micro-steps; piecewise-linear curve fit segments `{pre-bend, bend-up, hold, release}` quantized to `50-cent` targets | GP bend curve points (`time_12ths`, `value_quarter_tones`) |
| **Legato / Shift Slide** | Monotonic pitch glide $\ge 1\text{ semitone}$ on the same string exhibiting **staircase fret-wire micro-transients** (`100-cent` plateaus + brief metallic click in 3–8 kHz) | `/` (slide up), `\` (slide down), legato vs shift flag |
| **Hammer-On / Pull-Off** | Discrete integer-semitone pitch step on the **same string** where onset percussive flux $P(t_i) < \theta_{\text{pick}}$ while low-partial harmonic phase remains continuous | `H` (ascending), `P` (descending) slur arc |
| **Palm Mute (`P.M.`)** | High-partial decay rate $\alpha(n \ge 4) > 2.5 \times \alpha_{\text{cal}, s}(n)$, damped duration, and elevated `100–250 Hz` bridge-thump energy ratio | `P.M.----` bracket |
| **Vibrato** | Quasi-periodic sinusoidal FM on pitch contour $p(t)$ with $f_{\text{vib}} \in [3.5, 8.5]\text{ Hz}$, depth $\ge 20\text{ cents}$, sustained for $\ge 1.5$ cycles | `~~~` (normal / wide vibrato) |
| **Natural & Pinch Harmonics** | Fundamental $f_0$ attenuated `> 20 dB` relative to integer node partial $k f_0$ ($k \in \{2,3,4,5\}$); natural harmonics show slow chime decay at frets `{12, 7, 5, 4}`, pinch harmonics show sharp pick-squeal attack + vibrato | `N.H.` / `P.H.` `<12>` |
| **Dead / Ghost Note** | Broadband percussive impulse with high Wiener spectral flatness (`> 0.35`) and no stable harmonic comb for `> 15 ms` | `X` on estimated muted string |

#### Rhythm & Tempo Grid Quantization
1. **DAW Plugin Mode (Mode B)**: Zero-drift lock to host `AudioPlayHead` PPQ timeline (supports tempo ramps & mid-song time signature changes natively).
2. **Standalone Metronome Mode**: Locks directly to internal sample-accurate click engine.
3. **Free-Time / Audio Import Mode**: On-device TCN + Dynamic Bayesian Network (DBN) beat/downbeat tracker estimates tempo map & barlines.
4. **Dynamic Programming Rhythmic Quantizer**: Minimizes joint note-onset snapping error + notational complexity penalty across candidate subdivisions (`1/4`, `1/8`, `1/16`, `1/32`, triplets, dotted values, optional swing ratio) so human micro-timing feels musical rather than generating unreadable 64th-note rests.

#### Canonical Tab AST & Exporters
All internal editing, playback, and export operates on a single deterministic **Choralim Tab AST** (`Score → Track(Tuning, GuitarProfileRef) → Measure(Tempo, TimeSig, Key) → Voice → Beat → Note(string, fret, velocity, duration, confidence, alternatives[], techniques[])`):
- **Guitar Pro `.gp` (GP7/GP8)**: ZIP container wrapping canonical **GPIF XML** (`score.gpif`) with full bend curves, slides, palm mutes, vibrato, and tuning definitions.
- **Guitar Pro `.gp5`**: Legacy binary writer for full backward compatibility with TuxGuitar & older GP users.
- **MusicXML 4.0 (`.musicxml` / `.mxl`)**: Dual-staff output (standard notation + `<technical><string><fret>` tablature staff) compatible with MuseScore, Dorico, Sibelius, and Finale.
- **MIDI (`.mid`, SMF Type 1)**: Both single-channel standard MIDI and **Per-String Channel Mode (Channels 1–6/7)** preserving independent polyphonic string pitch bends and MPE compatibility.
- **ASCII Tab (`.txt`)**: Measure-aligned, auto-wrapping monospace tab exporter with technique annotations (`h`, `p`, `b`, `r`, `/`, `\`, `~`, `x`).

---

## 5. Dual-Path Signal Chain & Third-Party Plugin Integration

### 5.1 Solving the Guitarist's Hardware Dilemma (No Quad Cortex Required)

High-gain distortion, fuzz, compression, chorus, and reverb destroy the physical acoustics required for accurate transcription: nonlinear clipping floods the spectrum with intermodulation distortion (IMD), masks Fletcher $B$ partial spacing, smears polyphonic chord partials, and obliterates pick transients. Requiring guitarists to buy a hardware DI splitter box or a $1,700 Quad Cortex to hear their amp tone while transcribing clean DI is a non-starter.

**Choralim eliminates external splitters completely in software** via two zero-compromise operating modes:

#### Mode A: Standalone Studio + Built-In Third-Party VST3/AU/CLAP Host
Any standard USB/Thunderbolt audio interface with a Hi-Z Instrument input (Focusrite Scarlett, Audient iD, UA Volt/Apollo, SSL 2, MOTU M2) plugs straight into Choralim:

1. **Input Stage**: Audio Interface Hi-Z ADC → Software Input Trim → Optional Subsonic DC High-Pass Filter (`20 Hz`, 2nd-order Butterworth, zero audible coloration).
2. **Zero-Copy Lossless Signal Split**: Inside the RT Audio Callback, the clean mono `float32` DI buffer branches into two completely isolated internal buses:
   - **Tap A — Dry DI Analysis & Recording Bus**: Receives the **pristine, un-distorted, un-compressed guitar signal** straight into Calibration and the Hybrid DSP/ML Transcription Engine. Whether the guitarist monitors a crushing *Neural DSP Archetype: Gojira X* high-gain metal tone or a drenched *Archetype: John Mayer X* spring-reverb tone, Tap A sees pure string physics—preserving **90–100% transcription accuracy**.
   - **Tap B — Zero-Latency Monitor & Tone Bus**: Feeds an identical copy of the dry DI through an ordered rack of user-loaded third-party plugins (e.g., `Noise Gate → Neural DSP Archetype: John Mayer X / Gojira X / Helix Native / AmpliTube 5 / NAM → Stereo Delay/Reverb`) and outputs stereo audio to the guitarist's headphones/studio monitors.
3. **Dual-Track Synchronized Recording & PDC Alignment**:
   - Choralim can simultaneously record **Track 1 (Dry DI Mono 24-bit/32f WAV)** and **Track 2 (Wet Stereo Processed WAV)** alongside the live Tab AST—enabling instant non-destructive re-amping or offline re-transcription later.
   - **Plugin Delay Compensation (PDC) Alignment**: If a hosted plugin chain reports processing latency $D_{\text{wet}}$ samples (e.g., `64` samples for oversampling + IR convolution), Choralim compensates Tap A's timestamp anchor relative to the metronome/backing track by exact hardware + plugin latency so transcribed notes align dead-on the rhythmic grid regardless of monitor FX latency.

#### Mode B: Choralim as a Native DAW Plugin (`VST3` / `AU` / `CLAP` / `AAX`)
For guitarists already working inside Logic Pro, Ableton Live, Reaper, Cubase, Pro Tools, or FL Studio:
- Insert **Choralim Capture** in **Insert Slot 1** (pre-amp) on the guitar track, directly *before* Neural DSP / amp sim in Slot 2.
- **Bit-Identical Zero-Latency Passthrough**: Choralim adds **`0 samples` of audio latency** on the DAW track—it simply copies incoming dry DI buffers into its lock-free analysis SPSC ring and passes the audio untouched to Slot 2.
- Automatically syncs to the DAW's transport, tempo map, bar/beat PPQ, and loop markers.
- Drag-and-drop captured `.gp`, `MusicXML`, or `MIDI` regions straight out of the Choralim plugin window onto the DAW timeline or open directly in Choralim Standalone.

### 5.2 Out-of-Process Plugin Scanning & Crash Isolation

Third-party guitar plugins routinely invoke heavy GPU UI frameworks, DRM checks (iLok), or legacy code paths that can crash or hang. Choralim protects the user's audio session with two isolation boundaries:

1. **Out-of-Process Plugin Scanner (`choralim-scanner`)**:
   - Every plugin scan runs in a short-lived worker subprocess with a 15-second watchdog timeout per binary.
   - Crashed or hung plugins are recorded in a SQLite/JSON quarantine table (`plugin-cache.json`) with exact path + mtime hash so startup never freezes.
2. **Crash-Isolated Plugin Sandbox (`choralim-plugin-host`, Optional/Default-On for 3rd-Party FX)**:
   - Hosted third-party plugins execute inside a dedicated companion host process communicating with Choralim's RT Audio Thread over **OS Shared Memory** (`shm_open` + `semaphore_t`/Mach port on macOS; `CreateFileMapping` + Win32 Kernel Event on Windows) with bounded `1-block` wait budget.
   - If a third-party plugin segfaults or deadlocks, **only Tap B (Monitor Bus) resets cleanly** with an instant dry/muted safety fallback and toast notification—**Tap A (Dry DI recording and live transcription) never drops a single sample**.
   - Power users demanding absolute minimum 0-copy intra-process buffer overhead can toggle `In-Process Low-Latency Mode` per trusted plugin (e.g., verified Neural DSP builds).

### 5.3 Standard macOS & Windows Plugin Search Paths

| Format | macOS Search Paths | Windows Search Paths |
| :--- | :--- | :--- |
| **VST3** | `/Library/Audio/Plug-Ins/VST3`<br>`~/Library/Audio/Plug-Ins/VST3` | `C:\Program Files\Common Files\VST3`<br>`%LOCALAPPDATA%\Programs\Common\VST3` |
| **AudioUnit (AU)** | `/Library/Audio/Plug-Ins/Components`<br>`~/Library/Audio/Plug-Ins/Components` *(enumerated via `AudioComponentFindNext`)* | N/A |
| **CLAP** | `/Library/Audio/Plug-Ins/CLAP`<br>`~/Library/Audio/Plug-Ins/CLAP` | `C:\Program Files\Common Files\CLAP`<br>`%LOCALAPPDATA%\Programs\Common\CLAP` |
| **AAX** *(Choralim DAW target)* | `/Library/Application Support/Avid/Audio/Plug-Ins` | `C:\Program Files\Common Files\Avid\Audio\Plug-Ins` |

---

## 6. Phase 2: Acoustic Guitar & Microphone Input Architecture

Capturing an acoustic guitar through an air microphone introduces four physical phenomena absent in magnetic electric DI: (1) ambient room noise, (2) room reverberation/early reflections, (3) strong fixed-frequency wooden body resonances, and (4) different string mechanics for nylon classical strings. Phase 2 extends the core pipeline cleanly without breaking Phase 1's architecture:

### 6.1 Calibration Extensions & Mic Readiness Meter
- **Room Tone & Noise Profile (5 s)**: Captures stationary background noise spectrum $N(f)$ (HVAC, PC fans, room hum) to parameterize a low-latency **MMSE-STSA (Ephraim-Malah) spectral suppressor** applied *strictly to the analysis bus* (never degrading recorded audio).
- **Early-to-Late Reverberation Estimate**: From the decay tails of calibration plucks (plus an optional single hand-clap prompt), Choralim estimates effective room $RT_{60}$ and direct-to-reverberant ratio (DRR).
- **Live Mic Readiness & SNR Meter**: Displayed pre-calibration and during tracking:
  - **Optimal (Green)**: Peak-to-noise `SNR >= 35 dB`, `RT60 < 0.40 s`, no clipping.
  - **Usable (Amber)**: `SNR 22–34 dB` or `RT60 0.40–0.75 s`. Prompts concrete mic placement tips (*"Aim condenser toward 12th fret at 15–25 cm, slightly off-axis from soundhole to reduce low-end boom"*).
  - **Degraded (Red)**: `SNR < 22 dB` or severe room echo. Automatically lowers acoustic-likelihood weight $w_B$ and widens confidence warning thresholds.

### 6.2 Acoustic Body-Resonance Subtraction
An acoustic guitar's Helmholtz air cavity resonance ($A_0 \approx 95\text{–}115\text{ Hz}$) and main top-plate mode ($T_1 \approx 180\text{–}220\text{ Hz}$) act as a fixed linear filter $H_{\text{body}}(f)$ coloring every string. Because $H_{\text{body}}(f)$ stays stationary in frequency while string partials move across the 6 calibrated open strings:
1. During calibration, Choralim aggregates all partial amplitudes across the 6 open strings against their expected smooth string-decay envelope.
2. Fits a smooth 12th-order all-pole **LPC / Cepstral Body Envelope** $\hat{H}_{\text{body}}(f)$ over `70 Hz – 1200 Hz`.
3. Applies a bounded minimum-phase inverse whitening filter $\hat{H}_{\text{body}}^{-1}(f)$ (capped to `±10 dB` to avoid noise amplification) on the analysis bus. This prevents body modes from masking fundamentals or skewing harmonic spectral tilt across strings.

### 6.3 Nylon vs. Steel-String Acoustic Priors
| String Type | Physical Differences vs. Electric Steel | Pipeline Adaptation |
| :--- | :--- | :--- |
| **Steel-String Acoustic** | Higher tension, thicker bronze-wound strings (`0.012"–0.053"`), strong $B$ contrast, bright high partials (`N_max = 12–15`), piezo/mic body coupling | Full Fletcher $B$ regression (`n = 1..14`) + body whitening filter + room dereverberation weighting |
| **Nylon Classical** | Plain trebles have low Young's modulus ($E \approx 3\text{ GPa}$ vs $200\text{ GPa}$ steel) despite large diameter ($0.7\text{–}1.0\text{ mm}$); strong viscoelastic high-frequency damping limits clean partials to `N_max = 6–8`; silver-wound basses show sharper $B$ contrast | Restrict $B$ IRLS regression to `n = 1..8`; automatically increase $\sigma_{\log B}^2$ on treble strings; increase Viterbi reliance on neural timbre + classical left-hand ergonomic priors |

### 6.4 Transparent Accuracy Expectation Guidance

| Input Source & Condition | Pitch & Polyphonic Note F1 (Target) | Exact `(String, Fret)` Disambiguation Accuracy (Target) | User Guidance |
| :--- | :--- | :--- | :--- |
| **Electric Guitar Clean DI (Tap A, Calibrated)** | `96% – 99%` | `90% – 97%` | Flagship Studio Mode; full Fletcher $B$ + pickup notch + HMM precision |
| **Acoustic-Electric Piezo/Under-Saddle DI (Calibrated)** | `93% – 97%` | `85% – 93%` | Strong SNR & zero room bleed; minor piezo transient harshness handled by profile |
| **Acoustic Close-Mic (Condenser @ 12th fret, Treated Room)** | `90% – 95%` | `80% – 89%` | Body whitening + spectral noise floor active; low-confidence notes highlighted |
| **Laptop / Built-In Mic (Untreated Room)** | `78% – 88%` | `68% – 78%` | Sketchpad Mode; UI transparently advises interface/close-mic for studio-grade tab |

---

## 7. System Architecture Diagrams

### 7.1 End-to-End Dual-Path Audio & Hybrid Transcription Architecture

```mermaid
flowchart LR
    subgraph HW["Hardware Input"]
        GTR["Guitar (Electric / Acoustic)"] --> ADC["Audio Interface Hi-Z ADC (48 kHz / 64-128 smp)"]
    end

    subgraph RT["Real-Time Audio Thread (Zero Alloc / Zero Lock)"]
        ADC --> TRIM["Input Trim + 20 Hz DC HPF"]
        TRIM --> SPLIT["Zero-Copy Lossless Signal Split"]

        SPLIT -->|"Tap B (Monitor & Tone Bus)"| HOST["3rd-Party Plugin Chain (Neural DSP / Helix / AmpliTube via Out-of-Process Sandbox)"]
        HOST --> DAC["Stereo Monitors / Headphones (< 6 ms RT)"]
        HOST -.->|"Optional Wet WAV"| DISK["Disk I/O Thread (Dual-Track WAV Writer)"]

        SPLIT -->|"Tap A (Pristine Dry DI)"| RING["Lock-Free SPSC Ring Buffer (65,536 smp + PlayHead Meta)"]
        SPLIT -.->|"Optional Dry DI WAV"| DISK
    end

    subgraph WORKER["DSP + On-Device ML Worker Thread"]
        RING -->|"Branch A"| VQT["VQT (36 bins/oct) + Causal HPSS"]
        RING -->|"Branch B"| STFT["High-Res Reassigned STFT (4096-pt, <0.1 Hz)"]

        CAL["Per-String Calibration Engine (*.choralim-profile.json)"] -->|"FiLM Conditioning Vector c"| NN["ONNX Runtime: ChoralimNet-v1 (CoreML EP / DirectML EP / AVX2)"]
        VQT --> NN

        STFT --> FLETCHER["Fletcher B(s,k) IRLS Solver + Pickup Notch Extractor"]
        CAL -->|"B0, gamma, xp/L0, Timbre"| VITERBI["Stage 3: Acoustic + Biomechanical Viterbi HMM Decoder"]
        NN -->|"Pitch, Onsets, String Priors, Articulations"| VITERBI
        FLETCHER -->|"Measured B_hat, Timbre v"| VITERBI

        VITERBI --> TECH["Stage 4: Bend/Slide/H-P/PM Classifier + Tempo Quantizer"]
        TECH --> AST["Canonical Choralim Tab AST"]
    end

    subgraph UI["UI Thread (JUCE 8 WebBrowserComponent / React + Canvas/WebGL2)"]
        AST -->|"Binary IPC (60 Hz)"| TABUI["Scrolling Tablature, Fretboard Visualizer & Confidence Candidate Picker"]
        AST --> EXP["Exporters (.gp, .gp5, MusicXML, MIDI/MPE, ASCII)"]
    end
```

### 7.2 Mode B: Choralim as a Zero-Latency DAW Plugin

```mermaid
flowchart LR
    DAWIN["DAW Track Input (Dry DI)"] --> SLOT1["Insert Slot 1: Choralim Capture (VST3 / AU / CLAP / AAX)"]
    SLOT1 -->|"Bit-Identical 0-Sample Passthrough"| SLOT2["Insert Slot 2: Neural DSP / Amp Sim"]
    SLOT2 --> MIX["DAW Mixer & Master Out"]
    DAWCLK["DAW AudioPlayHead (BPM, PPQ, TimeSig)"] --> SLOT1
    SLOT1 -->|"Lock-Free SPSC Tap"| ENGINE["Choralim Background DSP + ONNX + Viterbi Engine"]
    ENGINE --> EXPORT["Drag & Drop MIDI / .gp / MusicXML to DAW"]
```

---

## 8. Latency & Performance Budgets

### 8.1 Audio Monitoring Round-Trip Budget (Tap B — Standalone Mode)

Target: **`< 6.0 ms` hardware round-trip** at `48 kHz` (`64-sample` pro buffer) so playing through Neural DSP feels indistinguishable from a hardware amp.

| Pipeline Stage | Pro Low-Latency (`48 kHz / 64 smp`) | Standard Safe (`48 kHz / 128 smp`) | Notes |
| :--- | :---: | :---: | :--- |
| Interface ADC + Anti-Aliasing Filter | `0.65 ms` | `0.65 ms` | Typical modern converter (ESS / AKM / Cirrus) |
| USB / Thunderbolt Driver Input Buffer | `1.33 ms` | `2.67 ms` | 1 hardware input buffer (`64` / `128` samples) |
| CoreAudio / ASIO Safety Offset | `0.50 ms` | `0.67 ms` | Driver-dependent (`~24–32` samples) |
| Choralim Split + Routing Overhead | **`0.02 ms`** | **`0.02 ms`** | Zero-copy float32 buffer copy + atomic push |
| Hosted Plugin DSP (e.g., Neural DSP @ 1×/2× OS) | `0.67 ms` | `0.67 ms` | Typical `0–32` sample internal plugin latency |
| USB / Thunderbolt Driver Output Buffer | `1.33 ms` | `2.67 ms` | 1 hardware output buffer |
| Interface DAC + Reconstruction Filter | `0.65 ms` | `0.65 ms` | Converter output stage |
| **Total Audio Monitoring Round-Trip** | **`5.15 ms`** | **`8.00 ms`** | **Meets `< 6 ms` target** (`5.15 ms ≈ 1.75 m` air distance from a guitar cab) |

*(In Mode B DAW Plugin mode, Choralim adds **`0.00 ms` / `0 samples`** to the DAW track's existing round-trip latency.)*

### 8.2 Live Streaming Transcription Display Latency Budget (Tap A)

Human visual reading of live scrolling tablature tolerates `80–150 ms` comfortably (well below the tactile audio monitoring threshold). Choralim separates **instantaneous pitch/note display** from **Viterbi string/fret commitment**:

| Stage | Latency Contribution | Engineering Mechanism |
| :--- | :---: | :--- |
| Input Buffer + SPSC Ring Transfer | `2.7 ms` | `128`-sample worst-case chunking into Worker |
| VQT / STFT Analysis Window Center | `21.3 ms` | `4` hops (`256 × 4 = 1024 smp`) effective onset localization |
| Causal HPSS + Neural Chunk Lookahead | `21.3 ms` | `4`-frame Conformer right-context lookahead |
| ONNX Runtime Inference (`ChoralimNet-v1`, 4-frame chunk) | `3.5 – 7.5 ms` | Apple Silicon ANE/CoreML (`~3.5 ms`); Windows DirectML (`~5.0 ms`); AVX2 CPU (`~7.5 ms`) |
| Fletcher $B$ IRLS Extraction + Incremental Viterbi Step | `1.5 ms` | Pure C++20 SIMD vector math (`< 50` active states/event) |
| UI WebView Frame Commit (`60 Hz` / `120 Hz` vsync) | `8.3 – 16.7 ms` | Next display refresh interval |
| **Total Audio-to-Tentative-Note Visual Latency** | **`58.6 – 71.0 ms`** | Instantaneous responsive live fretboard & scrolling tab |
| **Viterbi Fixed-Lag Commit Window** | `+180 – 250 ms` | Smoothly finalizes ambiguous string/fret choices once next 1–2 notes arrive |

### 8.3 Compute, Memory & Binary Resource Budgets

| Resource Metric | macOS (Apple Silicon M1–M4) | Windows (`x64` Modern 6-Core + DX12 GPU) | Hard Ceiling / Guardrail |
| :--- | :---: | :---: | :--- |
| **RT Audio Thread CPU Load** *(Choralim core only, excl. 3rd-party amp sim)* | `< 1.5%` of 1 audio core | `< 2.5%` of 1 audio core | Must remain `< 5%` at `64` samples |
| **ML + DSP Worker Thread Load** *(Continuous Live Transcription)* | `< 8%` CPU + `< 12%` ANE | `< 12%` CPU + `< 10%` iGPU/dGPU (DirectML) | Never starve audio P-cores; throttled gracefully on battery |
| **Offline Full-Take Refinement Speed** | `> 12×` real-time (`15 s` for 3-min song) | `> 8×` real-time (`22 s` for 3-min song) | Must beat `5×` real-time on CPU-only fallback |
| **Resident RAM Footprint** *(Standalone + UI + Model, excl. 3rd-party plugins)* | `220 – 320 MB` | `260 – 380 MB` | Hard budget `< 512 MB` idle/tracking |
| **Shipped ONNX Model Footprint** | `~9.2 MB` (FP16) | `~9.2 MB` (FP16) | Hard budget `< 25 MB` |
| **Installer Size** *(Universal / x64)* | `~45 – 60 MB` | `~40 – 55 MB` | Zero bundled Chromium; OS WebView reused |
