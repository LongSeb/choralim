# Choralim standard tuning preview

The standalone app uses [standard.onnx](standard.onnx) on the analysis worker when
built with `CHORALIM_ENABLE_ONNX=ON` and the model is installed. Select **All strings**,
six strings, E standard and A4 = 440 Hz. The app keeps the existing DSP route for
other tunings, seven strings, single-string recording and builds without the model.
An explicitly requested model in the CLI rejects incompatible tunings.

The model reads 160 frames of the native 288-bin VQT at 16 ms per frame. A local
network and a wider network predict onset and sustain logits, weighted 65% and 35%.
The wider network also predicts string logits for each pitch from E2 to E6.
A third network reads the spectrum and its change over 48 ms. It contributes
35% of the final note and string logits. A 0.15 logit offset on the onset
channel compensates for its more conservative attack estimates. Training
includes tempo, timbre, tuning and background noise variations.
Adjacent chunks share 32 frames of context on each side. One onset detector runs
after stitching. Each note has a distribution over playable positions. The solver
chooses the path and retains alternatives. On clear calibrated lines and isolated
notes, a second DSP pass can preserve measured pitches and fingerings when attacks agree.
On calibrated lines, if at least four attacks and three quarters of the model's
notes agree with the measured pitches, the solver can retain those measurements
despite an isolated dropout. A close second voice still requires a separate
attack check before treating it as a ringing partial.

When the standard model supplies the notes and no string has been calibrated,
the solver uses the model's fingering probabilities and the cost of moving the
fretting hand. It ignores the preset's estimates of string stiffness and tone.
Those estimates vary between guitars even at the same tuning. Measured profiles
and the separate DSP path retain their acoustic evidence.

## Evaluation

Scores use the [one-to-one evaluator](../tests/bench/README.md) at 50 ms.
Exact tab F1 requires matching onset, pitch, string and fret, and penalizes extra
and missed notes. The test uses uncalibrated E-standard profiles. Audio sources
are paired views of each performance. Pickup audio is a hex pickup mix.
“Before” is the DSP-only engine. “After” is the neural preview before the
release timing changes below.

| Set | Input | Pitch F1 before | Pitch F1 after | Exact tab F1 before | Exact tab F1 after |
| --- | --- | ---: | ---: | ---: | ---: |
| Existing 56 performances, 9,078 notes | Mic | 63.70% | 88.28% | 45.05% | 85.58% |
| Existing 56 performances | Pickup | 76.67% | 88.72% | 60.15% | 87.04% |
| Additional 48 performances, 7,233 notes | Mic | 71.30% | 92.96% | 52.03% | 86.78% |
| Additional 48 performances | Pickup | 80.92% | 93.11% | 63.69% | 88.01% |

Across 104 performances (16,311 reference notes per input), changing how the
solver treats uncalibrated profiles raised microphone exact tab F1 from 84.91%
to 86.11% and pickup F1 from 85.86% to 87.47%. The weights stayed fixed.
The microphone runs placed 13,715 notes correctly, up from 13,523. Exact
matches increased on 58 takes, held on 30 and fell on 16. The pickup runs
placed 14,000 correctly, up from 13,743. Exact matches increased on 65
takes, held on 30 and fell on 9.

