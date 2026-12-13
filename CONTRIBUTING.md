# Contributing to Choralim

A useful first contribution can be a four-note riff that the transcriber gets wrong. You can help with a microphone and a guitar. An interface is optional.

## Report a transcription error

[Open an issue](https://github.com/LongSeb/choralim/issues/new/choose) and include the smallest example that shows the problem.

- **What you played** — tuning, strings and frets in order. String 1 is the highest string. Include any repeated attacks, bends or notes left ringing.
- **What Choralim wrote** — the extra, missing or misplaced notes and the time in the take. A screenshot or a few lines of ASCII tab help.
- **Setup** — operating system, build or commit, guitar, microphone or pickup, sample rate and calibration status. Indicate whether you chose **All strings** or one string. For a CLI report, include the command and reported provider, with personal file paths removed.

For instance, “I played fret 13 on G twice. The tab shows two clusters of four notes. I expected two notes on string 3.” Reporting the expected string helps distinguish an incorrect pitch from a correct pitch on the wrong string.

Keep private audio and profile files out of public issues. If you want to contribute a recording to a benchmark, first describe it in an issue. Use an original performance of your own music that you can share under CC BY 4.0 or CC0. Include the guitar, string gauge, tuning, pickup or microphone setup and sample format. Arrange file transfer with the maintainers before uploading. Keep raw takes and training caches out of Git.

[Report security vulnerabilities privately](SECURITY.md).

## Find the right code

| Area | Where to start |
| --- | --- |
| Pitch, calibration, fingering and tab data | [C++20 core](core/libchoralim-core/) and [architecture notes](docs/architecture/DSP_AND_ML_ARCHITECTURE.md) |
| Recording, playback and exports | [Standalone app](app/src/) and [command-line transcriber](app/cli/) |
| DAW insert and isolated monitoring | [Plug-in](plugin/) and [host processes](host/) |
| Desktop interface | [WebView UI](ui/), [control tests](tests/ui/) and [design system](docs/design/DESIGN_SYSTEM.md) |
| Training and evaluation | [Model notes](models/README.md), [training utilities](tools/ml/) and [benchmark guide](tests/bench/README.md) |
| Public site and browser examples | [Product site](docs/index.html) and [prototype](prototype/index.html) |

## Run the checks

For full Windows and macOS builds, follow the [desktop instructions](README.md#build-from-source). To work on the core without JUCE, use a C++20 toolchain, CMake 3.22 or newer and Ninja. Run from the repository root. On Windows use an x64 developer prompt.

```sh
cmake --preset core-only-tests
cmake --build --preset core-only-tests
ctest --preset core-only-tests
```

### Transcription and audio

Keep the core independent of JUCE. Audio callbacks must never allocate or free heap memory, acquire locks, perform I/O, log, make system calls or throw exceptions. Hand work to background threads via bounded lock-free queues or atomic snapshots. Keep third-party plug-in loading and processing in the isolated host.

Add a Catch2 regression for an audio change. For a detector or solver change, compare the same labeled takes on the base and proposed revisions. Report onset and pitch F1, exact tab F1, extra and missed notes, and correct positions among pitch matches. Name the dataset, profile and model. Keep evaluation performances separate from training and threshold selection. See the [evaluation commands](tests/bench/README.md) and [release criteria](docs/qa/QA_AND_RELEASE_PLAN.md).

The [dry-input calibration test](tests/test_plugin_di_fixtures.cpp) in the full build is optional. To run it, point `CHORALIM_DI_FIXTURE_DIR` at a flat directory of mono WAVs outside the repo. Use lowercase names such as `prs_e-standard_s6.wav` or `seven_b-standard-7_s7.wav`. Each recording needs at least 1.25 seconds at 44.1–192 kHz. Tune within 45 cents at A4 = 440 Hz. Keep the first 200 ms below −45 dBFS, pluck once between 200 and 450 ms and let the string ring for at least 750 ms. Keep the peak below −0.5 dBFS.

```powershell
$env:CHORALIM_DI_FIXTURE_DIR = 'D:\choralim-di'
ctest --preset windows-x64-release -R 'plugin.External dry DI'
```

The [monitor tests](tests/test_monitor_worker.cpp) use `CHORALIM_TEST_GAIN_VST3` for a half-gain VST3 test effect. Without these local fixtures, the corresponding tests report a skip.

### Studio and website

With Node.js 20 or newer, run the WebView tests against a simulated native bridge. No audio device is needed.

```sh
npm ci --prefix tests/ui --ignore-scripts
npm test --prefix tests/ui
node --check docs/script.js
node --check prototype/app.js
```

Use semantic color tokens and check both Obsidian Amber and Royal Purple. Verify keyboard navigation, focus, readability at smaller window sizes and stable control positions as signal and tuning states change. For UI changes, include before and after screenshots or a short recording at 1× and 2× scaling. Identify any behavior checked only with a simulated host.

## Open a pull request

Discuss large architectural changes in an issue first. Branch from `main`, keep the change focused and use a descriptive commit such as `fix(tuner): keep controls still between plucks`. Fill in the [pull request template](.github/PULL_REQUEST_TEMPLATE.md), update the [changelog](CHANGELOG.md) for user-facing changes and check CI. List any skipped tests and unverified hardware.

Follow the [Code of Conduct](CODE_OF_CONDUCT.md). Retain each file's license header. Core and UI sources use [Apache-2.0](LICENSE). The native app, plug-in and host use [GPL-3.0-or-later](LICENSE-GPL-3.0).

### Desktop checks before pushing

After building the standalone app, plug-in, helpers and tests, run
`python scripts/check_desktop.py build/windows-x64-release` or
`python3 scripts/check_desktop.py build/macos-universal-release`.
CI and release builds use the same command. It runs CTest, saves
`Testing/desktop.xml` under the build directory and checks that the benchmark,
monitor and take editor tests ran. Configure with Python 3.10 or newer available
so CMake registers the benchmark tests. The external DI and gain plug-in
fixtures remain optional.
