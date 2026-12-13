#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Reproducible acoustic microphone stress check for choralim-cli.

Generates deterministic, fixed-seed acoustic degradations (room reflections,
microphone coloration EQ, low ambient noise + mains hum, conservative gain,
and a combined untreated-room chain) from a local development suite such as
``build/mic-dev`` into an isolated output directory such as ``build/mic-stress``,
then compares ``choralim-cli`` on clean vs. stressed audio using the canonical
one-to-one scorer in ``eval_golden_wav.py``.

Uses only the Python 3.10+ standard library. Leaves the source suite untouched.
"""
from __future__ import annotations

import argparse
from array import array
import hashlib
import json
import math
from pathlib import Path
import random
import statistics
import sys
import time
import wave

import eval_golden_wav as bench

STRESS_REPORT_FORMAT = "choralim-mic-stress-report"
STRESS_REPORT_VERSION = 1
DEFAULT_SEED = 20261213
PEAK_CEILING = 0.98
DEFAULT_SCENARIOS = (
    "room-reverb",
    "mic-eq",
    "ambient-noise",
    "quiet-gain",
    "combined-room-mic",
)


def derived_seed(base_seed: int, scenario: str, case_id: str, salt: str = "") -> int:
    """Return a deterministic 64-bit seed independent of case ordering."""
    payload = f"{base_seed}:{scenario}:{case_id}:{salt}".encode("utf-8")
    return int.from_bytes(hashlib.sha256(payload).digest()[:8], "little")


def read_mono_wav(path: Path) -> tuple[int, list[float]]:
    """Decode the same mono PCM and floating-point files as the evaluator."""
    layout = bench.validate_wav(path, allow_silence=True)
    with path.open("rb") as stream:
        stream.seek(layout.start)
        raw = stream.read(layout.size)
    width = layout.sample_bytes
    if width == 1:
        samples = [(value - 128) / 128 for value in raw]
    elif width == 3:
        samples = [int.from_bytes(raw[i:i + 3], "little", signed=True) / 8388608
                   for i in range(0, len(raw), 3)]
    else:
        pcm = array("f" if layout.tag == 3 else "h" if width == 2 else "i")
        pcm.frombytes(raw)
        if sys.byteorder != "little":
            pcm.byteswap()
        scale = 1.0 / (1 << (8 * width - 1))
        samples = pcm.tolist() if layout.tag == 3 else [v * scale for v in pcm]
    return layout.rate, samples


def write_mono_wav(path: Path, rate: int, samples: list[float], rng: random.Random) -> dict[str, float]:
    """Quantize normalized samples to 16-bit mono PCM with TPDF dither and peak ceiling."""
    peak = max((abs(s) for s in samples), default=0.0)
    ceiling_gain = 1.0
    if peak > PEAK_CEILING:
        ceiling_gain = PEAK_CEILING / peak

    pcm = array("h")
    scale = 32767.0 * ceiling_gain
    rnd = rng.random
    sum_sq = 0.0
    out_peak = 0.0
    for s in samples:
        scaled = s * ceiling_gain
        a = abs(scaled)
        if a > out_peak:
            out_peak = a
        sum_sq += scaled * scaled
        dither = (rnd() - rnd()) / 32768.0
        q = int(round((scaled + dither) * 32767.0))
        if q > 32767:
            q = 32767
        elif q < -32768:
            q = -32768
        pcm.append(q)

    if sys.byteorder != "little":
        pcm.byteswap()
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as stream:
        stream.setparams((1, 2, rate, 0, "NONE", ""))
        stream.writeframes(pcm.tobytes())

    rms = math.sqrt(sum_sq / len(samples)) if samples else 0.0
    return {
        "rmsDbfs": round(20.0 * math.log10(max(rms, 1e-12)), 2),
        "peakDbfs": round(20.0 * math.log10(max(out_peak, 1e-12)), 2),
        "ceilingGainDb": round(20.0 * math.log10(ceiling_gain), 2),
    }


def signal_rms(samples: list[float]) -> float:
    if not samples:
        return 0.0
    return math.sqrt(sum(s * s for s in samples) / len(samples))


def match_rms(source: list[float], processed: list[float]) -> list[float]:
    src_rms = signal_rms(source)
    dst_rms = signal_rms(processed)
    if src_rms <= 1e-12 or dst_rms <= 1e-12:
        return list(processed)
    gain = src_rms / dst_rms
    return [s * gain for s in processed]


# --- Audio EQ Cookbook biquads (Direct Form I, float64) ---


def biquad_highpass(rate: int, freq: float, q: float = 0.70710678) -> tuple[float, float, float, float, float]:
    w0 = math.tau * freq / rate
    cos_w0 = math.cos(w0)
    alpha = math.sin(w0) / (2.0 * q)
    a0 = 1.0 + alpha
    b0 = (1.0 + cos_w0) * 0.5 / a0
    b1 = -(1.0 + cos_w0) / a0
    b2 = (1.0 + cos_w0) * 0.5 / a0
    a1 = (-2.0 * cos_w0) / a0
    a2 = (1.0 - alpha) / a0
    return b0, b1, b2, a1, a2


def biquad_peaking(rate: int, freq: float, gain_db: float, q: float) -> tuple[float, float, float, float, float]:
    a_amp = 10.0 ** (gain_db / 40.0)
    w0 = math.tau * freq / rate
    cos_w0 = math.cos(w0)
    alpha = math.sin(w0) / (2.0 * q)
    a0 = 1.0 + alpha / a_amp
    b0 = (1.0 + alpha * a_amp) / a0
    b1 = (-2.0 * cos_w0) / a0
    b2 = (1.0 - alpha * a_amp) / a0
    a1 = (-2.0 * cos_w0) / a0
    a2 = (1.0 - alpha / a_amp) / a0
    return b0, b1, b2, a1, a2


def biquad_highshelf(rate: int, freq: float, gain_db: float, slope: float = 0.8) -> tuple[float, float, float, float, float]:
    a_amp = 10.0 ** (gain_db / 40.0)
    w0 = math.tau * freq / rate
    cos_w0 = math.cos(w0)
    sin_w0 = math.sin(w0)
    alpha = sin_w0 * 0.5 * math.sqrt((a_amp + 1.0 / a_amp) * (1.0 / slope - 1.0) + 2.0)
    two_sqrt_a_alpha = 2.0 * math.sqrt(a_amp) * alpha
    a0 = (a_amp + 1.0) - (a_amp - 1.0) * cos_w0 + two_sqrt_a_alpha
    b0 = a_amp * ((a_amp + 1.0) + (a_amp - 1.0) * cos_w0 + two_sqrt_a_alpha) / a0
    b1 = -2.0 * a_amp * ((a_amp - 1.0) + (a_amp + 1.0) * cos_w0) / a0
    b2 = a_amp * ((a_amp + 1.0) + (a_amp - 1.0) * cos_w0 - two_sqrt_a_alpha) / a0
    a1 = 2.0 * ((a_amp - 1.0) - (a_amp + 1.0) * cos_w0) / a0
    a2 = ((a_amp + 1.0) - (a_amp - 1.0) * cos_w0 - two_sqrt_a_alpha) / a0
    return b0, b1, b2, a1, a2


def apply_biquad(samples: list[float], coeffs: tuple[float, float, float, float, float]) -> list[float]:
    b0, b1, b2, a1, a2 = coeffs
    x1 = x2 = y1 = y2 = 0.0
    out = [0.0] * len(samples)
    for i, x0 in enumerate(samples):
        y0 = b0 * x0 + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2
        x2, x1 = x1, x0
        y2, y1 = y1, y0
        out[i] = y0
    return out


def apply_one_pole_lowpass(samples: list[float], rate: int, cutoff_hz: float) -> list[float]:
    alpha = 1.0 - math.exp(-math.tau * cutoff_hz / rate)
    one_minus = 1.0 - alpha
    y = 0.0
    out = [0.0] * len(samples)
    for i, x in enumerate(samples):
        y = alpha * x + one_minus * y
        out[i] = y
    return out


# --- Physical microphone & room transformations ---


def apply_mic_eq(samples: list[float], rate: int) -> list[float]:
    """Simulate an off-axis dynamic / close-soundhole budget mic coloration."""
    chain = (
        biquad_highpass(rate, 110.0, 0.70710678),
        biquad_peaking(rate, 210.0, +4.5, 1.4),
        biquad_peaking(rate, 900.0, -4.0, 1.2),
        biquad_peaking(rate, 3800.0, +4.5, 1.5),
        biquad_highshelf(rate, 6500.0, -5.0, 0.8),
    )
    y = samples
    for coeffs in chain:
        y = apply_biquad(y, coeffs)
    return match_rms(samples, y)


def apply_room_reverb(
    samples: list[float],
    rate: int,
    rt60_sec: float = 0.40,
    early_scale: float = 1.0,
    late_mix: float = 0.28,
) -> list[float]:
    """Direct path (0 ms delay) + 6 wall-damped early reflections + Schroeder late tail."""
    n = len(samples)
    # 1. Wall-absorbed early reflections (direct sound stays at t=0 for exact onset alignment).
    damped = apply_one_pole_lowpass(samples, rate, 4500.0)
    taps = (
        (int(round(0.0073 * rate)), +0.34 * early_scale),
        (int(round(0.0121 * rate)), -0.27 * early_scale),
        (int(round(0.0179 * rate)), +0.22 * early_scale),
        (int(round(0.0234 * rate)), -0.18 * early_scale),
        (int(round(0.0308 * rate)), +0.14 * early_scale),
        (int(round(0.0382 * rate)), -0.11 * early_scale),
    )
    wet_early = [0.0] * n
    for delay, gain in taps:
        if delay >= n:
            continue
        for i in range(delay, n):
            wet_early[i] += gain * damped[i - delay]

    # 2. Four parallel damped feedback comb filters for diffuse room decay.
    comb_delays_ms = (29.7, 37.1, 41.9, 46.3)
    damp = 0.35
    one_minus_damp = 1.0 - damp
    late_sum = [0.0] * n
    for delay_ms in comb_delays_ms:
        delay = max(1, int(round(delay_ms * 0.001 * rate)))
        feedback = 10.0 ** (-3.0 * (delay / rate) / rt60_sec)
        buf = [0.0] * delay
        idx = 0
        lp = 0.0
        for i, x in enumerate(damped):
            delayed = buf[idx]
            lp = one_minus_damp * delayed + damp * lp
            buf[idx] = x + feedback * lp
            idx += 1
            if idx == delay:
                idx = 0
            late_sum[i] += delayed

    # 3. Single short Schroeder allpass diffuser (5.1 ms, g = 0.5).
    ap_delay = max(1, int(round(0.0051 * rate)))
    ap_buf = [0.0] * ap_delay
    ap_idx = 0
    ap_g = 0.5
    inv_combs = 0.25 * late_mix
    out = [0.0] * n
    for i in range(n):
        x_ap = late_sum[i] * inv_combs
        buf_out = ap_buf[ap_idx]
        v = x_ap + ap_g * buf_out
        ap_buf[ap_idx] = v
        ap_idx += 1
        if ap_idx == ap_delay:
            ap_idx = 0
        y_ap = buf_out - ap_g * v
        out[i] = samples[i] + wet_early[i] + y_ap

    return match_rms(samples, out)


def generate_room_noise(n: int, rate: int, rng: random.Random, hum_rel_db: float = -14.0) -> list[float]:
    """Generate deterministic pink-shaped room ambience + 60/120/180 Hz mains hum."""
    # Paul Kellet economy pink noise filter + HVAC lowpass.
    b0 = b1 = b2 = 0.0
    gauss = rng.gauss
    pink = [0.0] * n
    for i in range(n):
        w = gauss(0.0, 1.0)
        b0 = 0.99765 * b0 + w * 0.0990460
        b1 = 0.96300 * b1 + w * 0.2965164
        b2 = 0.57000 * b2 + w * 1.0526913
        pink[i] = b0 + b1 + b2 + w * 0.1848
    bed = apply_one_pole_lowpass(pink, rate, 2200.0)
    bed_rms = signal_rms(bed) or 1.0

    # Mains hum with random phases per clip.
    ph1 = rng.uniform(0.0, math.tau)
    ph2 = rng.uniform(0.0, math.tau)
    ph3 = rng.uniform(0.0, math.tau)
    w1 = math.tau * 60.0 / rate
    w2 = math.tau * 120.0 / rate
    w3 = math.tau * 180.0 / rate
    hum_scale = bed_rms * (10.0 ** (hum_rel_db / 20.0)) / math.sqrt(0.5 * (1.0 + 0.45**2 + 0.20**2))

    out = [0.0] * n
    sin = math.sin
    for i in range(n):
        hum = (sin(w1 * i + ph1) + 0.45 * sin(w2 * i + ph2) + 0.20 * sin(w3 * i + ph3)) * hum_scale
        out[i] = bed[i] + hum
    return out


def apply_ambient_noise(samples: list[float], rate: int, snr_db: float, rng: random.Random) -> list[float]:
    """Mix deterministic room ambience + subtle mains hum at exact target clip SNR."""
    sig_rms = signal_rms(samples)
    if sig_rms <= 1e-12:
        return list(samples)
    noise = generate_room_noise(len(samples), rate, rng)
    noise_rms = signal_rms(noise) or 1.0
    target_noise_rms = sig_rms * (10.0 ** (-snr_db / 20.0))
    scale = target_noise_rms / noise_rms
    return [s + n * scale for s, n in zip(samples, noise)]


def apply_quiet_gain(
    samples: list[float],
    rate: int,
    gain_db: float,
    preamp_floor_dbfs: float,
    rng: random.Random,
) -> list[float]:
    """Simulate a quiet/distant mic preamp setting with realistic self-noise floor."""
    gain = 10.0 ** (gain_db / 20.0)
    floor_rms = 10.0 ** (preamp_floor_dbfs / 20.0)
    gauss = rng.gauss
    return [s * gain + gauss(0.0, floor_rms) for s in samples]


SCENARIO_SPECS = {
    "room-reverb": {
        "description": "Untreated home room reflections (direct at 0 ms, 6 wall-damped early reflections, RT60=0.40s Schroeder tail, RMS-matched).",
        "params": {"rt60Sec": 0.40, "earlyScale": 1.0, "lateMix": 0.28},
    },
    "mic-eq": {
        "description": "Off-axis dynamic / soundhole coloration (HPF 110 Hz, +4.5 dB @ 210 Hz, -4 dB @ 900 Hz, +4.5 dB @ 3.8 kHz, -5 dB HS @ 6.5 kHz, RMS-matched).",
        "params": {"hpfHz": 110, "boomHz": 210, "boomDb": 4.5, "scoopHz": 900, "scoopDb": -4.0, "presenceHz": 3800, "presenceDb": 4.5, "hsHz": 6500, "hsDb": -5.0},
    },
    "ambient-noise": {
        "description": "Low ambient room floor (pink HVAC/fan lowpassed @ 2.2 kHz + 60/120/180 Hz hum @ -14 dB rel) at 22 dB SNR.",
        "params": {"snrDb": 22.0, "humRelDb": -14.0, "bedLowpassHz": 2200.0},
    },
    "quiet-gain": {
        "description": "Conservative preamp / distant mic (-12 dB attenuation + -66 dBFS preamp noise floor).",
        "params": {"gainDb": -12.0, "preampFloorDbfs": -66.0},
    },
    "combined-room-mic": {
        "description": "Realistic untreated bedroom chain: mic-eq -> room reflections (RT60=0.35s, earlyScale=0.85, lateMix=0.22) -> ambient noise @ 22 dB SNR.",
        "params": {"rt60Sec": 0.35, "earlyScale": 0.85, "lateMix": 0.22, "snrDb": 22.0},
    },
}


def transform_samples(scenario: str, samples: list[float], rate: int, rng: random.Random) -> list[float]:
    if scenario == "room-reverb":
        return apply_room_reverb(samples, rate, rt60_sec=0.40, early_scale=1.0, late_mix=0.28)
    if scenario == "mic-eq":
        return apply_mic_eq(samples, rate)
    if scenario == "ambient-noise":
        return apply_ambient_noise(samples, rate, snr_db=22.0, rng=rng)
    if scenario == "quiet-gain":
        return apply_quiet_gain(samples, rate, gain_db=-12.0, preamp_floor_dbfs=-66.0, rng=rng)
    if scenario == "combined-room-mic":
        eq = apply_mic_eq(samples, rate)
        rev = apply_room_reverb(eq, rate, rt60_sec=0.35, early_scale=0.85, late_mix=0.22)
        return apply_ambient_noise(rev, rate, snr_db=22.0, rng=rng)
    raise ValueError(f"unknown scenario: {scenario!r}")


# --- Suite generation ---


def generate_stress_suites(
    source_suite: Path,
    out_root: Path,
    scenarios: tuple[str, ...],
    seed: int,
) -> dict[str, Path]:
    """Generate deterministic stressed WAVs and suite.json files under out_root."""
    source_manifest = source_suite / "suite.json" if source_suite.is_dir() else source_suite
    source_dir = source_manifest.parent.resolve()
    out_resolved = out_root.resolve()
    if out_resolved == source_dir or source_dir in out_resolved.parents or out_resolved in source_dir.parents:
        raise ValueError(f"--out ({out_resolved}) must be separate from --source ({source_dir})")

    raw_suite = bench.read_json(source_manifest)
    if not bench.has_format(raw_suite, bench.SUITE_FORMAT):
        raise bench.InvalidInput(f"{source_manifest}: expected {bench.SUITE_FORMAT} v{bench.VERSION}")

    # Validate source suite once using canonical loader.
    source_cases, source_info = bench.load_suite(source_manifest)
    case_by_id = {c.id: c for c in source_cases}

    out_resolved.mkdir(parents=True, exist_ok=True)
    suite_paths: dict[str, Path] = {}

    for scenario in scenarios:
        if scenario not in SCENARIO_SPECS:
            raise ValueError(f"unknown scenario {scenario!r}; valid: {', '.join(SCENARIO_SPECS)}")
        scen_dir = out_resolved / scenario
        scen_dir.mkdir(parents=True, exist_ok=True)
        new_cases = []
        audio_stats = {}

        for index, raw_case in enumerate(raw_suite["cases"]):
            case_id = raw_case["id"]
            src_case = case_by_id[case_id]
            rate, samples = read_mono_wav(src_case.audio)
            rng_dsp = random.Random(derived_seed(seed, scenario, case_id, "dsp"))
            rng_dither = random.Random(derived_seed(seed, scenario, case_id, "dither"))
            transformed = transform_samples(scenario, samples, rate, rng_dsp)
            out_wav_name = f"{index:04d}_{src_case.audio.stem}_{scenario}.wav"
            out_wav = scen_dir / out_wav_name
            stats = write_mono_wav(out_wav, rate, transformed, rng_dither)
            src_rms = signal_rms(samples)
            stats["sourceRmsDbfs"] = round(20.0 * math.log10(max(src_rms, 1e-12)), 2)
            audio_stats[case_id] = stats

            new_case = dict(raw_case)
            new_case["audio"] = out_wav_name
            new_case["audioSha256"] = bench.sha256_file(out_wav)
            if "profile" in new_case:
                new_case["profile"] = src_case.tuning_args[1]
            if "reference" in new_case:
                # Resolve external reference path cleanly relative to original source dir.
                ref_path = (source_dir / raw_case["reference"]).resolve()
                ref_copy = scen_dir / f"{index:04d}_ref.json"
                ref_copy.write_bytes(ref_path.read_bytes())
                new_case["reference"] = ref_copy.name
            new_cases.append(new_case)

        new_suite = {
            "format": bench.SUITE_FORMAT,
            "version": bench.VERSION,
            "kind": raw_suite.get("kind", "regression"),
            "name": f"{raw_suite['name']} [stress:{scenario} seed={seed}]",
            "cases": new_cases,
        }
        if "referenceA4Hz" in raw_suite:
            new_suite["referenceA4Hz"] = raw_suite["referenceA4Hz"]
        manifest_path = scen_dir / "suite.json"
        bench.write_report(manifest_path, new_suite)
        bench.write_report(
            scen_dir / "metadata.json",
            {
                "scenario": scenario,
                "description": SCENARIO_SPECS[scenario]["description"],
                "params": SCENARIO_SPECS[scenario]["params"],
                "seed": seed,
                "sourceSuite": str(source_manifest.resolve()),
                "sourceFingerprint": source_info["fingerprint"],
                "audioStats": audio_stats,
            },
        )
        suite_paths[scenario] = manifest_path
    return suite_paths


# --- Diagnostic error analysis (strictly additive on top of eval_golden_wav) ---


def pitch_register(hz: float) -> str:
    midi = 69.0 + 12.0 * math.log2(hz / 440.0)
    if midi < 47.0:
        return "low_E2_Bb2"
    if midi < 65.0:
        return "mid_B2_E4"
    return "high_F4_plus"


def analyze_case_diagnostics(refs: list[bench.Note], estimates: list[bench.Note]) -> dict:
    """Break down register recall, timing error, and false-positive error types."""
    matches = bench.match_notes(refs, estimates, bench.ONSET_TOLERANCE, pitch=True)
    matched_refs = {i for i, _ in matches}
    matched_ests = {j for _, j in matches}

    # Onset timing deltas (ms) for matched pitches.
    timing_ms = [(estimates[j].onset - refs[i].onset) * 1000.0 for i, j in matches]

    # Pitch register recall & exact position breakdown.
    registers = {
        "low_E2_Bb2": {"ref": 0, "pitchHit": 0, "posHit": 0},
        "mid_B2_E4": {"ref": 0, "pitchHit": 0, "posHit": 0},
        "high_F4_plus": {"ref": 0, "pitchHit": 0, "posHit": 0},
    }
    match_by_ref = dict(matches)
    for i, ref in enumerate(refs):
        bucket = registers[pitch_register(ref.pitch_hz)]
        bucket["ref"] += 1
        if i in match_by_ref:
            bucket["pitchHit"] += 1
            if estimates[match_by_ref[i]].position == ref.position:
                bucket["posHit"] += 1

    # False-positive (unmatched estimate) taxonomy.
    fp_harmonic = 0
    fp_retrigger = 0
    fp_wrong_pitch_at_onset = 0
    fp_spurious = 0

    for j, est in enumerate(estimates):
        if j in matched_ests:
            continue
        is_harmonic = False
        is_wrong_pitch_onset = False
        is_retrigger = False
        for ref in refs:
            dt = est.onset - ref.onset
            cents_signed = 1200.0 * math.log2(est.pitch_hz / ref.pitch_hz)
            if abs(dt) <= bench.ONSET_TOLERANCE + bench.EPSILON:
                # Near a real attack: check octave (+/-1200c) or 3rd harmonic (+1902c).
                if (
                    abs(abs(cents_signed) - 1200.0) <= 55.0
                    or abs(cents_signed - 1901.955) <= 55.0
                    or abs(cents_signed - 2400.0) <= 55.0
                ):
                    is_harmonic = True
                    break
                is_wrong_pitch_onset = True
            elif dt > bench.ONSET_TOLERANCE and est.onset <= ref.offset + 0.30 and abs(cents_signed) <= bench.PITCH_TOLERANCE:
                is_retrigger = True
        if is_harmonic:
            fp_harmonic += 1
        elif is_retrigger:
            fp_retrigger += 1
        elif is_wrong_pitch_onset:
            fp_wrong_pitch_at_onset += 1
        else:
            fp_spurious += 1

    return {
        "timingMs": timing_ms,
        "registers": registers,
        "fpTaxonomy": {
            "harmonicOrOctave": fp_harmonic,
            "sustainOrReverbRetrigger": fp_retrigger,
            "wrongPitchAtOnset": fp_wrong_pitch_at_onset,
            "spurious": fp_spurious,
        },
    }


def evaluate_suite_full(
    command: list[str],
    suite_path: Path,
    model: Path | None,
    timeout: float,
) -> dict:
    """Run eval_golden_wav one-to-one scoring plus diagnostic breakdowns."""
    cases, suite_info = bench.load_suite(suite_path)
    total = bench.Counts()
    partitions: dict[str, bench.Counts] = {}
    case_reports = []
    all_timing_ms: list[float] = []
    reg_totals = {
        "low_E2_Bb2": {"ref": 0, "pitchHit": 0, "posHit": 0},
        "mid_B2_E4": {"ref": 0, "pitchHit": 0, "posHit": 0},
        "high_F4_plus": {"ref": 0, "pitchHit": 0, "posHit": 0},
    }
    fp_totals = {
        "harmonicOrOctave": 0,
        "sustainOrReverbRetrigger": 0,
        "wrongPitchAtOnset": 0,
        "spurious": 0,
    }
    providers = set()
    t0 = time.perf_counter()

    for case in cases:
        provider, estimates, rejected = bench.transcribe(command, case, model, timeout)
        providers.add(provider)
        counts = bench.evaluate_case(case.notes, estimates)
        total.add(counts)
        partitions.setdefault(case.partition, bench.Counts()).add(counts)
        diag = analyze_case_diagnostics(case.notes, estimates)
        all_timing_ms.extend(diag["timingMs"])
        for reg_key, vals in diag["registers"].items():
            for field in ("ref", "pitchHit", "posHit"):
                reg_totals[reg_key][field] += vals[field]
        for fp_key, val in diag["fpTaxonomy"].items():
            fp_totals[fp_key] += val

        scores = counts.report()
        case_reports.append({
            "id": case.id,
            "provider": provider,
            "partition": case.partition,
            "rejectedCandidates": rejected,
            "metrics": scores,
            "fpTaxonomy": diag["fpTaxonomy"],
        })

    elapsed = time.perf_counter() - t0
    agg = total.report()
    abs_timing = sorted(abs(x) for x in all_timing_ms)
    timing_summary = {
        "count": len(all_timing_ms),
        "meanSignedMs": round(statistics.fmean(all_timing_ms), 2) if all_timing_ms else None,
        "medianSignedMs": round(statistics.median(all_timing_ms), 2) if all_timing_ms else None,
        "medianAbsMs": round(statistics.median(abs_timing), 2) if abs_timing else None,
        "p90AbsMs": round(abs_timing[int(0.9 * (len(abs_timing) - 1))], 2) if abs_timing else None,
    }
    register_summary = {}
    for reg_key, vals in reg_totals.items():
        ref_n = vals["ref"]
        hit_n = vals["pitchHit"]
        register_summary[reg_key] = {
            "referenceNotes": ref_n,
            "pitchMatches": hit_n,
            "positionMatches": vals["posHit"],
            "pitchRecall": hit_n / ref_n if ref_n else None,
            "positionAccuracy": vals["posHit"] / hit_n if hit_n else None,
            "exactNoteRecall": vals["posHit"] / ref_n if ref_n else None,
        }

    return {
        "format": bench.REPORT_FORMAT,
        "version": bench.VERSION,
        "suite": suite_info,
        "model": str(model) if model else None,
        "providers": sorted(providers),
        "elapsedSec": round(elapsed, 2),
        "aggregate": agg,
        "partitions": {key: c.report() for key, c in partitions.items()},
        "diagnostics": {
            "timingMs": timing_summary,
            "registers": register_summary,
            "fpTaxonomy": fp_totals,
        },
        "cases": case_reports,
    }


def delta_pp(stressed: float | None, clean: float | None) -> float | None:
    if stressed is None or clean is None:
        return None
    return round(100.0 * (stressed - clean), 2)


def pct(value: float | None) -> str:
    return "n/a" if value is None else f"{value:.2%}"


def fmt_delta(value: float | None) -> str:
    return "n/a" if value is None else f"{value:+.2f} pp"


def build_comparison(clean_report: dict, stress_reports: dict[str, dict], seed: int) -> dict:
    clean_agg = clean_report["aggregate"]
    clean_cases = {c["id"]: c["metrics"] for c in clean_report["cases"]}
    scenarios_summary = {}

    for scenario, report in stress_reports.items():
        agg = report["aggregate"]
        deltas = {
            key: delta_pp(agg[key], clean_agg[key])
            for key in (
                "onsetF1",
                "onsetF1At25ms",
                "pitchF1",
                "pitchPrecision",
                "pitchRecall",
                "positionAccuracy",
                "exactNoteF1",
                "exactNoteRecall",
                "highConfidencePositionAccuracy",
            )
        }
        deltas["extraNotesDelta"] = agg["extraNotes"] - clean_agg["extraNotes"]
        deltas["missedNotesDelta"] = agg["missedNotes"] - clean_agg["missedNotes"]
        if agg["positionBrierScore"] is not None and clean_agg["positionBrierScore"] is not None:
            deltas["positionBrierDelta"] = round(agg["positionBrierScore"] - clean_agg["positionBrierScore"], 4)
        else:
            deltas["positionBrierDelta"] = None

        part_deltas = {}
        for part, metrics in report["partitions"].items():
            base_part = clean_report["partitions"].get(part)
            if base_part:
                part_deltas[part] = {
                    "pitchF1": metrics["pitchF1"],
                    "pitchF1DeltaPp": delta_pp(metrics["pitchF1"], base_part["pitchF1"]),
                    "exactNoteF1": metrics["exactNoteF1"],
                    "exactNoteF1DeltaPp": delta_pp(metrics["exactNoteF1"], base_part["exactNoteF1"]),
                    "pitchPrecision": metrics["pitchPrecision"],
                    "pitchRecall": metrics["pitchRecall"],
                }

        worst_cases = []
        for c in report["cases"]:
            base_c = clean_cases[c["id"]]
            worst_cases.append({
                "id": c["id"],
                "partition": c["partition"],
                "cleanPitchF1": base_c["pitchF1"],
                "stressPitchF1": c["metrics"]["pitchF1"],
                "pitchF1DeltaPp": delta_pp(c["metrics"]["pitchF1"], base_c["pitchF1"]),
                "cleanExactF1": base_c["exactNoteF1"],
                "stressExactF1": c["metrics"]["exactNoteF1"],
                "exactF1DeltaPp": delta_pp(c["metrics"]["exactNoteF1"], base_c["exactNoteF1"]),
                "extraDelta": c["metrics"]["extraNotes"] - base_c["extraNotes"],
                "missedDelta": c["metrics"]["missedNotes"] - base_c["missedNotes"],
            })
        worst_cases.sort(key=lambda item: item["exactF1DeltaPp"])

        scenarios_summary[scenario] = {
            "description": SCENARIO_SPECS[scenario]["description"],
            "params": SCENARIO_SPECS[scenario]["params"],
            "suiteFingerprint": report["suite"]["fingerprint"],
            "elapsedSec": report["elapsedSec"],
            "aggregate": agg,
            "deltasVsClean": deltas,
            "partitions": part_deltas,
            "diagnostics": report["diagnostics"],
            "worstCases": worst_cases[:4],
        }

    return {
        "format": STRESS_REPORT_FORMAT,
        "version": STRESS_REPORT_VERSION,
        "seed": seed,
        "model": clean_report["model"],
        "providers": clean_report["providers"],
        "clean": {
            "suite": clean_report["suite"],
            "elapsedSec": clean_report["elapsedSec"],
            "aggregate": clean_agg,
            "partitions": clean_report["partitions"],
            "diagnostics": clean_report["diagnostics"],
        },
        "scenarios": scenarios_summary,
    }


def print_summary(comparison: dict) -> None:
    clean = comparison["clean"]
    c_agg = clean["aggregate"]
    print(f"\n=== Choralim Microphone Stress Check (seed={comparison['seed']}) ===")
    print(f"Suite: {clean['suite']['name']} ({clean['suite']['caseCount']} takes, {clean['suite']['referenceNoteCount']} notes)")
    print(f"Model: {comparison['model']}  Providers: {', '.join(comparison['providers'])}")
    print()
    header = (
        f"{'Scenario':<19} {'OnsetF1':>8} {'@25ms':>8} {'PitchF1':>8} {'dPitch':>9} "
        f"{'PosAcc':>8} {'ExactF1':>8} {'dExact':>9} {'Extra':>6} {'Missed':>6}"
    )
    print(header)
    print("-" * len(header))
    print(
        f"{'clean':<19} {pct(c_agg['onsetF1']):>8} {pct(c_agg['onsetF1At25ms']):>8} "
        f"{pct(c_agg['pitchF1']):>8} {'base':>9} {pct(c_agg['positionAccuracy']):>8} "
        f"{pct(c_agg['exactNoteF1']):>8} {'base':>9} {c_agg['extraNotes']:>6} {c_agg['missedNotes']:>6}"
    )
    for name, data in comparison["scenarios"].items():
        a = data["aggregate"]
        d = data["deltasVsClean"]
        print(
            f"{name:<19} {pct(a['onsetF1']):>8} {pct(a['onsetF1At25ms']):>8} "
            f"{pct(a['pitchF1']):>8} {fmt_delta(d['pitchF1']):>9} {pct(a['positionAccuracy']):>8} "
            f"{pct(a['exactNoteF1']):>8} {fmt_delta(d['exactNoteF1']):>9} {a['extraNotes']:>6} {a['missedNotes']:>6}"
        )


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=Path("build/mic-dev"),
                        help="source clean mic suite directory or suite.json (read-only)")
    parser.add_argument("--out", type=Path, default=Path("build/mic-stress"),
                        help="isolated output directory for transformed audio and JSON reports")
    parser.add_argument("--cli", help="path to choralim-cli executable (required unless --generate-only)")
    parser.add_argument("--model", type=Path, help="ONNX model passed to choralim-cli")
    parser.add_argument("--seed", type=int, default=DEFAULT_SEED, help=f"fixed RNG seed (default {DEFAULT_SEED})")
    parser.add_argument("--scenarios", nargs="+", choices=DEFAULT_SCENARIOS, default=list(DEFAULT_SCENARIOS),
                        help="subset of stress scenarios to run")
    parser.add_argument("--timeout", type=float, default=600.0, help="per-case CLI timeout in seconds")
    parser.add_argument("--generate-only", action="store_true",
                        help="only generate transformed suites under --out without running the CLI")
    return parser.parse_args(argv)


def main(argv=None) -> int:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")
    args = parse_args(argv)
    scenarios = tuple(args.scenarios)
    if not args.generate_only and not args.cli:
        print("error: --cli is required unless --generate-only is set", file=sys.stderr)
        return 2

    t_gen = time.perf_counter()
    suite_paths = generate_stress_suites(args.source, args.out, scenarios, args.seed)
    gen_elapsed = time.perf_counter() - t_gen
    print(f"Generated {len(suite_paths)} stress suites in {args.out} (seed={args.seed}, {gen_elapsed:.2f}s)")
    if args.generate_only:
        return 0

    command = bench.resolve_cli(args.cli)
    model = args.model.resolve() if args.model is not None else None
    if model is not None and (not model.is_file() or model.stat().st_size == 0):
        print(f"error: model file unavailable or empty: {model}", file=sys.stderr)
        return 2

    print("Evaluating original suite...")
    clean_report = evaluate_suite_full(command, args.source, model, args.timeout)
    bench.write_report(args.out / "clean-report.json", clean_report)

    stress_reports = {}
    for scenario in scenarios:
        print(f"Evaluating stress scenario: {scenario}...")
        rep = evaluate_suite_full(command, suite_paths[scenario], model, args.timeout)
        bench.write_report(args.out / f"{scenario}-report.json", rep)
        stress_reports[scenario] = rep

    comparison = build_comparison(clean_report, stress_reports, args.seed)
    bench.write_report(args.out / "summary.json", comparison)
    print_summary(comparison)
    print(f"\nDetailed comparison saved to {args.out / 'summary.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
