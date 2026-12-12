---
name: Bug Report
about: Report a transcription accuracy error, audio dropout, plugin host crash, or UI issue in Choralim.
title: "[Bug]: "
labels: ["bug", "triage"]
assignees: ""
---

## Summary
A clear, concise description of what happened.

---

## Studio & System Environment

- **Choralim Version / Commit:** *(e.g. `v0.1.0-proposal`, `v0.2.0-alpha.1`, or git SHA)*
- **Choralim Format:** *(Standalone / VST3 / AU / Web Prototype)*
- **Operating System & Architecture:** *(e.g. macOS 15.2 Apple Silicon M3 Pro / Windows 11 24H2 x64)*
- **Audio Interface & Driver:** *(e.g. Focusrite Scarlett 2i2 4th Gen [ASIO] / UAD Apollo Twin X [CoreAudio] / Audient iD14 / Built-In)*
- **Sample Rate & Buffer Size:** *(e.g. `48 kHz / 64 smpl`, `96 kHz / 128 smpl`)*
- **Hosted Third-Party Plugin(s) & Format:** *(e.g. Neural DSP Archetype: John Mayer X VST3 v1.0.1, Valhalla VintageVerb AU — or "None / Dry DI only")*
- **DAW Host (if running Choralim as a plugin):** *(e.g. Logic Pro 11.1 / Ableton Live 12 / Reaper 7 — or "N/A (Standalone)")*

## Guitar & Calibration Details *(Important for Transcription / Fret Bugs)*

- **Guitar / Instrument:** *(e.g. Fender Stratocaster 6-str, Gibson Les Paul, 7-str Ibanez, Steel Acoustic, Classical Nylon)*
- **Pickup / Mic Configuration:** *(e.g. Neck Single-Coil, Bridge Humbucker, Pos 4, Neumann KM184 @ 12th fret)*
- **Tuning:** *(e.g. E Standard, Drop D, DADGAD, Drop A 7-str)*
- **Calibration Profile Active?** *(Yes — calibrated on this guitar / No — uncalibrated default)*
- **Input Signal Chain:** *(e.g. Guitar -> Hi-Z DI -> Choralim pre-FX tap, monitoring high-gain wet)*

---

## Steps to Reproduce

1. Launch Choralim and configure...
2. Load plugin / select calibration profile...
3. Play / trigger...
4. Observe...

## Expected Behavior
What should have happened (e.g., exact `(string, fret)` expected, zero audio dropout, clean plugin bypass).

## Actual Behavior
What actually happened.

---

## Diagnostic Evidence (Optional but Strongly Helpful)

- [ ] Attached screenshot / screen recording (for UI or TAB rendering issues)
- [ ] Attached short dry DI WAV clip (5–15 seconds, original performance) demonstrating the transcription mismatch
- [ ] Attached crash report / Choralim log file (sanitized of personal paths)

> **Security Note:** If this bug involves a security vulnerability (memory corruption, parser exploit, sandbox escape), please do **not** post it here — report it privately via [SECURITY.md](../../SECURITY.md).
