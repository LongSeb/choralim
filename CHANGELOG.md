# Changelog

All notable changes to **Choralim** will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

---

## [Unreleased]

### Planned (Phase 1 — Native Engine Foundation)
- C++20 real-time DSP engine with lock-free pre-FX dry DI tap and polyphonic pitch/onset estimator.
- Guided per-guitar / per-pickup calibration wizard modeling string inharmonicity ($B_s$) and pickup spectral profile.
- Out-of-process VST3/AU plugin host worker with automatic crash bypass and Plugin Delay Compensation (PDC).
- Automated Catch2 unit tests, RTSan real-time verification, and `Choralim-Bench-Mini` offline golden-WAV CI gate.

---

## [0.1.0-proposal] - 2026-12-12

Initial commercial-grade open-source architecture proposal, interactive studio prototype, and QA/release governance baseline for **Choralim**.

### Added
- **QA & Release Engineering Plan** (`docs/qa/QA_AND_RELEASE_PLAN.md`): Defined `Choralim-Bench v1` multi-guitar acoustic benchmark corpus, quantitative accuracy release gates (Onset F1 ≥ 95%, Pitch F1 ≥ 96%, Calibrated String+Fret Accuracy ≥ 92%, Technique F1 ≥ 85%), 8-hour zero-dropout real-time soak protocol, third-party VST3/AU crash-isolation matrix, macOS Universal signing/notarization & Windows Authenticode pipelines, and 4-layer automated test pyramid.
- **Open-Source Governance & Licensing:** Added Apache-2.0 `LICENSE`, `CONTRIBUTING.md` (including real-time safety & anti-slop UI bar), `CODE_OF_CONDUCT.md` (Contributor Covenant v2.1), `SECURITY.md` (disclosure policy & audio plugin sandboxing notes), and `CHANGELOG.md`.
- **GitHub Collaboration & Automation:** Added structured Issue Templates (`bug_report.md` with audio interface/sample-rate/buffer/plugin/guitar telemetry fields, `feature_request.md`, `config.yml`), `PULL_REQUEST_TEMPLATE.md`, `.gitignore`, and GitHub Actions workflows (`ci.yml` and `release.yml`).

[Unreleased]: https://github.com/longseb/choralim/compare/v0.1.0-proposal...HEAD
[0.1.0-proposal]: https://github.com/longseb/choralim/releases/tag/v0.1.0-proposal
