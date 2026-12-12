# Security Policy

## Supported Versions

Choralim follows Semantic Versioning (`MAJOR.MINOR.PATCH`). Security fixes are backported to the active release branches listed below:

| Version / Phase | Security Support Status |
| :--- | :--- |
| `0.1.x-proposal` *(Current Prototype & Spec)* | Active — Best-effort fixes on `main` |
| `0.x` *(Alpha / Beta Pre-Releases)* | Latest pre-release only |
| `1.x` *(Commercial Stable — Planned)* | Full security support for latest minor (`1.x`) + previous minor for 6 months |

---

## Reporting a Vulnerability

**Please do not report security vulnerabilities through public GitHub Issues or Discussions.**

If you discover a potential security vulnerability in Choralim (including memory corruption in DSP/file parsers, sandbox escape in the VST3/AU plugin host, auto-updater verification bypasses, or supply-chain issues), please report it privately via **GitHub Private Vulnerability Reporting**:

- **Report URL:** `https://github.com/longseb/choralim/security/advisories/new`
- **Maintainer:** Sebi Torres (`@longseb`)

### What to Include
To help us triage and reproduce the issue quickly, please include:
1. Affected Choralim version / commit hash, OS, and CPU architecture (`arm64` / `x64`).
2. Detailed description of the vulnerability and potential impact.
3. Minimal proof-of-concept (e.g., crafted `.gp`/`.musicxml`/`.mid`/`.wav`/preset file, plugin-host reproduction steps, or WebView IPC payload).
4. Any suggested remediation or patch if available.

### Response & Disclosure Timeline
- **Acknowledgment:** Within **48 hours** of receipt.
- **Initial Triage & Severity Assessment:** Within **7 calendar days**.
- **Coordinated Disclosure:** We aim to ship fixes for High/Critical issues within **30 days** and follow a standard **90-day coordinated disclosure window** before public advisory publication. Credit will be given to reporters unless anonymity is requested.

---

## Audio Plugin Hosting & Native Security Architecture Notes

Desktop audio workstations face unique native security surfaces. Choralim is architected with defense-in-depth across four explicit trust boundaries:

### 1. Out-of-Process VST3 / AU Plugin Isolation
Third-party audio plugins (amp sims, reverbs, dynamics processors) are native binaries signed by external vendors and frequently incorporate complex graphics engines or DRM modules.
- Choralim isolates third-party VST3/AU plugins inside a dedicated **out-of-process worker (`ChoralimPluginHost`)** communicating over bounded shared-memory audio rings.
- **macOS Hardened Runtime:** Only the isolated `ChoralimPluginHost` worker requests `com.apple.security.cs.disable-library-validation` when needed to load third-party signed plugins; the primary `Choralim.app` process maintains full Hardened Runtime library validation.
- **Important Trust Boundary Note:** Process isolation protects session stability, prevents plugin crashes from corrupting the main application or losing recorded takes, and limits accidental memory corruption. However, because commercial third-party audio plugins require legitimate access to user preset folders, GPU rendering, and license managers (e.g., iLok / PACE), **installing a malicious audio plugin remains equivalent to executing untrusted local code**. Only install VST3/AU plugins from trusted vendors.

### 2. Untrusted File & Project Parsers
Importing external files (`.wav`, `.aiff`, `.flac`, `.gp` / `.gp5` / `.gpx`, `.musicxml`, `.mid`, calibration profiles `.json`) is treated as untrusted input:
- All binary and XML/JSON parsers enforce strict bounds checking, recursion/size limits, and zero-external-entity (XXE disabled) parsing.
- Continuous fuzzing (`libFuzzer` / OSS-Fuzz target planned in Phase 1) covers audio decoders and notation importers.

### 3. WebView & Local IPC Boundary
Where Choralim renders studio UI via an embedded native WebView (WKWebView / WebView2):
- Strict Content Security Policy (`CSP`) disallows remote script execution and `eval`.
- Native-to-JS bridge messages are strictly schema-validated; arbitrary shell execution or unrestricted filesystem traversal is never exposed to the UI context.

### 4. Signed Updates & Zero-By-Default Telemetry
- All official release binaries and installers are cryptographically signed (Apple Developer ID + Notarization on macOS; Authenticode with RFC 3161 timestamps on Windows) and published with `SHA256SUMS.txt` and build provenance attestations.
- Auto-update manifests require valid cryptographic signatures (EdDSA / Authenticode verification) prior to download/install.
- Crash telemetry is **strictly opt-in (disabled by default)** and never transmits audio recordings, tablature, MIDI, or user-identifiable file paths.
