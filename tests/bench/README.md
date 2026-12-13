# Offline golden WAV evaluation

The evaluator runs `choralim-cli transcribe` once per WAV and compares the returned notes with a versioned reference. It uses the Python 3.10+ standard library.

## Run a smoke test

From the repository root, use a new or empty output directory and point `--cli` at your built executable. Include the `.exe` suffix on Windows when using an explicit path.

```sh
python -B tests/bench/generate_smoke.py --out build/bench13/smoke
python -B tests/bench/eval_golden_wav.py --cli build/choralim-cli --suite build/bench13/smoke --json-out build/bench13/smoke-report.json
python -B tests/bench/test_eval_golden_wav.py
```

The generator creates four short 48 kHz mono WAVs and their references. The cases cover low open and fretted notes in E Standard and Drop D. Smoke results apply only to these synthesized plucks. Keep generated audio in the build directory.

## Check real acoustic pickup and microphone recordings

Use [GuitarSet 1.1.0](https://zenodo.org/records/3371780) by Qingyang Xi, Rachel M. Bittner, Johan Pauwels, Xuzhou Ye and Juan P. Bello (CC BY 4.0). Save `annotation.zip` and `audio_mono-pickup_mix.zip` in `build/guitarset`. Both archives stay local. The importer pairs the original mono WAVs with converted JAMS notes, reverses the low-to-high pickup channel numbers, retains fractional MIDI pitch and rounds to the nearest semitone for fret labels.

```sh
python -B tests/bench/import_guitarset.py --source build/guitarset --out build/gs-dev
python -B tests/bench/import_guitarset.py --source build/guitarset --split holdout --out build/gs-holdout
python -B tests/bench/eval_golden_wav.py --cli build/choralim-cli --suite build/gs-dev --json-out build/gs-dev.json
```

For the microphone recordings of the same performances, save `audio_mono-mic.zip` alongside `annotation.zip`. The two sources share note labels and use separate WAV hashes.

```sh
python -B tests/bench/import_guitarset.py --source build/guitarset --recording mic --out build/mic-dev
python -B tests/bench/import_guitarset.py --source build/guitarset --recording mic --split holdout --out build/mic-holdout
python -B tests/bench/eval_golden_wav.py --cli build/choralim-cli --suite build/mic-dev --json-out build/mic-dev.json
```

Development, holdout and verification each contain a solo and accompaniment from each of six players. The smaller `fresh` split contains four pieces by two of those players. Every split uses E Standard without a measured instrument profile, so these recordings cannot establish calibrated electric DI accuracy. The same numerical gates apply and can return exit code 1. Per-case `rejectedCandidates` counts proposed pitches dropped before fingering. Missed reference notes still reduce recall.

### M1.3 DSP regression baselines

These Windows x64 runs used the mono acoustic pickup mix with no neural model. Each report includes a fingerprint of the scored inputs, per-take counts and separate solo and accompaniment results.

| Split | Onset F1 | Pitch F1 | Correct fingering among pitch matches | Correct notes across the whole performance |
| --- | ---: | ---: | ---: | ---: |
| [Development](baselines/guitarset-dev.json) | 77.51% | 70.47% | 657 / 1,100 (59.73%) | 657 / 1,495 (43.95%) |
| [Reserved pieces](baselines/guitarset-holdout.json) | 74.82% | 67.63% | 689 / 1,571 (43.86%) | 689 / 2,412 (28.57%) |

Both runs fail the release thresholds. The reserved pieces have 796 additional pitch matches with the right fingering among the alternatives. Of 358 pitch matches with at least 85% fingering confidence, 87 had the wrong primary position. The pieces differ between splits, but the players overlap. Use a separate calibrated corpus for release decisions.

To compare a new run with the matching baseline, use the same split in both paths. Inspect `regression` for changes and `gates` for absolute performance. A run can match its baseline and still return exit code 1.

```sh
python -B tests/bench/eval_golden_wav.py --cli build/choralim-cli --suite build/gs-dev --baseline tests/bench/baselines/guitarset-dev.json --json-out build/gs-dev-comparison.json
```

### Recording preview comparison

The first standalone recording preview separates repeated attacks using broadband transients and changes in the energy of individual harmonics. In preset mode it gives more weight to keeping the same hand position across repeated notes. The development pieces informed those choices. The original baseline files above remain unchanged.

| Split | Onset F1 | Pitch F1 | Correct fingering among pitch matches | Correct notes across the whole performance |
| --- | ---: | ---: | ---: | ---: |
| Development | 80.90% | 74.52% | 740 / 1,215 (60.91%) | 740 / 1,495 (49.50%) |
| Reserved pieces | 78.25% | 71.99% | 811 / 1,748 (46.40%) | 811 / 2,412 (33.62%) |

On the reserved pieces, 111 of 420 high-confidence pitch matches had an incorrect primary fingering. Review unmarked notes as well as underlined ones. All three pooled metrics improved on both splits, but all three remain below the release thresholds.

### Microphone and pickup comparison after resonance filtering

These runs compare the [first recording preview](https://github.com/LongSeb/choralim/commit/f7ec88435b29e6d2a37812800f8e7746af9c74b7) with the revised detector using Windows x64, E Standard, **All strings** and no measured profile or neural weights. Each row shows the earlier result followed by the revised one. The 12 development performances contain 1,495 reference notes and the 12 reserved performances contain 2,412.

| Input and split | Extra notes | Missed notes | Pitch F1 | Exact tab F1 |
| --- | ---: | ---: | ---: | ---: |
| Microphone, development | 1,658 → 916 | 401 → 456 | 51.52% → 60.23% | 34.24% → 41.16% |
| Microphone, reserved | 2,167 → 1,182 | 967 → 1,045 | 47.97% → 55.11% | 23.17% → 26.97% |
| Pickup, development | 551 → 385 | 280 → 323 | 74.52% → 76.80% | 45.38% → 49.02% |
| Pickup, reserved | 696 → 489 | 664 → 740 | 71.99% → 73.12% | 33.40% → 33.59% |

The detector writes fewer extra notes at the cost of missing more real attacks. On the reserved microphone pieces, 669 of 2,412 reference notes had the right onset, pitch, string and fret, down from 698. On the reserved pickup pieces this count fell from 811 to 768. All four runs remain below the absolute release gates.

For a line played entirely on one known string, the CLI also accepts `--string 3` (1 is the highest string). This restricts the range to frets 0–24 and checks each proposed note against the waveform period. It cannot represent chords. Keep this option out of the mixed-string benchmark.

### Attack filtering on ringing strings

These Windows x64 runs use the same GuitarSet recordings, E Standard, All strings and the DSP detector. Each row compares [the previous detector](https://github.com/LongSeb/choralim/commit/5841050167785e6993160392e4ac74c6f9358c9e) with the detector that measures the rise in each partial across an attack. Exact tab F1 requires the correct onset, pitch, string and fret.

| Input and split | Extra notes | Missed notes | Pitch F1 | Exact tab F1 |
| --- | ---: | ---: | ---: | ---: |
| Microphone, development | 916 → 618 | 456 → 482 | 60.23% → 64.81% | 41.16% → 47.66% |
| Microphone, reserved | 1,182 → 869 | 1,045 → 1,070 | 55.11% → 58.06% | 26.97% → 28.25% |
| Pickup, development | 385 → 263 | 323 → 366 | 76.80% → 78.21% | 49.02% → 53.48% |
| Pickup, reserved | 489 → 322 | 740 → 817 | 73.12% → 73.69% | 33.59% → 35.02% |

The new filter removes more false notes than true ones. On the reserved takes, the number of fully correct notes fell from 669 to 653 on microphone input and from 768 to 758 on pickup input, out of 2,412 in each run. All four comparisons pass the regression tolerances and fall short of the release thresholds. We checked the reserved set during development, so release validation still needs fresh recordings with measured profiles.

The offline tests in [test_transcription.cpp](../test_transcription.cpp) cover an arpeggio with overlapping decays, an octave masked by a ringing string, a soft staccato note, a simultaneous octave and a triad. Real takes can stay outside Git and use the manifest below.

### Repeated notes over alternating bass

The [previous detector](https://github.com/LongSeb/choralim/commit/d8e6556e6c18550b1ebb85f5a65fe79597a32dc9) sometimes discarded a second pluck when it matched the first in volume. The new detector checks whether the upper string has distinct partials during a bass attack. It can also reconnect a fading note briefly hidden by a bass harmonic. The [CLI tests](test_cli.py) compare repeated and sustained upper notes against the same alternating bass.

| GuitarSet input and split | Extra notes | Missed notes | Pitch F1 | Exact tab F1 |
| --- | ---: | ---: | ---: | ---: |
| Microphone, development | 618 → 631 | 482 → 472 | 64.81% → 64.97% | 47.66% → 48.14% |
| Microphone, reserved | 869 → 876 | 1,070 → 1,054 | 58.06% → 58.46% | 28.25% → 28.15% |
| Pickup, development | 263 → 269 | 366 → 349 | 78.21% → 78.76% | 53.48% → 55.67% |
| Pickup, reserved | 322 → 325 | 817 → 788 | 73.69% → 74.48% | 35.02% → 35.08% |

On the 2,412 reserved notes, fully correct positions rose from 653 to 654 for microphone and from 758 to 765 for pickup. The extra microphone predictions lowered exact tab F1 slightly. All four runs pass the relative regression checks and fail the absolute release thresholds. The two inputs capture the same performances. We used the reserved recordings to check revisions, so these comparisons measure regression on known material.

### Wound-string identification and competing attacks

The DSP solver tests whether the measured overtone spacing fits a wound third string across several frets. The starting stiffness estimates came from the development split. A take needs at least six matching treble notes and evidence at different frets on two strings. The estimate exists only for that take. The solver keeps measured profiles intact. A separate filter checks for brief, drifting body resonances within 40 ms of a stronger attack.

These Windows x64 results compare [the previous build](https://github.com/LongSeb/choralim/commit/e70b525907b1dd213815d266b324824e5f1a7a50) with both changes. Fingering accuracy counts only matched pitches. Exact tab F1 also penalizes missing and extra notes. All runs still fail the absolute release gates.

| Input and split | Onset F1 | Pitch F1 | Fingering accuracy | Exact tab F1 |
| --- | ---: | ---: | ---: | ---: |
| Microphone, development | 76.85% → 77.05% | 64.97% → 65.70% | 74.10% → 80.96% | 48.14% → 53.19% |
| Pickup, development | 84.74% → 84.76% | 78.76% → 78.84% | 70.68% → 89.70% | 55.67% → 70.73% |
| Microphone, holdout | 73.27% → 73.03% | 58.46% → 59.13% | 48.16% → 67.35% | 28.15% → 39.83% |
| Pickup, holdout | 78.88% → 78.78% | 74.48% → 74.45% | 47.11% → 70.38% | 35.08% → 52.39% |
| Microphone, fresh | 77.20% → 77.16% | 64.36% → 64.97% | 44.31% → 69.33% | 28.52% → 45.04% |
| Pickup, fresh | 83.82% → 83.59% | 77.23% → 77.15% | 42.68% → 72.27% | 32.96% → 55.76% |
| Microphone, verification | 75.67% → 76.06% | 67.90% → 68.59% | 56.00% → 71.23% | 38.02% → 48.86% |
| Pickup, verification | 82.38% → 82.48% | 78.74% → 78.83% | 59.81% → 80.09% | 47.09% → 63.13% |

The holdout and fresh runs exposed timing regressions in the first resonance filter. The verification pieces were selected after the final filter change. They share players with development and contain 1,718 reference notes across 12 performances. The microphone run reduced extra notes from 714 to 673 while missed notes rose from 468 to 470. The pickup run reduced extra notes from 378 to 374 with 357 misses in both builds.

To reproduce the last two rows, prepare each input once, then run both CLI builds against the same suites.

```sh
python -B tests/bench/import_guitarset.py --source build/guitarset --split verification --recording mic --out build/mic-verification
python -B tests/bench/import_guitarset.py --source build/guitarset --split verification --recording pickup --out build/gs-verification
python -B tests/bench/eval_golden_wav.py --cli build/choralim-cli --suite build/mic-verification --json-out build/mic-verification.json
python -B tests/bench/eval_golden_wav.py --cli build/choralim-cli --suite build/gs-verification --json-out build/gs-verification.json
```

### Recurring acoustic resonances

The detector looks for a weak harmonic series that keeps appearing at the same pitch alongside plucks at several other pitches. It leaves lone attacks and ambiguous chord attacks alone. An earlier, more aggressive filter lost genuine notes and failed the onset regression check. The final version passed the relative checks on all five splits. The absolute release gates still fail.

To repeat the check, run the commands above for each of `development`, `holdout`, `fresh`, `verification` and `resonance`. Use the same preset and audio files with the CLI from `88caada` and the current build. Supply the earlier JSON to the current CLI evaluation via `--baseline`. Pool the match counts before computing F1.

| 56 performances, 9,078 reference notes | Extra pitches | Missed pitches | Exact position matches | Exact tab F1 |
| --- | ---: | ---: | ---: | ---: |
| Microphone, earlier | 3,403 | 3,288 | 4,085 | 44.72% |
| Microphone, current | 3,312 | 3,288 | 4,095 | 45.05% |
| Pickup mix, both builds | 1,570 | 2,458 | 5,193 | 60.15% |

The first four splits informed development. The additional `resonance` split uses twelve previously unscored takes from the same six players. It contributed 2,256 reference notes. On that split, the microphone run removed 21 extra pitches with the missed count unchanged at 905. Exact tab F1 reached 40.59% on microphone and 60.81% on pickup mix. These are uncalibrated DSP results. They do not predict performance on a specific calibrated guitar.

## Run a golden suite

```sh
python -B tests/bench/eval_golden_wav.py --cli build/choralim-cli --suite /path/to/suite --json-out build/results.json
```

`--suite` accepts a directory containing `suite.json` or a path to the manifest. `--model file.onnx` forwards the model to the CLI and fails the run if the CLI reports DSP fallback. The default per-case timeout is 600 seconds and can be set with `--timeout`.

### Manifest format

Save a UTF-8 JSON manifest such as this one. Relative file paths resolve from the manifest directory.

```json
{
  "format": "choralim-golden-suite",
  "version": 1,
  "name": "Calibrated electric guitar takes",
  "kind": "benchmark",
  "cases": [
    {
      "id": "strat-bridge-001",
      "audio": "audio/strat-bridge-001.wav",
      "profile": "profiles/strat-bridge.choralim-profile.json",
      "reference": "references/strat-bridge-001.json",
      "partition": "E6-SC-STRAT"
    }
  ]
}
```

- `kind` defaults to `benchmark`. Every benchmark case must use a saved guitar profile covering all six or seven strings, each with `calibrated` set to JSON `true`. Use `regression` for comparisons with preset or partly calibrated profiles. The generator uses `smoke`.
- Give each case a unique `id`, a mono RIFF/WAVE `audio` file at 44.1–192 kHz, and exactly one of `profile` or `preset`. Clips may run up to 10 minutes. Pin `audioSha256` when distributing the corpus so the evaluator can detect replacement or shortening even if the WAV header has been rewritten.
- Supply either a `reference` path or an inline `notes` array. Set `allowEmptyReference` to `true` for deliberate no-note clips, which can measure false positives. The suite still needs at least one reference note.
- Optional `partition` labels group metrics in the JSON report. Optional `referenceA4Hz` sets the reference MIDI-to-Hz conversion and defaults to 440 Hz.

### Reference format

```json
{
  "format": "choralim-golden-reference",
  "version": 1,
  "notes": [
    {"onsetSec": 0.200, "offsetSec": 0.780, "pitchHz": 82.40689, "stringNumber": 6, "fret": 0},
    {"onsetSec": 0.200, "offsetSec": 0.750, "midiPitch": 45, "centsDeviation": 0, "stringNumber": 5, "fret": 0}
  ]
}
```

Use times in seconds from the start of the WAV and one event per sounding string. Strings are numbered from the highest string (`1`), and fret numbers range from `0` (open) to `24`. Supply one of `pitchHz` or `midiPitch` with optional `centsDeviation`. Use `pitchHz` for directly measured frequencies. Offsets must be after their onsets and within the WAV.

### Scoring and exit codes

Counts are pooled across clips. Each match uses one reference and one estimate from the same clip. Onset and pitch each use a maximum-cardinality assignment. Among equally large pitch assignments, the evaluator picks one with the most exact string and fret matches so shuffled unison notes score consistently. Only the CLI's primary string and fret count. Offsets are checked for validity. Onset F1 within 25 ms is reported for context.

| Metric | Matching rule | Hard gate | Allowed drop vs. baseline |
| --- | --- | ---: | ---: |
| Onset F1 | Within 50 ms | 95% | 0.3 pp |
| Pitch F1 | Within 50 ms and 50 cents | 96% | 0.3 pp |
| String and fret accuracy | Exact pair among pitch matches | 92% | 0.5 pp |

Misses and extra notes reduce F1. String and fret accuracy is undefined without pitch matches and fails its gate. These three metrics implement the M1.3 accuracy checks within the broader [QA and release plan](../../docs/qa/QA_AND_RELEASE_PLAN.md).

For a player's view of the result, `exactNoteRecall` counts correct pitch, string and fret matches divided by **all reference notes**, including missed notes. `exactNotePrecision` divides the same count by **all notes written into the tab**. Their harmonic mean is `exactNoteF1`. For example, writing four positions for each of two plucks with one correct position per pluck yields 100% exact recall, 25% exact precision and 40% exact F1.

`exactNoteWithReleaseF1` also requires the note to end within 50 ms or 20% of the reference duration, whichever is larger. A held bass note cut short by a melody attack loses credit here even if the pitch and fret are right. `releaseAccuracy`, `earlyReleases` and `lateReleases` use the same onset and pitch pairs. These metrics check transcription before PDF quantization.

`extraNotes` and `missedNotes` count unmatched predictions and references after one-to-one onset and pitch matching. A wrong pitch can contribute to both counts. `alternateMatches` counts pitch matches where the correct position appears among the suggested alternatives. These diagnostics leave the three gates unchanged.

`highConfidencePositionAccuracy` measures how often the primary fingering is correct among matched pitches that meet the editor's 85% confidence threshold. The report includes the numerator and denominator so a small sample is visible. Estimates without confidence stay in the main scores and are excluded from this diagnostic.

`positionBrierScore` is the mean squared difference between the reported confidence and whether the primary fingering was correct, over all pitch matches with confidence. Lower is better. The M1.3 baseline used a posterior temperature of 3.75 for uncalibrated DSP. The recording preview uses 4.5 to account for the stronger preference for keeping the same hand position across rapid repeats. Temperature changes the reported uncertainty without changing the primary Viterbi path. Calibrated profiles and neural inference retain their own scoring defaults.

To check for regressions, pass `--baseline` with a prior `--json-out` report on the same suite. The fingerprint covers case IDs, partitions, audio, scored reference values, and tunings. The default drop limits are percentage points and apply to pooled metrics. Override them with `--max-onset-drop`, `--max-pitch-drop`, or `--max-position-drop`. The hard gates apply on every complete run. A baseline with zero pitch matches has no string and fret accuracy to compare.

| Code | Meaning |
| --- | --- |
| `0` | All gates and requested regression checks passed |
| `1` | At least one gate or regression check failed |
| `2` | Invalid or unavailable suite, WAV, baseline, CLI path, or model file |
| `3` | A CLI invocation failed, timed out, or returned invalid output |

An incomplete run produces no aggregate scores or gate verdicts. With `--json-out`, per-case results and the error remain available. Check `suite.kind`, `suite.fullyCalibrated`, and the run verdict when consuming a benchmark report.

## Microphone stress tests

After importing the development microphone suite and building an ONNX-enabled
CLI as described in the [model notes](../../models/README.md), run

```powershell
python -B tests/bench/mic_stress_test.py
python -B tests/bench/mic_stress.py --cli build/studio-ml/choralim-cli.exe --model models/standard.onnx --source build/mic-dev --out build/mic-stress --seed 20261213
```

The source can also be a local suite of Choralim floating-point WAV exports
with per-take calibration profiles and reference notes. Keep profiles available
at their source paths when replaying the generated suites.

The stress tool generates five variations of the same takes under the ignored
build directory. It measures quieter input, microphone EQ, room reflections,
ambient noise and their combined effect against the original note labels.
Use `summary.json` to compare extra and missed notes, pitch F1 and exact tab F1.
These simulated conditions are development checks. Keep independent recordings
for validation and keep their audio out of Git.
