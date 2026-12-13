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

## Check real acoustic pickup recordings

Use [GuitarSet 1.1.0](https://zenodo.org/records/3371780) by Qingyang Xi, Rachel M. Bittner, Johan Pauwels, Xuzhou Ye and Juan P. Bello (CC BY 4.0). Save `annotation.zip` and `audio_mono-pickup_mix.zip` in `build/guitarset`. Both archives stay local. The importer pairs the original mono WAVs with converted JAMS notes, reverses the low-to-high pickup channel numbers, retains fractional MIDI pitch and rounds to the nearest semitone for fret labels.

```sh
python -B tests/bench/import_guitarset.py --source build/guitarset --out build/gs-dev
python -B tests/bench/import_guitarset.py --source build/guitarset --split holdout --out build/gs-holdout
python -B tests/bench/eval_golden_wav.py --cli build/choralim-cli --suite build/gs-dev --json-out build/gs-dev.json
```

Each split contains a solo and accompaniment from each of six players. Use the development set to diagnose failures. Reserve the second set of pieces for checking changes after tuning. Both use E Standard without a measured instrument profile, so they cannot establish calibrated electric DI accuracy. The same numerical gates apply and can return exit code 1. Per-case `rejectedCandidates` counts proposed pitches that could not share a legal fingering. Missed reference notes still reduce recall.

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

For a player's view of the result, `exactNoteRecall` counts correct pitch, string and fret matches divided by **all reference notes**, including missed notes. Pitch precision and recall show how often added notes are correct and how much of the performance was recovered. `alternateMatches` counts pitch matches where the correct position appears among the suggested alternatives. These diagnostics leave the three gates unchanged.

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
