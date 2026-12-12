## Summary
<!-- Concise explanation of what this PR changes and why. -->

Closes #<!-- issue number if applicable -->

## Type of Change
- [ ] `feat` — New feature or DSP capability
- [ ] `fix` — Bug fix (transcription, audio stability, plugin host, or UI)
- [ ] `perf` — Real-time DSP / rendering performance optimization
- [ ] `refactor` — Code restructuring with no behavior change
- [ ] `test` — Catch2 unit tests, golden-WAV fixtures, or Playwright UI tests
- [ ] `docs` — Architecture, QA plan, or contributor documentation
- [ ] `build` / `ci` — CMake, packaging, code signing, or GitHub Actions

---

## Real-Time Audio & Acoustic Accuracy Impact
*(Check N/A if this PR does not touch audio or transcription code.)*

- [ ] **Real-Time Audio Thread Safe:** Verified zero heap allocations, zero blocking locks, zero syscalls, and zero exceptions on the audio callback thread (`processBlock` / `IOProc` / `bufferSwitch`).
- [ ] **Offline Golden-WAV Metrics Checked:** Reported `Choralim-Bench-Mini` delta below (no regressions beyond release gate tolerances).
- [ ] **N/A** — Non-audio / documentation / UI-only change.

<!-- Optional benchmark table for DSP PRs:
| Metric | `main` Baseline | This PR | Delta |
| :--- | :---: | :---: | :---: |
| Note Onset F1 | — | — | — |
| Pitch F1 | — | — | — |
| Calibrated String+Fret Acc | — | — | — |
| Technique Macro-F1 | — | — | — |
-->

---

## UI / UX Craft Checklist *(Required for UI Changes)*
- [ ] Meets Choralim's **Anti-Slop Studio UI Bar** (zero decorative AI gradients, crisp typography, WCAG AA studio contrast, keyboard-first ergonomics).
- [ ] Attached before/after screenshots or screen recording verified at `1x` and HiDPI `2x`.
- [ ] **N/A** — No visual or UI changes.

---

## Verification & Governance Checklist
- [ ] Self-reviewed diff and removed debug logs / scratch files.
- [ ] Added or updated relevant automated tests and verified CI passes.
- [ ] Updated documentation / `CHANGELOG.md` (`[Unreleased]`) if user-facing behavior changed.
- [ ] Confirmed all contributions are original work compliant with the Apache-2.0 [LICENSE](../LICENSE).
