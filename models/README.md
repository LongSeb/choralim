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

## Evaluation

Scores use the [one-to-one evaluator](../tests/bench/README.md) at 50 ms.
Exact tab F1 requires matching onset, pitch, string and fret, and penalizes extra
and missed notes. The test uses uncalibrated E-standard profiles. Audio sources
are paired views of each performance. Pickup audio is a hex pickup mix.
“Before” is the DSP-only engine. “After” is the current neural preview.

| Set | Input | Pitch F1 before | Pitch F1 after | Exact tab F1 before | Exact tab F1 after |
| --- | --- | ---: | ---: | ---: | ---: |
| Existing 56 performances, 9,078 notes | Mic | 63.70% | 88.28% | 45.05% | 84.59% |
| Existing 56 performances | Pickup | 76.67% | 88.72% | 60.15% | 85.86% |
| Additional 48 performances, 7,233 notes | Mic | 71.30% | 92.96% | 52.03% | 85.30% |
| Additional 48 performances | Pickup | 80.92% | 93.11% | 63.69% | 85.86% |

Pooling all 104 microphone performances (16,311 reference notes), the first
neural preview matched 13,322 exact positions and the current one matched
13,523. Extra notes fell from 1,270 to 1,150 and missed notes from 2,000
to 1,919. Exact tab F1 rose from 83.54% to 84.91%. On the development
subset with simulated microphone EQ, noise and reflections, exact tab F1
rose from 73.26% to 75.98%. See the [stress procedure](../tests/bench/README.md#microphone-stress-tests).

The first set includes development examples used to choose the checkpoints and
onset threshold. The second contains the remaining 24 pieces from player 05,
both accompaniment and solo. No performances from this player contributed to
weight training. The six previously reserved pieces from this player remain in
the first set. Recordings share a dataset, recording setup and repertoire.
These results do not establish accuracy on other instruments, rooms or techniques.
The project's full release thresholds have not been met.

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