The change left detection unchanged. On microphone recordings there were
1,150 extra notes and 1,919 missed notes. On the development subset with
simulated EQ, noise and reflections, exact tab F1 rose from 75.98% to 79.55%.
See the [stress procedure](../tests/bench/README.md#microphone-stress-tests).

The first set includes development examples used to choose the checkpoints and
onset threshold. The second contains the remaining 24 pieces from player 05,
both accompaniment and solo. No performances from this player contributed to
weight training. The six previously reserved pieces from this player remain in
the first set. Recordings share a dataset, recording setup and repertoire.
These results do not establish accuracy on other instruments, rooms or techniques.
The project's full release thresholds have not been met.

### Note length and string choice

The decoder now weights up to 192 ms of string evidence by sustain strength.
It uses a two-frame minimum for notes and compensates for half the sustain
class bias used in training. This keeps the same ONNX weights and pass count.

These comparisons use the **same 12 development performances** in three
conditions, with 1,495 reference notes per condition and Windows DirectML.
The final pair of columns also requires the release to fall within 50 ms or
20% of the reference duration, whichever is larger.

| Input | Exact tab before | Exact tab after | With release before | With release after |
| --- | ---: | ---: | ---: | ---: |
| Microphone | 86.13% | 85.99% | 73.97% | 74.59% |
| Pickup mix | 87.48% | 87.82% | 76.61% | 77.36% |
| Microphone with simulated room, EQ and noise | 79.55% | 80.06% | 64.45% | 65.18% |

Onset and pitch F1 were unchanged. Clean microphone takes lost two correct
fingerings. Release timing improved across the three conditions. These
development scores exclude technique recognition and print quantization.

### Repeated strums

On the same development recordings, the compact decoder recovered four
microphone notes and three pickup notes with the correct pitch, string and
fret. Extra-note counts stayed at 123 and 119. The combined room test was
unchanged. The decoder splits a recent ringing note only when two distinct
attacks support a sweep in the same direction, the fundamental gets louder
and the sustain continues. A weak peak cannot start a new pitch or serve
as evidence for another split.

### Fingering across repeats

Before solving the standard model's fingerings, Choralim compares attacks
of the same pitch within 30 seconds on either side. Each attack keeps at
least half of its own evidence. A string with less than 4% support from
that attack cannot gain support from repeats. When two strongly identified
fretted neighbours establish a hand position, a compatible melody note keeps
its original evidence. This lets a player move from B-string fret 9 to
G-string fret 13 without a previous phrase pulling the note back to fret 9.

These Windows DirectML results combine both changes above with the packaged
weights. The baseline is commit `0b285da`. Each condition uses the same 12
development performances and 1,495 reference notes. The position column
counts only notes that already matched in pitch and onset.

| Input | Exact tab F1 before | Exact tab F1 after | Correct positions after | Extra pitches | Missed pitches |
| --- | ---: | ---: | ---: | ---: | ---: |
| Pickup mix | 87.82% | 89.03% | 1,303 of 1,313 | 119 | 182 |
| Microphone | 85.99% | 87.04% | 1,269 of 1,298 | 123 | 197 |
| Microphone with room, EQ and noise | 80.06% | 81.59% | 1,119 of 1,155 | 93 | 340 |

None of the 36 cases gained extra pitches or lost exact tab F1. The pickup
mix comes from GuitarSet's hexaphonic recordings. These development results
do not measure an electric guitar through a single DI input.

## Reproduction

Use [GuitarSet 1.1.0](https://zenodo.org/records/3371780) by Qingyang Xi, Rachel
M. Bittner, Johan Pauwels, Xuzhou Ye and Juan P. Bello, under
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Place annotation.zip,
audio_mono-mic.zip and audio_mono-pickup_mix.zip under build/guitarset. The training
pipeline converts WAVs to 48 kHz mono VQT frames and JAMS annotations to onset,
sustain and string labels. The model contains trained parameters. The recordings
and extracted data stay local.

Use a Release build with ONNX disabled for the native feature extractor.
The following commands assume the MSVC x64 developer prompt and the repository
root. Training used Python 3.10, NumPy 2.2.6, SciPy, PyTorch 2.8.0 with CUDA
12.8, ONNX 1.23.2 and ONNX Runtime 1.23.2 for export verification.
The native application uses ONNX Runtime 1.24.4.

```powershell
cmake --preset windows-x64-release -DCHORALIM_ENABLE_ONNX=OFF
cmake --build build/windows-x64-release --target choralim-core
cl /std:c++20 /O2 /EHsc /MD /Icore/libchoralim-core/include tools/ml/features.cpp build/windows-x64-release/core/libchoralim-core/choralim-core.lib /Fobuild/features.obj /Febuild/features.exe
python tools/ml/prepare.py build/guitarset build/features build/features.exe
python tools/ml/train.py build/features build/local
python tools/ml/train.py build/features build/wide --wide
python tools/ml/train.py build/features build/robust --robust
python tools/ml/export.py build/local/notes-5000.pt build/wide/notes-8500.pt build/standard.onnx build/robust/notes-14000.pt
```

Training uses 256 performances from players 00 through 04, with both audio
sources for each performance. The [reserved splits](../tests/bench/import_guitarset.py)
and all remaining pieces by player 05 are excluded. Start with an empty feature
cache if the feature extractor or split definitions change. Training is stochastic.
The preview model SHA-256 is `0e0a78abf0867581cf3786297c20b3f1a137857e5af69cede6ec85460b691b82`.

To run the packaged model, configure an ONNX-enabled build and
use the same CLI as for the baseline, adding `--model models/standard.onnx`.

```powershell
cmake -S . -B build/studio-ml -G Ninja -DCMAKE_BUILD_TYPE=Release -DCHORALIM_ENABLE_ONNX=ON -DCHORALIM_BUILD_PLUGIN=OFF
cmake --build build/studio-ml --target Choralim choralim-cli choralim-core-tests
python tests/bench/import_guitarset.py --source build/guitarset --out build/mic-dev --split development --recording mic
python tests/bench/eval_golden_wav.py --cli build/studio-ml/choralim-cli.exe --suite build/mic-dev --model models/standard.onnx --json-out build/standard-dev.json
```

Use the same import command with --split unseen and a fresh output directory for the 48 additional performances.
The evaluator returns exit code 1 when an absolute accuracy gate fails. Keep the
JSON results for comparisons. Evaluation does not require a GPU.

## Experimental microphone training

The following experiment uses the original training microphones and their
existing labels. It makes a second recording of each example in a simulated
room with a randomized low cut, early reflections, diffuse tail, colored noise
and mains hum. The direct sound stays at sample zero. The extractor uses the
same VQT as the desktop app. Keep this cache separate from the original.

```powershell
python tools/ml/rooms.py build/guitarset/audio_mono-mic.zip build/features build/features.exe build/rooms
python tools/ml/train.py build/features build/room-local --rooms build/rooms --resume build/local/notes-5000.pt
python tools/ml/train.py build/features build/room-wide --rooms build/rooms --wide --resume build/wide/notes-8500.pt
python tools/ml/train.py build/features build/room-robust --rooms build/rooms --robust --resume build/robust/notes-14000.pt
python tools/ml/export.py build/room-local/notes-4000.pt build/room-wide/notes-4000.pt build/candidate.onnx build/room-robust/notes-4000.pt
```

Each network trains for 4,000 more steps using 512 original recordings and
256 simulated rooms. On the combined room stress test with the revised solver,
the candidate reduced missed notes from 340 to 280 but raised extra notes from
93 to 137. Exact tab F1 fell from 79.55% to 76.92%. The desktop preview keeps
the original weights.

### Paired room training

[Paired fine-tuning](../tools/ml/distill_rooms.py) uses a clean microphone
recording as a reference for its simulated room version. It freezes batch
normalization statistics and checks that both versions have the same
training labels and frame boundaries. Use the two caches from the preceding
example and a separate output directory on a CUDA machine.

```powershell
python tools/ml/distill_rooms.py build/features build/rooms build/paired --local-only --local build/local/notes-5000.pt
python tools/ml/export.py build/paired/local.pt build/wide/notes-8500.pt build/paired.onnx build/robust/notes-14000.pt
python -m unittest discover -s tools/ml -p test_distill_rooms.py
```

The local-only run trains onset and sustain for 3,000 steps. Export reuses
both original networks that predict strings. Their logits stay fixed for
identical input frames, but a different note boundary can still change the
string selected by the solver.

This comparison used the repeated-strum decoder before the fingering change
above. Both columns use Windows DirectML and the same 12 development
performances per condition. Each row has 1,495 reference notes. The last
two columns count pitch errors.

| Input | Exact tab F1, original weights | Exact tab F1, local-only | Missed, original → local-only | Extra, original → local-only |
| --- | ---: | ---: | ---: | ---: |
| Pickup mix | 87.94% | 87.95% | 182 → 183 | 119 → 122 |
| Microphone | 86.15% | 86.17% | 197 → 197 | 123 → 122 |
| Ambient noise | 83.82% | 84.31% | 276 → 265 | 92 → 98 |
| Room reverb | 82.56% | 82.54% | 244 → 239 | 132 → 130 |
| Combined room, EQ and noise | 80.06% | 80.61% | 340 → 322 | 93 → 96 |

The candidate recovered 16 more exact positions in the combined room test.
Three of the 12 takes scored lower, and clean pickup recordings gained three
extra notes.

With the repeat fingering change enabled, the same candidate scored 89.04%
on the pickup mix, 87.20% on the microphone and 81.77% in the combined room
test. The room test gained 11 exact positions over the original weights with
the same decoder. On pickups the candidate still added three extra pitches
and missed one more. The packaged model retains the original weights.

## Backing track separation

The standalone ONNX build ships [guitar.onnx](guitar.onnx), a guitar-output export of the six-source [HTDemucs model](https://github.com/facebookresearch/demucs) from Meta, with the [upstream MIT notice](DEMUCS-LICENSE.txt). It is separate from Choralim's standard tuning model. The DAW insert does not load it. No network access is needed during separation.

The worker resamples to stereo 44.1 kHz and evaluates overlapping 7.8 second windows with 25% overlap. A waveform branch and a complex spectral branch reconstruct the guitar estimate. The worker blends the windows and restores the source length at 48 kHz. Measured peak memory for the separator on Apple silicon was about 2.8 GB. Mono input is duplicated. Stereo separation can suppress more accompaniment. Other guitars and some vocals may remain.

**Lead + backing** tracks one pitch at a time across the isolated signal, using harmonic agreement, continuity, waveform changes at repeated picks and sustained vibrato. Nearby hand observations can reduce the score of implausible octave choices, then guide the fretboard solver. **Guitar + backing** uses the polyphonic transcription path on the same guitar estimate. The two detectors never contribute events to the same pass.

To reproduce the export, use Python 3.12 and the upstream [checkpoint](https://dl.fbaipublicfiles.com/demucs/hybrid_transformer/5c90dfd2-34c22ccb.th). The [export script](../tools/separation/export.py) checks its SHA-256 before loading, stores exactly representable half-precision weights compactly and compares both ONNX outputs with PyTorch.

```sh
python3 -m pip install torch==2.7.1 torchaudio==2.7.1 demucs==4.0.1 numpy onnx onnxruntime
python3 tools/separation/export.py 5c90dfd2-34c22ccb.th guitar.onnx
choralim-cli transcribe --input mix.wav --isolate models/guitar.onnx --part lead --preset drop-c
```

The shipped export has SHA-256 `36163b277a1b62eb3faa2983ede6e652d9364aa017835b8c8a99e14a88af686d`. Export tool versions can change serialization. Use `-DCHORALIM_TEST_GUITAR_ISOLATION=ON` in an ONNX-enabled test build for the multi-window pluck test. The CLI accepts stereo WAVs with `--isolate`. For a pre-separated mono stem, omit `--isolate` and keep `--part lead`.
