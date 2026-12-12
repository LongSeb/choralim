# Choralim — Design System & UX Specification

> **Document Status:** v1.0 · Flagship Specification  
> **Product:** **Choralim** — Commercial-Grade Open-Source Guitar Transcription & Tablature Studio (macOS & Windows)  
> **Design Direction:** Obsidian Hairline Precision (*Constellation Space*) × Studio-Noir Tactile Hardware (*Neural DSP Archetype: John Mayer X*)  
> **Audience:** Frontend/WebView Engineers, JUCE/C++ Audio UI Engineers, Interaction Designers, Brand Contributors

---

## Table of Contents

1. [Brand Identity, Naming Rationale & Anti-Slop Manifesto](#1-brand-identity-naming-rationale--anti-slop-manifesto)
2. [Design Token Specification (CSS Custom Properties)](#2-design-token-specification-css-custom-properties)
3. [Typography & Tablature Engraving System](#3-typography--tablature-engraving-system)
4. [Tactile vs. Minimalist Balance (The Studio-Noir Doctrine)](#4-tactile-vs-minimalist-balance-the-studio-noir-doctrine)
5. [Information Architecture & 4-Workspace Desktop Layout](#5-information-architecture--4-workspace-desktop-layout)
   - [Persistent Studio Top Bar](#51-persistent-studio-top-bar)
   - [Workspace 01 — Calibration Studio](#52-workspace-01--calibration-studio)
   - [Workspace 02 — Signal Chain & Plugin Host](#53-workspace-02--signal-chain--plugin-host)
   - [Workspace 03 — Record & Transcribe](#54-workspace-03--record--transcribe)
   - [Workspace 04 — Tablature Editor](#55-workspace-04--tablature-editor)
6. [Micro-Interactions, Motion Curves & Tactile Controls](#6-micro-interactions-motion-curves--tactile-controls)
7. [Keyboard Shortcut Matrix](#7-keyboard-shortcut-matrix)
8. [Accessibility & Colorblind-Safe Audio Telemetry Standards](#8-accessibility--colorblind-safe-telemetry-standards)
9. [Anti-Slop Design Review Checklist (10 Mandatory PR Gates)](#9-anti-slop-design-review-checklist-10-mandatory-pr-gates)

---

## 1. Brand Identity, Naming Rationale & Anti-Slop Manifesto

### 1.1 Naming Rationale — Why **Choralim**

**Choralim** sits comfortably on a studio dock alongside *Ableton*, *FabFilter*, *Valhalla*, *Melodyne*, and *Neural*. Its strength lies in its dual musical and cultural lineage:

1. **Choral / Harmonic Voicing:** Guitar playing is inherently polyphonic—multiple strings ringing together as unified harmonic voices. Generic audio-to-MIDI tools flatten that geometry; **Choralim** begins by listening to *your* instrument's physical string acoustics (fundamental $f_0$, stiff-string inharmonicity $B$, and pickup comb notches) to separate every voice onto its exact string and fret.
2. **Lune's Catalyst (*Clair Obscur: Expedition 33*):** Named after Lune's signature late-game weapon *Choralim* (obtained from *Chromatic Glissando*), evoking methodical scholarship, musical artistry, and quiet precision rather than generic tech branding.

The name makes zero reference to "AI," "GPT," "Auto," "Magic," or "TabGen." Great studio instruments outlive hype cycles.

### 1.2 Brand Mark & Wordmark Architecture

* **Wordmark:** Set in **Inter Tight SemiBold (`600`)**, title case `Choralim`, tight optical tracking (`-0.035em`), rendered in Warm Off-White (`#F3F1EE`). Never stylized with gradients on the letters themselves.
* **Harmonic Node Emblem (`16×16` / `24×24` vector grid):** Two razor-sharp `1px` vertical hairline rules representing the 12th-fret harmonic node bisecting a subtle horizontal string axis, anchored by a single `3px` warm tube-amber (`#FF8F45`) resonance dot at center. Monochrome-capable for macOS menu bar and print headers.
* **Product Sub-line (Splash / About / Docs only):** `GUITAR TRANSCRIPTION STUDIO` in `JetBrains Mono` `10px`, uppercase, `+0.14em` tracking, `#85817C`.

### 1.3 Brand Voice & Copywriting Standards

Choralim speaks like a calm, veteran mastering engineer—terse, exact, and deeply respectful of the player's time and ears.

| Context | Anti-Slop Copy (Forbidden) | Choralim Studio Copy (Required) |
| :--- | :--- | :--- |
| Calibration prompt | *"Let's tune up and unlock AI magic! ✨"* | `Pluck String 6 (E2) open, then 12th-fret harmonic.` |
| Processing audio | *"Our neural brain is decoding your epic riff..."* | `ANALYZING · 118.0 BPM · 4/4 · PASS 2/2` |
| Dry DI verification | *"Awesome! Your clean tone is ready to rock! 🎸"* | `DI TAP LOCKED · -12.4 dBFS PEAK · PRE-FX` |
| Uncertain fret guess | *"AI is only 62% sure about this note! 🤔"* | `Str 4 · Fret 7 (A3) — Move to Str 3 · Fret 2?` |
| Empty state | *"Nothing here yet! Click below to get started 🚀"* | `No takes recorded. Arm input [R] or import WAV/FLAC.` |
| Clipping alert | *"Whoa, too loud! Turn it down!"* | `INPUT CLIP (+0.6 dBFS) · Reduce interface gain.` |

### 1.4 The Anti-Slop Creative Manifesto

Session guitarists, transcribers, and composers have an immediate, visceral allergy to "AI-slop" software. They recognize it within 500 milliseconds: violet-to-cyan neon glows, bubbly SaaS cards with heavy drop shadows, sparkle (`✨`) buttons, bloated onboarding modals, and fake confidence percentages cluttering the workspace.

Choralim rejects every convention of generic AI wrappers in favor of five studio-grade commitments:

1. **Obsidian Quietude Over Neon Noise:** Pure `#000000` / `#0C0C0F` darkrooms framed by razor-thin `1px` hairlines (`rgba(255,255,255,0.085)`). Color is never decorative; light appears only where electrical signal, tube warmth, or musical focus exists.
2. **Acoustic Truth Over AI Theater:** No fake animated neural nets, no spinning sparkle loaders. Every visualizer displays real DSP telemetry—RMS/peak envelopes, harmonic partials, string inharmonicity $\beta$, and sample-accurate latency.
3. **Tactile Instrumentality Where Hands Expect It:** Layout chrome stays austere and architectural (*Constellation Space*), while musical controls—rotary gain/macro knobs, ballistic VU meters, faceted jewel pilot lamps, and the ebony/rosewood fretboard—carry quiet, photorealistic studio hardware weight (*Neural DSP Archetype: John Mayer X*).
4. **Humble Confidence:** Transcription software is a collaborator, not an oracle. Choralim never pollutes a score with red/yellow/green traffic lights or `87%` badges. Clean notes stay silent `#F3F1EE`; only the 5–10% of ambiguous string/fret voicings carry a whispered `2px` amber underline so the player fixes them in seconds and moves on.
5. **Zero-Friction Tone Integrity:** Guitarists play better when their tone feels alive. Choralim lets players monitor through their real VST3/AU rigs (Neural DSP, UAD, Tone King, etc.) while silently tapping a pristine, uncolored Dry DI stream for transcription.

---

## 2. Design Token Specification (CSS Custom Properties)

All UI layers (WebView / React / Svelte / Tauri / JUCE WebBrowserComponent) **must** consume these exact CSS custom properties. Raw hex values in component stylesheets are forbidden.

```css
/* ==========================================================================
   CHORALIM DESIGN SYSTEM — CORE TOKENS v1.0
   Aesthetic: Constellation Space (Obsidian Hairlines) × Neural DSP (Studio-Noir)
   ========================================================================== */

:root {
  /* ------------------------------------------------------------------------
     1. CANVAS & ELEVATED DARK SURFACES (Obsidian Stack)
     ------------------------------------------------------------------------ */
  --bg-void: #000000;                  /* Window frame, deep letterbox, canvas void */
  --bg-backdrop: #060608;              /* Primary workspace backdrop behind modules */
  --surface-1: #0C0C0F;                /* Studio Top Bar, main structural panels, staff bg */
  --surface-2: #121216;                /* Rack slots, hardware housings, calibration decks */
  --surface-3: #141417;                /* Interactive controls, segmented pills, inputs */
  --surface-4: #1B1B1F;                /* Hover states, active pills, floating popovers */
  --surface-recessed: #08080A;         /* Meter wells, oscilloscope canvas, knob sockets */

  /* ------------------------------------------------------------------------
     2. STRUCTURAL HAIRLINES & BEVELS
     ------------------------------------------------------------------------ */
  --border-hairline: rgba(255, 255, 255, 0.085);      /* Default 1px structural divider */
  --border-emphasis: rgba(255, 255, 255, 0.16);       /* Active frame, hovered control */
  --border-bright: rgba(255, 255, 255, 0.28);         /* Crisp focus / hardware rim highlight */
  --border-recess: rgba(0, 0, 0, 0.72);               /* Inset hardware chassis shadow */
  --border-hairline-amber: rgba(255, 143, 69, 0.38);  /* Active workspace / selected slot */

  /* ------------------------------------------------------------------------
     3. INK HIERARCHY (Warm Off-White — Never Harsh #FFFFFF)
     ------------------------------------------------------------------------ */
  --ink-primary: #F3F1EE;              /* Primary text, active tab frets, active labels */
  --ink-secondary: #BDB9B4;            /* Secondary UI text, chord labels, descriptions */
  --ink-muted: #85817C;                /* Metadata, units, inactive labels (Surface 0-3 ONLY) */
  --ink-muted-elevated: #9A9691;       /* WCAG AA muted text on Surface-4 (#1B1B1F) */
  --ink-disabled: #524F4B;             /* Disabled controls, ghost grid ticks */
  --ink-inverse: #0C0C0F;              /* Text rendered atop solid amber CTA fills */

  /* ------------------------------------------------------------------------
     4. WARM TUBE-AMBER LIGHT RAMP (Primary Brand & Lamp Accent)
     ------------------------------------------------------------------------ */
  --accent-amber-ramp: linear-gradient(92deg, #FFD9B8 0%, #FFAE78 42%, #FF7A2E 100%);
  --accent-amber-ramp-vertical: linear-gradient(180deg, #FFD9B8 0%, #FFAE78 45%, #FF7A2E 100%);
  --accent-amber: #FF8F45;             /* Solid primary accent, active indicators, focus rings */
  --accent-amber-soft: #FFD9B8;        /* Specular hot-core for jewel lamps & active frets */
  --accent-amber-deep: #C86424;        /* Pressed state, deep bezel glow */
  --accent-amber-wash: rgba(255, 143, 69, 0.12);      /* Subtle active selection fill */
  --accent-amber-glow: rgba(255, 122, 46, 0.28);      /* Restrained tube-lamp radial halo */

  /* ------------------------------------------------------------------------
     5. SEMANTIC AUDIO TELEMETRY
     ------------------------------------------------------------------------ */
  --telemetry-good: #4FDC8B;           /* Pitch locked, nominal gain (-18 to -6 dBFS), DI valid */
  --telemetry-good-wash: rgba(79, 220, 139, 0.12);
  --telemetry-warn: #F5B942;           /* Flat/sharp offset, soft-clip caution, low-confidence tab */
  --telemetry-warn-wash: rgba(245, 185, 66, 0.14);
  --telemetry-clip: #FF5B4F;           /* Digital clip (> -0.3 dBFS), Record Armed / Live Rec */
  --telemetry-clip-wash: rgba(255, 91, 79, 0.16);
  --telemetry-di: #7FB5FF;             /* Clean Dry DI bus, pre-FX waveform, harmonic trace */
  --telemetry-di-wash: rgba(127, 181, 255, 0.12);

  /* ------------------------------------------------------------------------
     6. PRINT & ARCHIVAL SHEET EXPORT (Strictly Print Preview Only)
     ------------------------------------------------------------------------ */
  --paper-stone: #E7E5E0;              /* Warm archival stone paper for PDF/Print preview */
  --paper-ink: #111113;                /* Engraving ink on warm stone */
  --paper-ink-muted: #55524E;          /* Measure numbers & annotations on paper */
  --paper-staff-line: rgba(17, 17, 19, 0.26);

  /* ------------------------------------------------------------------------
     7. TACTILE STUDIO HARDWARE MATERIALITY (Neural DSP-Inspired Modules)
     ------------------------------------------------------------------------ */
  /* Brushed Anodized Aluminum Knob Surface */
  --hw-knob-cap: radial-gradient(circle at 32% 28%, #3A3A42 0%, #222228 52%, #131317 100%);
  --hw-knob-rim: conic-gradient(
    from 215deg,
    #2C2C32 0deg, #52525C 48deg, #1E1E24 125deg,
    #46464F 210deg, #18181D 290deg, #2C2C32 360deg
  );
  --hw-knob-shadow: 0 4px 10px rgba(0, 0, 0, 0.72), inset 0 1px 0 rgba(255, 255, 255, 0.14);

  /* Faceted Tube Pilot Jewel Lamps */
  --hw-jewel-amber: radial-gradient(circle at 38% 35%, #FFF1E0 0%, #FFAE78 32%, #FF7A2E 68%, #6A2408 100%);
  --hw-jewel-ruby: radial-gradient(circle at 38% 35%, #FFE2DF 0%, #FF7A70 30%, #E0352B 68%, #590D0A 100%);
  --hw-jewel-off: radial-gradient(circle at 38% 35%, #3A3836 0%, #1C1B1A 65%, #0F0E0E 100%);

  /* Interactive Fretboard Woods & Hardware */
  --hw-board-ebony: linear-gradient(180deg, #151417 0%, #0F0E11 50%, #141316 100%);
  --hw-board-rosewood: linear-gradient(180deg, #281C17 0%, #1E1410 50%, #241814 100%);
  --hw-fretwire: linear-gradient(90deg, #6E6C68 0%, #C8C4BC 45%, #84817B 100%);
  --hw-nut-bone: #DDD8CE;
  --hw-inlay-pearl: radial-gradient(circle at 40% 35%, #F2EFE9 0%, #CFCAC0 70%, #9E998F 100%);
  --hw-string-wound: #A39D94;
  --hw-string-plain: #CFCBC4;

  /* ------------------------------------------------------------------------
     8. TYPOGRAPHY
     ------------------------------------------------------------------------ */
  --font-display: 'Inter Tight', -apple-system, BlinkMacSystemFont, sans-serif;
  --font-sans: 'Inter', 'IBM Plex Sans', -apple-system, BlinkMacSystemFont, sans-serif;
  --font-mono: 'JetBrains Mono', ui-monospace, 'SFMono-Regular', monospace;

  /* ------------------------------------------------------------------------
     9. SPACING, RADII & ARCHITECTURAL GEOMETRY (4px Spatial Grid)
     ------------------------------------------------------------------------ */
  --space-1: 4px;
  --space-2: 8px;
  --space-3: 12px;
  --space-4: 16px;
  --space-5: 20px;
  --space-6: 24px;
  --space-8: 32px;
  --space-10: 40px;

  --radius-none: 0px;                  /* Primary hairline workspace panes & splitters */
  --radius-xs: 2px;                    /* Telemetry tags, LED bars, fret highlights */
  --radius-sm: 4px;                    /* Buttons, inputs, rack slot cards, pills */
  --radius-md: 6px;                    /* Floating popovers, modals, dropdowns */
  --radius-round: 9999px;              /* Strictly rotary knobs, jewel lamps, fret dots */

  --topbar-height: 52px;
  --subbar-height: 40px;
  --fretboard-height: 212px;

  /* ------------------------------------------------------------------------
     10. MOTION & TIMING CURVES
     ------------------------------------------------------------------------ */
  --ease-studio: cubic-bezier(0.2, 0.7, 0.1, 1);   /* Constellation primary deceleration */
  --ease-snap: cubic-bezier(0.15, 0.85, 0.25, 1);  /* Mechanical switch detent */
  --ease-thermal: cubic-bezier(0.3, 0, 0.2, 1);    /* Tube jewel & VU peak decay */

  --dur-instant: 80ms;
  --dur-fast: 140ms;
  --dur-normal: 220ms;
  --dur-thermal: 320ms;

  /* ------------------------------------------------------------------------
     11. Z-INDEX LAYERS
     ------------------------------------------------------------------------ */
  --z-base: 0;
  --z-sticky: 20;
  --z-topbar: 40;
  --z-popover: 60;
  --z-modal-backdrop: 80;
  --z-modal: 90;
  --z-toast: 100;
}
```

### Palette Role Discipline

| Token Group | Hex / Value | Permitted Usage | Strictly Forbidden Usage |
| :--- | :--- | :--- | :--- |
| **Obsidian Stack** | `#000000` – `#1B1B1F` | All darkroom backgrounds, panels, racks, modals | Never tint with navy/indigo/purple saturation |
| **Warm Tube-Amber** | `#FFD9B8 → #FF7A2E`, `#FF8F45` | Active tab indicator, primary CTA, active fretboard note, pilot lamp, playhead | Never use as full-panel background fills or large text blocks |
| **Dry DI Blue** | `#7FB5FF` | Pre-FX DI lane, clean waveform envelope, harmonic partial trace | Never use as generic primary UI button color |
| **Audio Telemetry** | `#4FDC8B`, `#F5B942`, `#FF5B4F` | Tuning lock, clip/record, confidence underline, meter segments | Never use decoratively outside real signal/edit state |
| **Warm Stone Paper** | `#E7E5E0` | **Exclusively** Print/PDF Export Sheet Preview & rendered print output | Never use as a "Light Mode" theme for studio workspaces |

---

## 3. Typography & Tablature Engraving System

### 3.1 Font Stack & Roles

1. **`Inter Tight` (Display & Studio Headers):** Architectural presence for workspace titles, tuning readouts, modal headers, and splash screens. Tightened negative tracking echoes *Constellation Space*.
2. **`Inter` / `IBM Plex Sans` (UI & Editorial):** Clean, optically neutral interface labels, menu items, tooltips, plugin names, and long-form guidance.
3. **`JetBrains Mono` (Telemetry, Indices & Tablature Frets):** Mandatory `font-variant-numeric: tabular-nums` and `font-feature-settings: "zero" 1` (slashed zero) for zero horizontal jitter when real-time numbers update at 60Hz (Hz frequencies, cents offset, sample rate, dBFS, timecode, BPM, fret numerals, and `01`–`05` workflow indicators).

### 3.2 Type Scale

| Role | Family | Size / Line-Height | Weight | Tracking | Case / Notes |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Display Studio Title** | `Inter Tight` | `28px / 32px` | `600` | `-0.03em` | Title Case (`Calibration Studio`) |
| **Section Header** | `Inter Tight` | `18px / 22px` | `600` | `-0.02em` | Title Case (`Signal Routing`) |
| **Module / Rack Title** | `Inter` | `13px / 18px` | `500` | `-0.005em` | Title Case (`Archetype: John Mayer X`) |
| **Body / Control Label** | `Inter` | `12px / 16px` | `400` / `500` | `0em` | Standard UI copy |
| **Telemetry Hero (Cents / BPM)** | `JetBrains Mono` | `32px / 36px` | `500` | `-0.04em` | Tabular nums (`-0.4¢`, `118.0`) |
| **Telemetry Standard** | `JetBrains Mono` | `12px / 16px` | `500` | `0em` | Tabular (`48 kHz · 128 smp · 5.3 ms`) |
| **Workflow Index & Micro-Label** | `JetBrains Mono` | `10px / 14px` | `600` | `+0.09em` | Uppercase (`01 CALIBRATE`, `PRE-FX DI`) |
| **Tablature Fret Numeral** | `JetBrains Mono` | `13px / 13px` | `600` | `-0.02em` | Tabular, optical `#0C0C0F` halo cutout (`2px` horizontal padding) over 1px staff line |

### 3.3 Tablature Engraving Optical Rules

* **Staff Line Spacing:** `16px` vertical pitch between string lines (`6` strings = `80px` staff core; `7` strings = `96px` staff core), rendered at `1px` crisp device-pixel-aligned strokes (`rgba(243, 241, 238, 0.22)` in darkroom; `rgba(17, 17, 19, 0.26)` in `#E7E5E0` print preview).
* **Knockout Halo:** Every fret number sits inside a `2px 3px` solid background mask (`--surface-1` in darkroom, `--paper-stone` in print) so the staff line cleanly breaks behind the digit without colliding with strokes on `0`, `8`, or `12`.
* **Double-Digit Kerning:** Frets `10`–`24` tighten to `-0.06em` letter-spacing so two-digit frets maintain uniform beat rhythm without crowding adjacent sixteenth notes.

---

## 4. Tactile vs. Minimalist Balance (The Studio-Noir Doctrine)

The core tension—and magic—of Choralim is balancing **Constellation Space's austere 1px architectural shell** with **Neural DSP's physical studio warmth**. We enforce this via the **"Obsidian Gallery Frame, Studio Hardware Core"** rule:

| Layer | Aesthetic Grammar | Implementation Rules |
| :--- | :--- | :--- |
| **Architectural Shell** (Top Bar, Splitters, Tabs, Menus, Modals, Data Tables, Tab Staff) | **Constellation Space** | Pure flat surfaces (`#000`–`#141417`), `1px solid rgba(255,255,255,0.085)` borders, zero drop shadows, `0px`–`4px` corners, crisp typographic hierarchy, generous negative space. |
| **Hardware Modules** (Rotary Knobs, VU/Peak Meters, Jewel Pilot Lamps, Interactive Fretboard, VST3/AU Rack Faceplates) | **Neural DSP Archetype: John Mayer X** | Subtle brushed anodized aluminum specular gradients, knurled rotary edges with `270°` calibrated tick arc, faceted ruby/amber pilot jewel lamps with restrained radial glow, authentic ebony/rosewood fretboard grain with nickel fretwire and pearl inlays. |

### The 20% Tactile Budget Rule
No single viewport should exceed **~20% tactile hardware surface area**. Tactile hardware is reserved exclusively for **continuous audio controls, real-time meters, and the guitar fretboard itself**. Never put skeuomorphic wood panels on dialogs, never add fake rack-mount screws to text lists, and never place drop shadows under flat buttons.

---

## 5. Information Architecture & 4-Workspace Desktop Layout

Choralim is organized around the guitarist's exact chronological studio workflow (`01` → `04`), eliminating modal wizard traps while keeping every tool one keypress (`Cmd/Ctrl + 1–4`) away.

```text
+======================================================================================+
| [Choralim] | 01 CALIBRATE  02 SIGNAL  03 RECORD  04 TABLATURE | [Transport] | [HW I/O] |  52px Top Bar
+======================================================================================+
|                                                                                      |
|                       ACTIVE WORKSPACE STAGE (100% Viewport - 52px)                  |
|            1px Hairline Sub-Grid (rgba(255,255,255,0.085)) · Zero Outer Chrome       |
|                                                                                      |
+======================================================================================+
```

**Viewport Constraints:**
* **Minimum Window Size:** `1280 × 760px` (macOS Retina & Windows 100%–150% DPI aware)
* **Optimal Studio Canvas:** `1440 × 900px` to `2560 × 1440px`
* **Native Titlebar:** Unified frameless dark titlebar (`#0C0C0F`) — macOS traffic lights inset `14px` left inside Top Bar; Windows min/max/close controls docked right inside Top Bar.

---

### 5.1 Persistent Studio Top Bar

**Height:** `52px` · **Background:** `--surface-1` (`#0C0C0F`) · **Bottom Border:** `1px solid var(--border-hairline)`.

```text
+----------------------------------------------------------------------------------------------------------+
| ● ● ● | [◈ Choralim] | 01 CALIBRATE  02 SIGNAL  03 RECORD  04 TABLATURE |  |<  ▷  ◉  ⟳ | 004:02:18 | 118.0 |
|                                                                         [Metronome]   [Strat '62 ▾] [==] |
|                                                                              [48kHz · 128 · 5.3ms] [I/O] |
+----------------------------------------------------------------------------------------------------------+
```

#### Zone Breakdown (Left → Center → Right)

1. **Brand & Workspace Navigation (Left):**
   * Compact `Choralim` mark (`16px` emblem + wordmark; hides wordmark below `1340px` width).
   * 4 Workspace Tabs with `JetBrains Mono` index (`01`–`04`) in `--ink-muted` + `Inter` `12px` label:
     * Active tab displays `--ink-primary` text, `--accent-amber` index (`01`), and a `2px` bottom bar filled with `--accent-amber-ramp`.
     * Calibration status dot: subtle `5px` emerald dot (`#4FDC8B`) next to `01` once the active guitar profile is calibrated; amber dot (`#F5B942`) if tuning/calibration is unverified.

2. **Studio Transport Cluster (Center):**
   * **Return to Zero (`|<`)**, **Play / Pause (`▷` / `⏸`)**, **Record Arm / Record (`◉`)** — the Record button features a recessed **faceted ruby jewel pilot lamp** (`--hw-jewel-ruby`) that glows warmly with subtle `2s` breathing when armed and holds steady bright crimson when tracking.
   * **Loop Toggle (`⟳`)** with amber active state.
   * **Precision Clock Readout** (recessed `--surface-recessed` pill, `1px` hairline): `004:02:18` (Bar:Beat:Subdivision) clickable to toggle `00:08.42` (MM:SS.ms), `JetBrains Mono` `13px`.
   * **Tempo & Meter Pill:** `118.0 BPM` (drag vertically or double-click to type; `Tap` micro-button) · `4/4` · **Metronome Toggle** (with 1-bar / 2-bar count-in dropdown).

3. **Audio Interface & Hardware Telemetry Strip (Right):**
   * **Guitar Profile Selector:** Dropdown pill showing active instrument profile (e.g., `Strat '62 · SSS · Drop D`) — switches scale length, string count, tuning, and stored inharmonicity $\beta$ map instantly.
   * **Input Gain Staging Meter:** Horizontal `68px × 8px` recessed segmented peak/RMS meter (`--telemetry-good` up to `-6 dBFS`, `--telemetry-warn` `-6` to `-1 dBFS`, `--telemetry-clip` peak hold LED at `> -0.3 dBFS`). Clicking the clip LED clears peak hold; hovering reveals exact numeric `Peak: -9.2 dBFS · RMS: -18.4 dBFS`.
   * **Sample Rate / Buffer / Latency Pill:** `48 kHz · 128 smp · 5.3 ms` in `JetBrains Mono` `11px` with subtle hairline border. Clicking opens the **Audio Interface I/O Popover** (Driver/CoreAudio/ASIO selection, Input Channel 1–2 Hi-Z selector, Output Device, Buffer size `32`–`1024`, Sample Rate `44.1`–`96 kHz`).

---

### 5.2 Workspace 01 — Calibration Studio

**Purpose:** Measure the exact physical guitar—string count, tuning, intonation, and overtone stiffness ($\beta$)—so Choralim's transcription engine distinguishes open vs. fretted same-pitch notes with studio precision.

```text
+---------------------------------------------------------------------------------------------------+
| CALIBRATION STUDIO   [ 6-STR | 7-STR ]   [ Tuning: Standard E ▾ ]   [ A4: 440.0 Hz ]  [24 Frets ▾]|
| Per-String:  [6: E2 ▾]  [5: A2 ▾]  [4: D3 ▾]  [3: G3 ▾]  [2: B3 ▾]  [1: E4 ▾]      [Auto-Detect]  |
+---------------------------------------------------------------------+-----------------------------+
|                                                                     | CALIBRATION SEQUENCE        |
|                   GUIDED PLUCK TUNER & STROBE                       | [●] 6 · E2   82.41 Hz  LOCK |
|                        G3 · 196.00 Hz                               | [●] 5 · A2  110.00 Hz  LOCK |
|                           -0.4¢                                     | [●] 4 · D3  146.83 Hz  LOCK |
|           ◀ -50¢  ·········|▲|·········  +50¢ ▶                     | [◉] 3 · G3  Pluck 12th Harm |
|                  [==== STROBE BAND ====]                            | [○] 2 · B3  246.94 Hz  WAIT |
|         Step 2/2: Pluck 12th-Fret Harmonic on String 3              | [○] 1 · E4  329.63 Hz  WAIT |
+---------------------------------------------------------------------+-----------------------------+
| HARMONIC & INHARMONICITY SIGNATURE TRACE (String 3 · G3)            | INSTRUMENT SIGNATURE        |
|   f1    f2    f3    f4    f5    f6    f7    f8                      | Scale: 25.5" · Gauge: ~.010 |
|   │     │     │     │     │     │     │     │   β = 0.000182        | Pickup: Neck Single-Coil    |
|   │·····│·····│·····│·····│·····│·····│·····│   Deviation: +1.4¢@f6 | Noise Floor: -74.2 dBFS     |
|                                                                     | [ Save Guitar Profile ]     |
+---------------------------------------------------------------------+-----------------------------+
```

#### Component Specifications

1. **Instrument Configuration Strip (`48px` sub-header):**
   * **String Count Segmented Toggle:** `6-STR` / `7-STR` (`--surface-3` track, `--surface-4` active pill with `1px` `--border-emphasis`).
   * **Tuning Preset Dropdown:** `Standard E`, `Eb Standard`, `Drop D`, `DADGAD`, `Open G`, `Drop C`, `7-Str Standard B`, `7-Str Drop A`, plus `Custom`.
   * **Per-String Manual Dropdowns:** 6 or 7 compact hairline dropdown chips (`6: E2` … `1: E4`) allowing semitone/octave overrides for any string. Non-standard strings display a subtle amber dot (`#FF8F45`).
   * **Reference Pitch Control:** `A4 = 440.0 Hz` draggable numeric pill (`430.0`–`450.0 Hz`).

2. **Guided Pluck Calibration Stage (Left-Center Primary Panel):**
   * **Dual-Mode Strobe & Precision Needle Tuner:**
     * Upper readout: Target string & pitch (`G3 · 196.00 Hz`) in `Inter Tight`, huge tabular cents offset (`-0.4¢`) in `JetBrains Mono` `36px`.
     * **Precision Needle Scale (`-50¢` to `+50¢`):** Fine calibrated `1px` tick marks; needle smoothly glides with damped ballistics (`cubic-bezier(0.2, 0.7, 0.1, 1)`). Turns `#4FDC8B` within `±2.0¢`, `#F5B942` within `±15¢`, `#FF5B4F` beyond `±15¢`.
     * **Optical Strobe Band:** Horizontal recessed window (`--surface-recessed`) displaying crisp phase bars that drift left (flat) or right (sharp) and freeze rock-solid when locked in tune.
   * **Guided 2-Step Pluck Prompt:** Clear instruction line (`Step 1/2: Pluck String 3 Open` → `Step 2/2: Lightly touch & pluck 12th-Fret Harmonic`). Automatic onset detection advances to the next string after a `600ms` sustained lock—zero mouse clicks needed while holding a guitar.

3. **Real-Time Harmonic & Inharmonicity Signature Trace (Bottom-Left Panel):**
   * Oscilloscope-grade `--surface-recessed` canvas with subtle `1px` hairline frequency/partial grid.
   * Plots measured harmonic overtones $f_1 \dots f_8$ as thin luminous `#7FB5FF` vertical stems against the theoretical pure-integer partial markers, overlaid with a smooth warm-amber (`#FF8F45`) dispersion curve displaying the live fitted inharmonicity coefficient ($\beta = 0.000182$).
   * Gives players unmistakable visual proof that Choralim is fingerprinting their actual strings and pickups.

4. **Per-String Lock Confirmation Rail (Right Column, `320px` fixed):**
   * Vertical list of strings (`6` to `1`, or `7` to `1`). Clicking any string jumps directly to re-calibrating it.
   * States per row:
     * **Waiting:** Hollow circle `○`, muted `#85817C` label.
     * **Active:** `1px` `--border-hairline-amber` row border, subtle `--accent-amber-wash` fill, pulsing amber indicator `◉`.
     * **Locked:** Crisp emerald status LED `#4FDC8B`, `LOCK` mono badge, measured open frequency & $\beta$ value.
   * **Bottom Card:** Summarized Instrument Signature (Noise Floor dBFS, estimated pickup spectral tilt, calibration timestamp) and primary warm-amber CTA `Save Profile` (or `Update Profile`).

---

### 5.3 Workspace 02 — Signal Chain & Plugin Host

**Purpose:** Deliver uncompromised studio guitar tone through external VST3/AU amp sims while feeding Choralim's transcription engine an untainted, pre-FX Dry DI signal.

```text
+---------------------------------------------------------------------------------------------------+
| SIGNAL CHAIN & PLUGIN HOST                                     [ Rescan Plugins ]  [ Bypass All ] |
+---------------------------------------------------------------------------------------------------+
|                                   VISUAL DRY DI SPLIT DIAGRAM                                     |
|                                                                                                   |
|   [ Ch 1 Hi-Z ]               ┌──── DRY DI TAP (#7FB5FF) ──────────────────────▶ [ CHORALIM ENGINE ]|
|   (O) Input Trim              │     Pre-FX · Uncolored · -12.1 dBFS · VERIFIED   (Pitch & Onsets) |
|   [Ø] Phase [Gate] ───────────┤                                                                   |
|                               └──── MONITOR & TONE BUS (#FF8F45) ──────────────▶ [ MONITOR OUT  ] |
+-------------------------------------------------------------------------------+-------------------+
| VST3 / AU MONITOR PLUGIN RACK (Does NOT affect Dry DI transcription)          | MONITOR CONSOLE   |
| +-------------------+ +-------------------------------+ +-------------------+ |                   |
| | 01 · PRE-FX    [●]| | 02 · AMP SIM              [●] | | 03 · POST-FX   [○]| |   DRY / WET BLEND |
| | Neural DSP        | | NEURAL DSP                    | | Valhalla DSP      | |     (O) 100% WET  |
| | Tube Screamer     | | Archetype: John Mayer X       | | VintageVerb       | |   DI ──────── WET |
| |                   | |  (O)    (O)     (O)     (O)   | |                   | |                   |
| | (O) Drv  (O) Tone | | Gain   Master  Reverb   Pres  | | (O) Mix  (O) Dec  | |   MONITOR LEVEL   |
| |                   | |  4.2     6.8     3.1     5.5  | |                   | |      (O) -3.0 dB  |
| | [Preset ▾]  [ ↗ ] | | [Clean Dumble ▾]       [ ↗ ]  | | [Plate 1970 ▾] [↗]| |                   |
| | 0.1 ms            | | 0.7 ms · VST3                 | | BYPASSED          | | [✓] Record Wet    |
| +-------------------+ +-------------------------------+ +-------------------+ |     Stem w/ DI    |
|                                    [ + Insert VST3 / AU Plugin ]              | [ Limiter: ON ]   |
+-------------------------------------------------------------------------------+-------------------+
```

#### Component Specifications

1. **Visual Dry DI Split Diagram (Top Architectural Band, `172px`):**
   * Crisp orthographic `2px` bus routing pipes—strictly right-angle architectural schematics (never droopy cartoon patch cables).
   * **Input Node (Left):** Interface channel selector (`Ch 1 Hi-Z`), brushed-aluminum **Input Trim Rotary Knob** (`-12` to `+24 dB`), Phase Invert (`Ø`) toggle, and subtle Noise Gate indicator (affects monitor bus only; Dry DI remains raw).
   * **Split Junction:** Clearly bifurcates into two illuminated buses with subtle directional signal-present luminosity proportional to input RMS:
     * **Upper Bus (`#7FB5FF` Dry DI Tap):** Labeled `CLEAN DI → CHORALIM TRANSCRIPTION ENGINE` with a live mini RMS bar and a crisp `PRE-FX VERIFIED` badge. Reinforces confidence that high-gain fuzz or heavy reverb will never degrade tab accuracy.
     * **Lower Bus (`#FF8F45` Monitor & Tone Bus):** Feeds straight into the VST3/AU Plugin Rack below.

2. **VST3 / AU Plugin Rack (Center-Left Horizontal Module Bay):**
   * Supports up to `6` drag-reorderable serial slots (`Pre-FX` → `Amp` → `Cab/IR` → `Post-FX`), plus an inline `[ + Insert VST3 / AU Plugin ]` hairline slot with instant search/filter by vendor (`Neural DSP`, `Universal Audio`, `FabFilter`, `Valhalla`, `Tone King`, etc.).
   * **Plugin Slot Hardware Card (`--surface-2`, `1px` `--border-hairline`, active slot `--border-emphasis`):**
     * **Header Strip:** Monospace slot index (`02`), Vendor & Plugin Name (`NEURAL DSP · Archetype: John Mayer X`), Power/Bypass switch with **amber pilot jewel LED** (lit `#FF8F45` when active, dark `--hw-jewel-off` when bypassed).
     * **4 Inline Macro Rotary Knobs:** Tactile Neural DSP-style brushed-aluminum knobs (`36px` diameter) with `270°` hairline arc, specular pointer notch, and tabular value beneath (`4.2`, `6.8`). Automatically maps top amp parameters (e.g., *Gain, Master, Reverb, Presence*) or allows right-click `Learn Parameter` from any exposed VST3/AU parameter.
     * **Footer Bar:** Preset dropdown selector, **Open Native Plugin Window (`↗`)** button (launches the authentic third-party VST3/AU UI window cleanly), plugin format & reported PDC latency (`0.7 ms · VST3`), and delete/replace menu (`⋯`).

3. **Monitor Blend & Output Console (Right Column, `260px` fixed):**
   * **Dry DI / Wet Monitor Blend Rotary (`56px` hero brushed-aluminum knob):** Lets the player blend `0%` (pure dry DI check) to `100%` (full Neural DSP amp monitor) seamlessly with zero clicks.
   * **Studio Monitor Level Rotary (`44px`)** + Vertical Stereo Output Peak/RMS Meter (`L / R`).
   * **Safety Limiter Toggle** (prevents accidental monitor blasts when loading high-gain plugins).
   * **"Archive Wet Audio Alongside Dry DI" Checkbox:** Records both stems cleanly per take so the guitarist can audition with original tone during tab editing.

---

### 5.4 Workspace 03 — Record & Transcribe

**Purpose:** Distraction-free live tracking deck showing the raw Dry DI waveform, immediate note/chord onset recognition, multi-take comping lanes, and a real-time interactive fretboard mirroring the player's hands.

```text
+---------------------------------------------------------------------------------------------------+
| TAKE 03 (ACTIVE) · 118.0 BPM · 4/4    [ Punch: Bar 1–8 ]   [ Auto-Transcribe: Live ▾ ]  [Open Tab]|
+---------------------------------------------------------------------------------------------------+
|  1             2             3             4             5             6             7            |
|  Em9                         A13                         Dm9           G13           Cmaj9        |
|  ▁▂█▇▄▂▁▂▆█▅▃▁ ▁▃▇█▆▃▂▁▂▅▇▄▂▁▂█▆▄▂▁▃▇█▅▃▁ ▁▂▆█▅▃▂▁▂▄▇▅▂▁ ▁▃█▇▅▃▁ ▁▂▆█▅▃▁ ▁▂█▇▆▅▄▃▂▁              |
|  │E2 B2 G3 D4  │F#4  H  G4   │A2 G3 C#4 F#4              │D3 C4 E4     │G2 F3 B3 E4               |
+---------------------------------------------------------------------------------------------------+
| TAKE LANES (3)                                                                         [Collapse] |
| [★] Take 03 · 14:22 · 97.2% lock · 8 bars    ▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓   [Active]   |
| [ ] Take 02 · 14:19 · 94.8% lock · 8 bars    ░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░   [Audition] |
| [ ] Take 01 · 14:15 · 91.1% lock · 8 bars    ░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░   [Audition] |
+---------------------------------------------------------------------------------------------------+
| LIVE FRETBOARD FINGERING TRACE [ Ebony | Rosewood ]                                    [ 24 Fr ]  |
| ||===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===||
| ||---|---|---|---|-●-|---|---|---|---|---|---|---|-◉-|---|---|---|---|---|---|---|---|---|---|---|| e
| ||---|---|---|---|-●-|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|| B
| ||---|---|---|-●-|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|| G
| ||---|---|-●-|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|| D
| ||---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---| A
| ||-◉-|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---| E
|   0   1   2   3   4   5   6   7   8   9  10  11  12  13  14  15  16  17  18  19  20  21  22  23  24
+---------------------------------------------------------------------------------------------------+
```

#### Component Specifications

1. **Primary Waveform & Real-Time Onset Stream (Top Stage, flexible height):**
   * **Ruler & Chord Track:** Bar/beat grid lines (`1px` subtle `rgba(255,255,255,0.06)` beats, `0.14` bars), draggable amber loop/punch braces, and a crisp **Detected Chord Track** (`Em9`, `A13`, `Dm9`) in `Inter Tight` `13px` `#F3F1EE`.
   * **Dry DI Waveform Canvas (`--surface-recessed`):** High-DPI anti-aliased waveform rendered in `#7FB5FF` (Dry DI blue) at 65% opacity with a razor-sharp `1px` bright center envelope. Detected note onset transients display thin vertical `#FF8F45` tick hairs along the bottom axis.
   * **Playhead:** Crisp `1px` vertical line in `--accent-amber` (`#FF8F45`) with a `7px` triangular cap at the ruler. During live recording, an active crimson recording head (`#FF5B4F`) sweeps left-to-right with zero dropped frames (`60fps` GPU canvas).
   * **Real-Time Note & Articulation Stream:** Compact `28px` ribbon directly beneath the waveform displaying live recognized pitch tokens (`E2`, `G3`, `F#4`) and articulation chips (`H`, `P`, `/`, `b`, `~`, `PM`) as they land.

2. **Take Lanes Drawer (Middle Collapsible Band, `132px` expanded / `32px` collapsed):**
   * Clean hairline list of takes (`Take 01`, `Take 02`, `Take 03`) with timestamp, bar count, miniature waveform preview, star/favorite toggle (`★`), and instant 1-click audition or comp switching.
   * Active take row highlights with a `2px` left `--accent-amber` vertical bar and `--surface-2` background.

3. **Live Interactive Fretboard Fingering Trace (Bottom Docked Stage, `212px`):**
   * **Tactile Materiality:** Toggleable **Ebony** (`--hw-board-ebony`, dark studio default) or **Rosewood** (`--hw-board-rosewood`, warm vintage nod to Archetype: John Mayer X) finish, subtle matte woodgrain texture, bone nut (`--hw-nut-bone`), brushed nickel-silver fretwire (`--hw-fretwire`) with authentic diminishing fret spacing (12-TET geometric ratio $2^{-n/12}$), and mother-of-pearl dot inlays at frets `3, 5, 7, 9, 12 (double), 15, 17, 19, 21, 24 (double)`.
   * **String Gauges:** Progressive visual thickness from `1.0px` plain high-E (`--hw-string-plain`) to `2.4px` wound low-E / `2.8px` low-B (`--hw-string-wound`).
   * **Live Note Illumination:** Plucked strings briefly vibrate (subtle `0.8px` high-frequency lateral shimmer decaying over `240ms`), while active fretted notes glow as warm tube-amber nodes (`#FF8F45` core with `#FFD9B8` highlight and subtle `--accent-amber-glow`), scaled subtly in brightness by pick velocity. Open strings illuminate cleanly over the bone nut.

---

### 5.5 Workspace 04 — Tablature Editor

**Purpose:** Turn an automated transcription into a flawless, publishable, guitarist-idiomatic score in minimal keystrokes—combining Guitar Pro-speed editing with whisper-quiet confidence guidance.

```text
+---------------------------------------------------------------------------------------------------+
| [ 1/4 ▾ ] [ . ] [ 3 ] | [H/P] [/] [b] [~] [PM] [◇] [x] | [Uncertain Only: 4] | [Tab+Std ▾] [Export]|
+---------------------------------------------------------------------------------------------------+
|                                                                                                   |
|   Bar 1   Em9                     [● Punch]   Bar 2   A13                     [● Punch]           |
|   e |-------------10--12h14p12------------|-------------------9---12b14---|                       |
|   B |---------12--------------------------|-----------10------------------|                       |
|   G |-----12--------------------------9---|-------9-----------------------|                       |
|   D |-------------------------------------|---11--------------------------|                       |
|   A |-------------------------------------|-------------------------------|                       |
|   E |--0----------------------------------|-------------------------------|                       |
|                                       ‾‾                                                          |
|                                  (2px #F5B942)  +----------------------------------------------+  |
|                                                 | Low-Confidence Voicing · Str 3 · Fret 9 (E4) |  |
|                                                 | [↑ Move to Str 2 · Fret 5]  [↓ Str 4 · Fr 14]|  |
|                                                 | Hand span: 3 frets · Optimal  [Enter Confirm]|  |
|                                                 +----------------------------------------------+  |
+---------------------------------------------------------------------------------------------------+
| SYNCHRONIZED FRETBOARD (Click same-pitch highlighted frets to re-voice instantly)                 |
| ||===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===|===||
| ||---|---|---|---|---|---|---|---|---|---|---|---|-○-|---|---|---|---|---|---|---|---|---|---|---|| e (Alt)
| ||---|---|---|---|-○-|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|| B (Alt)
| ||---|---|---|---|---|---|---|---|-◉-|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|| G (Sel)
| ||---|---|---|---|---|---|---|---|---|---|---|---|---|---|-○-|---|---|---|---|---|---|---|---|---|| D (Alt)
+---------------------------------------------------------------------------------------------------+
```

#### Component Specifications

1. **Editor Context Toolbar (`40px` hairline sub-bar):**
   * **Rhythm Palette:** Whole (`1`), Half (`2`), Quarter (`4`), Eighth (`8`), Sixteenth (`16`), Thirty-Second (`32`), Dotted (`.`), Triplet (`3`), Rest (`R`).
   * **Guitar Articulations:** Hammer-On/Pull-Off (`H`), Slide (`/`), Bend (`b` with `½`, `full`, `1½`, pre-bend & release curve editor), Vibrato (`~`), Palm Mute (`PM`), Natural/Pinch Harmonic (`◇`), Dead/Muted Note (`x`), Ghost Note (`(n)`).
   * **Confidence Review Pill:** `Review Uncertain (4)` — clicking or pressing `]` jumps sequentially through the few ambiguous notes so players polish the entire track in under 60 seconds.
   * **View Mode Selector:** `Tab Only`, `Tab + Standard Notation`, `Continuous Horizontal`, `Print Page Preview` (activates the `--paper-stone` `#E7E5E0` sheet canvas).
   * **Export Button:** Solid warm-amber primary CTA (`--accent-amber` fill, `--ink-inverse` text, `4px` radius).

2. **High-Contrast Tablature Staff Canvas (`--surface-1` darkroom / `--paper-stone` print preview):**
   * Crisp `#F3F1EE` `JetBrains Mono` fret numerals with optical staff-line knockouts.
   * **Active Cursor Box:** Razor-sharp `1px solid #FF8F45` rectangular cell (`20px × 16px`) with `--accent-amber-wash` fill—immediately clear, zero visual bloat.
   * **Bar-Level Punch-In Re-Record:** Hovering any measure number header reveals a discreet `[◉ Punch]` button (`Shift+R` with cursor in bar). Clicking initiates a 1-bar count-in, re-records only the selected bar(s) over the existing backing groove, and seamlessly replaces the tablature in-place without disturbing surrounding bars.

3. **Confidence Subtlety & 1-Click "Move to Alternate String" (Signature UX Feature):**
   * **Zero Noise Policy:** Notes with transcription confidence `≥ 85%` display in pure, uninterrupted `#F3F1EE`. Never show numeric confidence percentages (`87%`, `94%`) inline on the staff.
   * **Subtle Amber Underline:** Only low-confidence string/fret assignments (`< 85%`) receive a crisp **`2px solid #F5B942` underline** positioned `2px` below the fret numeral (accompanied by a tiny `3px` corner dot for colorblind redundancy).
   * **Voicing Micro-Popover (on selection or hover):** Anchored cleanly below the staff without obstructing adjacent notes:
     * Shows pitch & current assignment: `Str 3 · Fret 9 (E4)`.
     * **1-Click "Move to Alternate String" Buttons:** Lists musically valid same-pitch alternatives sorted by biomechanical hand-span cost (e.g., `Move to Str 2 · Fret 5 · Span 3fr` and `Move to Str 4 · Fret 14 · Span 5fr`). Also triggered instantly via `Alt + ↑` / `Alt + ↓`.
     * **Confirm (`Enter`):** Locks the user's choice and immediately clears the amber underline.

4. **Synchronized Interactive Fretboard (Bottom Docked Stage):**
   * Mirrors playback and cursor selection in real time.
   * When a note is selected in the tab, its current fret glows solid `#FF8F45`, while **all same-pitch alternate string positions** appear as crisp hollow rings (`1.5px solid #7FB5FF` or `#BDB9B4`). Clicking any hollow ring instantly moves the note to that string in the tablature!

5. **Export Modal (`640px` max-width centered dialog, `--surface-2`, `1px` `--border-emphasis`):**
   * Left pane: Live high-DPI **Warm Stone (`#E7E5E0`) Print Preview** thumbnail of page 1 (or structured preview for MIDI/ASCII).
   * Right pane: Format tabs (`Guitar Pro .gp / .gp5`, `Vector PDF`, `MusicXML`, `MIDI .mid`, `Clean ASCII .txt`), engraving toggles (Include Standard Notation, Chord Diagrams, Tuning/Tempo Header, MPE Per-String MIDI Channels), and primary `Export File` CTA.

---

## 6. Micro-Interactions, Motion Curves & Tactile Controls

### 6.1 Motion Philosophy

Motion in Choralim behaves like precision milled audio hardware—weighted, swift, and dead-stop accurate. **Zero spring bounce. Zero elastic overshoot.**

| Interaction | Duration | Curve | Behavior |
| :--- | :--- | :--- | :--- |
| Button / Toggle / Tab switch | `80ms` | `--ease-snap` | Immediate crisp border & ink shift |
| Popover / Dropdown / Voicing card | `140ms` | `--ease-studio` (`cubic-bezier(.2,.7,.1,1)`) | `4px` vertical translate + opacity `0 → 1` |
| Take Drawer / Side Panel glide | `220ms` | `--ease-studio` (`cubic-bezier(.2,.7,.1,1)`) | GPU transform/grid transition, no layout thrash |
| Tube Jewel Lamp & VU Peak Hold | `320ms` | `--ease-thermal` | Instant attack (`16ms`), warm exponential decay |
| Tuner Needle & Strobe | `60fps` RAF | Critically damped 2nd-order filter | Zero jitter, instant response to pluck transient |
| `prefers-reduced-motion: reduce` | `0ms` | Linear opacity only | Disables all slides, pulses, and string shimmer |

### 6.2 Tactile Rotary Knob Interaction Specification (Neural DSP Standard)

Every rotary knob (`Input Trim`, `Plugin Macros`, `Dry/Wet Blend`, `Monitor Level`) obeys exact studio DAW ergonomics:

* **Geometry:** `270°` active sweep (`-135°` to `+135°`), brushed aluminum cap (`--hw-knob-cap`), conical metallic rim (`--hw-knob-rim`), crisp `2px × 8px` `#F3F1EE` indicator line, and outer `2px` recessed track filled with `--accent-amber-ramp` from zero (or center bipolar) to current value.
* **Pointer Drag:** Vertical drag (`180px` drag distance = full `0%–100%` sweep). Cursor hides/locks during drag on native desktop to prevent screen-edge clipping.
* **Fine-Tune Mode:** Hold `Shift` while dragging for `10×` precision (`1800px` full sweep).
* **Reset to Default:** `Double-Click` or `Alt/Option + Click` snaps cleanly to nominal default (`0.0 dB`, `100% Wet`, etc.).
* **Scroll Wheel:** Hover + scroll nudges by `2%` increments (`0.5%` with `Shift`).
* **Keyboard Accessible:** Focusable via `Tab` (`role="slider"`), arrow keys nudge `1%`, `Shift + Arrow` nudges `10%`, `Home`/`End` jump min/max.
* **Live Readout:** Tabular `JetBrains Mono` pill (`+3.5 dB`) appears cleanly beneath or replaces label during drag.

---

## 7. Keyboard Shortcut Matrix

Modeled on **Guitar Pro** and modern DAW conventions so experienced transcribers rarely touch the mouse. (`Cmd` on macOS maps to `Ctrl` on Windows/Linux.)

| Category | Action | macOS | Windows / Linux |
| :--- | :--- | :--- | :--- |
| **Workspaces** | Switch to `01 Calibration Studio` | `Cmd + 1` | `Ctrl + 1` |
| | Switch to `02 Signal Chain & Plugins` | `Cmd + 2` | `Ctrl + 2` |
| | Switch to `03 Record & Transcribe` | `Cmd + 3` | `Ctrl + 3` |
| | Switch to `04 Tablature Editor` | `Cmd + 4` | `Ctrl + 4` |
| **Transport** | Play / Pause | `Space` | `Space` |
| | Return to Zero / Selection Start | `Enter` (in Record) / `Home` | `Home` |
| | Record / Stop Recording | `R` | `R` |
| | Punch-In Re-Record Active Bar(s) | `Shift + R` | `Shift + R` |
| | Toggle Loop Region | `L` | `L` |
| | Toggle Metronome | `K` | `K` |
| **Tab Navigation** | Move Beat Left / Right | `←` / `→` | `←` / `→` |
| | Move String Up / Down | `↑` / `↓` | `↑` / `↓` |
| | Jump Previous / Next Measure | `Cmd + ←` / `Cmd + →` | `Ctrl + ←` / `Ctrl + →` |
| | Jump Next / Previous Uncertain Note | `]` / `[` | `]` / `[` |
| **Fret & Voicing** | Enter Fret Number (`0`–`24`) | `0`–`9` (`350ms` 2-digit chord) | `0`–`9` (`350ms` 2-digit chord) |
| | **Move Note to Alternate String (Same Pitch)** | **`Option + ↑` / `Option + ↓`** | **`Alt + ↑` / `Alt + ↓`** |
| | Confirm Low-Confidence Note (Clear Underline) | `Enter` | `Enter` |
| | Delete Note / Insert Rest | `Backspace` / `Delete` | `Backspace` / `Delete` |
| | Transpose Note/Selection ±1 Semitone | `Shift + ↑` / `Shift + ↓` | `Shift + ↑` / `Shift + ↓` |
| **Rhythm** | Halve / Double Note Duration | `-` / `+` (`=`) | `-` / `+` (`=`) |
| | Toggle Dotted Note | `.` | `.` |
| | Toggle Triplet | `/` | `/` |
| **Articulations** | Hammer-On / Pull-Off (`H` / `P`) | `H` | `H` |
| | Bend Editor (`b`) | `B` | `B` |
| | Legato / Shift Slide (`/`) | `S` | `S` |
| | Vibrato (`~`) | `V` | `V` |
| | Palm Mute (`PM`) | `P` | `P` |
| | Dead / Muted Note (`x`) | `X` | `X` |
| | Natural / Artificial Harmonic (`◇`) | `N` | `N` |
| | Ghost Note (`(n)`) | `O` | `O` |
| **Signal & File** | Bypass All Monitor Plugins | `Cmd + Shift + B` | `Ctrl + Shift + B` |
| | Undo / Redo | `Cmd + Z` / `Cmd + Shift + Z` | `Ctrl + Z` / `Ctrl + Y` |
| | Open Export Modal | `Cmd + E` | `Ctrl + E` |

---

## 8. Accessibility & Colorblind-Safe Telemetry Standards

### 8.1 Verified WCAG 2.1 Contrast Matrix

Every foreground/background pairing in Choralim is mathematically verified against WCAG 2.1 AA (`≥ 4.5:1` normal text, `≥ 3.0:1` UI components) and AAA (`≥ 7.0:1`).

| Foreground Token | Background Token | Measured Ratio | WCAG Rating | Usage Rule |
| :--- | :--- | :---: | :---: | :--- |
| `--ink-primary` (`#F3F1EE`) | `--bg-void` (`#000000`) | **18.63:1** | AAA | Primary headings, active canvas text |
| `--ink-primary` (`#F3F1EE`) | `--surface-1` (`#0C0C0F`) | **17.33:1** | AAA | Primary UI & Tablature fret numerals |
| `--ink-primary` (`#F3F1EE`) | `--surface-4` (`#1B1B1F`) | **15.23:1** | AAA | Active pills, hovered controls, popovers |
| `--ink-secondary` (`#BDB9B4`) | `--surface-1` (`#0C0C0F`) | **10.01:1** | AAA | Secondary labels, chords, descriptions |
| `--ink-muted` (`#85817C`) | `--surface-1` (`#0C0C0F`) | **5.05:1** | AA | Metadata & inactive indices (Surface 0–3) |
| `--ink-muted` (`#85817C`) | `--surface-3` (`#141417`) | **4.75:1** | AA | Permitted up to Surface-3 only |
| `--ink-muted-elevated` (`#9A9691`) | `--surface-4` (`#1B1B1F`) | **5.84:1** | AA | **Mandatory** muted ink on Surface-4 (`#85817C` is `4.44:1` — forbidden on Surface-4) |
| `--accent-amber` (`#FF8F45`) | `--surface-1` (`#0C0C0F`) | **8.62:1** | AAA | Active indices, icons, focus rings |
| `--ink-inverse` (`#0C0C0F`) | `--accent-amber` (`#FF8F45`) | **8.62:1** | AAA | Primary CTA button text |
| `--telemetry-good` (`#4FDC8B`) | `--surface-1` (`#0C0C0F`) | **11.11:1** | AAA | Locked tuning, nominal meter |
| `--telemetry-warn` (`#F5B942`) | `--surface-1` (`#0C0C0F`) | **11.07:1** | AAA | Caution, low-confidence underline |
| `--telemetry-clip` (`#FF5B4F`) | `--surface-1` (`#0C0C0F`) | **6.38:1** | AA+ | Clip alert, record active |
| `--telemetry-di` (`#7FB5FF`) | `--surface-1` (`#0C0C0F`) | **9.26:1** | AAA | Clean DI bus & waveform |
| `--paper-ink` (`#111113`) | `--paper-stone` (`#E7E5E0`) | **14.98:1** | AAA | Print / PDF Export Sheet Preview |

### 8.2 Colorblind-Safe Audio Telemetry (Protanopia, Deuteranopia, Tritanopia)

Color **never** carries sole meaning anywhere in Choralim:

* **Tuner State:** Pairs hue with explicit spatial & glyph cues — Flat displays `◀ ♭` left of center, Locked displays solid center diamond `◆ LOCK`, Sharp displays `♯ ▶` right of center.
* **Gain Staging & Clipping:** Nominal signal fills segmented bars; clipping triggers a high-contrast `! CLIP` mono badge and solid end-cap block (never a red-only color shift).
* **Confidence Underline:** Low-confidence tab frets combine the `2px` `#F5B942` underline with a distinct dashed left tick / micro-dot marker and are reachable sequentially via `]` / `[` with screen-reader announcement (`"Uncertain voicing, String 3, Fret 9, E4. Press Alt Up or Down for alternate strings."`).
* **Dry DI vs. Monitor Bus:** Differentiated by both color (`#7FB5FF` vs. `#FF8F45`) and stroke/labeling (solid upper lane labeled `PRE-FX DI` vs. modular rack lower lane labeled `MONITOR FX`).

### 8.3 Keyboard-Only & Screen Reader Ergonomics

* **Focus Rings:** Crisp `2px solid var(--accent-amber)` with `2px` offset rendered strictly via `:focus-visible` (mouse users retain razor-clean hairline aesthetics; keyboard navigators get unmistakable visibility).
* **Full Keyboard Tab Editing:** 100% of tablature creation, string re-voicing, articulation assignment, punch-in recording, and export flows operate without touching a mouse.
* **ARIA Live Regions:** Polite `aria-live="polite"` announcements for tuning lock (`"String 3 G3 locked"`), bar punch-in completion, and selected tab cell (`"Measure 4, Beat 2, String 2, Fret 12, B4, Hammer-on"`). High-frequency real-time meters (`60Hz`) are marked `aria-hidden="true"` with an accessible on-demand numeric summary to avoid screen-reader flooding.

---

## 9. Anti-Slop Design Review Checklist (10 Mandatory PR Gates)

Every UI pull request in Choralim **must pass all 10 rules** before merge. A single violation blocks approval.

1. **Zero AI-Slop Color Pollution:** Are there any cheap neon purple-to-cyan SaaS gradients, glowing glassmorphism blurs, or rainbow badges anywhere in the diff? *(Must be NO. Note: intentional themes such as the Royal Purple Studio Theme in Section 10 use disciplined, muted royal-amethyst hardware tokens—never saturated neon or violet-cyan gradients.)*
2. **Obsidian & Hairline Integrity:** Do all darkroom containers use exact `--bg-*` / `--surface-*` tokens and `1px solid var(--border-hairline)` borders instead of heavy drop shadows or bubbly `12px+` card radii? *(Must be YES.)*
3. **Zero Emoji & AI-Hype Copy:** Are the UI strings completely free of emojis (`✨`, `🎸`, `🚀`), exclamation marks, and "AI magic" marketing fluff? *(Must be YES.)*
4. **Tabular Monospace Discipline:** Do *all* live numbers (Hz, cents, BPM, timecode, dBFS, buffer/latency, fret numbers, `01`–`04` indices) use `JetBrains Mono` with `font-variant-numeric: tabular-nums` so nothing jitters horizontally at 60Hz? *(Must be YES.)*
5. **Tactile Budget Restraint (≤ 20%):** Are photorealistic hardware textures strictly limited to rotary knobs, VU/peak meters, jewel pilot lamps, rack faceplates, and the fretboard—leaving layout chrome razor-flat? *(Must be YES.)*
6. **Confidence Subtlety Enforced:** Does the Tablature Editor hide confidence scores on reliable notes (`≥ 85%`) and show *only* the subtle `2px` `#F5B942` underline on uncertain notes (`< 85%`)? *(Must be YES.)*
7. **Warm Stone Print Containment:** Is `#E7E5E0` (`--paper-stone`) strictly isolated to Print/PDF Export Preview and never leaked into studio tracking/editing chrome? *(Must be YES.)*
8. **Mechanical Motion Compliance:** Do all animations use `--ease-studio` (`cubic-bezier(0.2, 0.7, 0.1, 1)`), `--ease-snap`, or `--ease-thermal` with zero spring bounce, and fully respect `prefers-reduced-motion`? *(Must be YES.)*
9. **Colorblind & Contrast Verified:** Does every text/surface pair meet WCAG AA (including `--ink-muted-elevated` on `#1B1B1F`), and does every audio status indicator pair color with shape, position, or text? *(Must be YES.)*
10. **Keyboard-First Guitar Ergonomics:** Can a guitarist holding an instrument trigger calibration, transport, `Alt+↑/↓` same-pitch re-voicing, confidence jumping (`]`/`[`), and bar punch-in (`Shift+R`) without hunting through nested menus? *(Must be YES.)*

---

## 10. Multi-Theme Architecture & Royal Purple Studio Theme (Planned)

While **Obsidian Amber** (`data-theme="obsidian-amber"`) ships as the default studio-lighting theme, the production WebView UI must be **theme-token-driven** from Day 1 so musicians can switch studio moods cleanly without breaking contrast or visual restraint.

### 10.1 First-Class Theme: `royal-purple` (Stakeholder Favorite)

Royal purple is easy to ruin if treated like cyberpunk neon. The Choralim **Royal Purple Studio Theme** treats purple like a **custom-shop royal violet flame-maple PRS top under dim studio lighting**—deep plum-obsidian surfaces paired with understated imperial amethyst accents and crisp silver/warm-ivory ink:

```css
:root[data-theme="royal-purple"] {
  /* Deep Plum-Obsidian Surfaces (subtle cool-violet undertone, never muddy gray) */
  --bg-void: #030205;
  --bg-backdrop: #07050C;
  --surface-1: #0D0A14;
  --surface-2: #14101E;
  --surface-3: #191426;
  --surface-4: #211B31;
  --surface-recessed: #08060D;

  /* Structural Hairlines */
  --border-hairline: rgba(235, 226, 255, 0.085);
  --border-emphasis: rgba(235, 226, 255, 0.16);
  --border-hairline-accent: rgba(164, 124, 255, 0.42);

  /* Royal Amethyst Accent Ramp (restrained luxury, zero cyan/magenta neon) */
  --accent-primary: #9B6BFF;
  --accent-primary-soft: #DCCBFF;
  --accent-primary-deep: #6C3CE9;
  --accent-primary-ramp: linear-gradient(92deg, #E2D4FF 0%, #B48CFF 45%, #7C4DFF 100%);
}
```

### 10.2 Theme Implementation Invariants for Phase 1–2 UI Engineers

1. **Zero Hardcoded Hex in Components:** Every component binds strictly to semantic accent tokens (`--accent-primary`, `--accent-primary-ramp`, `--border-hairline-accent`) rather than amber-specific names.
2. **Semantic Audio Telemetry Stays Invariant:** Clipping (`#FF5B4F`), locked tuning (`#4FDC8B`), low-confidence caution (`#F5B942`), and pre-FX Dry DI tap (`#7FB5FF`) remain consistent across all themes so studio muscle memory never breaks.
3. **Theme Switcher Location:** Clean segmented theme selector inside Studio Preferences (`Obsidian Amber` · `Royal Purple` · future custom community themes via JSON token packs).
