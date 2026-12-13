# Offline Monitor Latency Measurement

`monitor_latency.py` estimates end-to-end monitor delay from a short, bounded (<= 30 s) stereo 16-bit or 24-bit signed PCM WAV containing:

- **Direct reference** (default: Left channel) — split directly from the probe source before the system under test.
- **Monitor return** (default: Right channel) — captured simultaneously on the **same recorder clock** from the monitor output.

The tool uses only the Python standard library and performs no live audio recording or playback.

## Workflow

### 1. Generate a quiet known probe WAV

```sh
python -B tests/bench/monitor_latency.py generate --out build/latency/probe.wav
```

By default this writes a 48 kHz, 16-bit dual-mono stereo PCM WAV containing 10 short (6 ms) band-limited log-chirp bursts (`400–4800 Hz`) spaced 250 ms apart at `-24 dBFS` peak (capped at `-6 dBFS` for safety). Keep generated files under `build/` and out of Git.

### 2. Record a simultaneous stereo capture

Use an external recorder or DAW on a single audio clock to record:
- Channel 1 (Left): direct reference split
- Channel 2 (Right): simultaneous monitor return from Choralim / your interface / hosted plugin chain

Export a short (<= 30 s) stereo 16-bit or 24-bit uncompressed PCM WAV.

### 3. Measure delay and acceptance

```sh
python -B tests/bench/monitor_latency.py measure build/latency/capture.wav --expected-probes 10 --json-out build/latency/report.json
```

Useful options:
- `--ref-channel left|right` — select which stereo channel holds the direct reference (default `left`).
- `--max-delay-ms` — upper lag search bound in ms (default `100`, enough to capture higher-latency baselines such as ~64 ms).
- `--min-correlation` — minimum normalized correlation `|r|` per probe (default `0.45`).
- `--expected-probes` / `--probe-interval-ms` — catch dropped leading, trailing, or mid-take probes.
- `--accept-ms` — latency threshold for exit code `0` (default `5.0`; pass `2.5` for the strict gate).

## Hardware Loopback vs. Acoustic Distance

- **Hardware loopback (preferred for interface/software latency):** Split the probe electrically into Recorder Ch 1 (reference) and the device under test, then patch the monitor/headphone output directly into Recorder Ch 2 (line input, padded if needed). This isolates converter, buffer, driver, and DSP/host delay with no air-path flight time or room reflections.
- **Acoustic measurement (speaker to microphone):** Sound travels in air at roughly `343 m/s` at 20 °C — about **2.92 ms per meter** (**0.89 ms per foot**). A microphone placed 1.0 m from a studio monitor adds ~2.92 ms of acoustic propagation delay on top of electronic latency, and room reflections can smear transients or reduce correlation. Place the mic close (avoiding clipping), record the physical distance, and account for air propagation separately. The script always reports total measured arrival delay and does not subtract assumed distances.

## Avoiding Feedback Loops

- **Disable input monitoring** on the recording channels (both software monitoring in the DAW and hardware direct monitoring on the recorder) before connecting cables.
- **Never route the recorder's return channel** back into the system input or into live speakers.
- **Start with monitor and preamp trims all the way down.** Use the quiet `-24 dBFS` probe, verify clean routing on meters first, and bring return gain up gently (target `-18` to `-12 dBFS` peaks).
- For acoustic measurements, keep the measurement mic muted in every monitor bus.

## Reading Results and Reliability Flags

The report prints **median** and **p95** delay across valid probes and checks both against the **2.5 ms** (tight/low-buffer) and **5.0 ms** (standard monitor) limits:

- **Inverted return polarity** (`polarity=inverted`): handled automatically via `|r|` peak detection and reported as a diagnostic note without failing acceptance.
- **Duplicated `L=R` channels**: identical or scaled zero-lag stereo copies (including running `measure` directly on the generated stereo probe WAV) are rejected as a false 0 ms loopback (`reliable=NO`, exit `1`).
- **Poor correlation / missing return / zero-run dropouts / missing probes / negative delay**: any of these marks `reliable=NO` and fails both `2.5 ms` and `5.0 ms` acceptance so dropped probes cannot produce an optimistic pass. Negative delays usually mean Left and Right channels are swapped (`--ref-channel right`).

Exit codes:
- `0` — reliable measurement and both `median` and `p95` are within `--accept-ms`.
- `1` — measurement unreliable (dropouts, missing probes, poor correlation, swapped channels) or latency exceeds `--accept-ms`.
- `2` — invalid arguments or unsupported/unbounded WAV file.

## No Performance Promises

Measured monitor latency depends on the specific audio interface, driver (ASIO, WASAPI Exclusive, CoreAudio), buffer size, sample rate, hosted third-party plugins, and cabling. Synthetic fixture tests and single-rig measurements verify this measurement script and one tested setup only; they do not promise or guarantee a latency figure on other hardware or configurations.

## Running Unit Tests

```sh
python -B tests/bench/test_monitor_latency.py
```
