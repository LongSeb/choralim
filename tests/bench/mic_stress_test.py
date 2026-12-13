#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Unit tests for the acoustic microphone stress check (mic_stress.py)."""
from __future__ import annotations

import json
import math
from pathlib import Path
import random
import struct
from tempfile import TemporaryDirectory
import unittest
import wave

import eval_golden_wav as bench
import mic_stress as ms


def synth_tone(rate: int, duration_sec: float, freq_hz: float, amp: float = 0.25) -> list[float]:
    n = int(round(rate * duration_sec))
    return [amp * math.sin(math.tau * freq_hz * i / rate) for i in range(n)]


def write_test_suite(root: Path, rate: int = 44100) -> Path:
    root.mkdir(parents=True, exist_ok=True)
    # 0.8s clip with an E2 pluck at t=0.10s and an E4 pluck at t=0.45s.
    n = int(rate * 0.8)
    samples = [0.0] * n
    for onset_s, hz in ((0.10, 82.40689), (0.45, 329.62756)):
        start = int(onset_s * rate)
        length = int(0.25 * rate)
        for k in range(length):
            t = k / rate
            env = min(1.0, t / 0.003) * math.exp(-5.0 * t)
            sig = 0.35 * env * (
                math.sin(math.tau * hz * t)
                + 0.4 * math.sin(math.tau * 2 * hz * t)
                + 0.2 * math.sin(math.tau * 3 * hz * t)
            )
            samples[start + k] += sig

    wav_path = root / "sample_mic.wav"
    ms.write_mono_wav(wav_path, rate, samples, random.Random(1))
    suite = {
        "format": bench.SUITE_FORMAT,
        "version": bench.VERSION,
        "kind": "regression",
        "name": "Tiny synthetic mic dev fixture",
        "cases": [
            {
                "id": "take_solo",
                "preset": "e-standard",
                "audio": wav_path.name,
                "audioSha256": bench.sha256_file(wav_path),
                "partition": "solo",
                "notes": [
                    {"onsetSec": 0.10, "offsetSec": 0.35, "pitchHz": 82.40689, "stringNumber": 6, "fret": 0},
                    {"onsetSec": 0.45, "offsetSec": 0.70, "pitchHz": 329.62756, "stringNumber": 1, "fret": 0},
                ],
            }
        ],
    }
    manifest = root / "suite.json"
    bench.write_report(manifest, suite)
    return manifest


class MicStressTests(unittest.TestCase):
    def test_studio_float_export_and_integer_bit_depths(self):
        with TemporaryDirectory() as tmp:
            wav = Path(tmp) / "take.wav"
            for tag, width in [(1, 1), (1, 2), (1, 3), (1, 4), (3, 4)]:
                with self.subTest(tag=tag, width=width):
                    values = [-0.5, 0.0, 0.25, 0.75]
                    if tag == 3:
                        samples = struct.pack("<4f", *values)
                    elif width == 1:
                        samples = bytes(int(v * 128 + 128) for v in values)
                    else:
                        scale = 1 << (width * 8 - 1)
                        samples = b"".join(int(v * scale).to_bytes(width, "little", signed=True)
                                           for v in values)
                    fmt = struct.pack("<HHIIHH", tag, 1, 48000, 48000 * width, width, width * 8)
                    chunks = b"WAVEfmt " + struct.pack("<I", len(fmt)) + fmt
                    chunks += b"JUNK" + struct.pack("<I", 1) + b"x\0"
                    chunks += b"data" + struct.pack("<I", len(samples)) + samples
                    wav.write_bytes(b"RIFF" + struct.pack("<I", len(chunks)) + chunks)
                    self.assertEqual(ms.read_mono_wav(wav), (48000, values))
            wav.write_bytes(wav.read_bytes()[:-4] + struct.pack("<f", math.nan))
            with self.assertRaisesRegex(bench.InvalidInput, "non-finite"):
                ms.read_mono_wav(wav)

    def test_transforms_are_deterministic_and_seed_sensitive(self):
        rate = 44100
        sig = synth_tone(rate, 0.3, 220.0, amp=0.2)
        for scenario in ms.DEFAULT_SCENARIOS:
            a = ms.transform_samples(scenario, sig, rate, random.Random(1234))
            b = ms.transform_samples(scenario, sig, rate, random.Random(1234))
            self.assertEqual(len(a), len(sig))
            self.assertEqual(a, b, f"{scenario} must be bit-identical for the same seed")
            self.assertTrue(all(math.isfinite(x) for x in a))

        n1 = ms.transform_samples("ambient-noise", sig, rate, random.Random(10))
        n2 = ms.transform_samples("ambient-noise", sig, rate, random.Random(20))
        self.assertNotEqual(n1, n2)

    def test_physical_transform_invariants(self):
        rate = 44100
        # 1. Room reverb leaves direct impulse at index 0 and adds delayed energy after 5 ms.
        impulse = [0.0] * int(0.2 * rate)
        impulse[0] = 0.5
        rev = ms.apply_room_reverb(impulse, rate)
        self.assertGreater(abs(rev[0]), 0.0)
        tail_rms = ms.signal_rms(rev[int(0.006 * rate):])
        self.assertGreater(tail_rms, 0.0)

        # 2. Mic EQ attenuates 82 Hz relative to 210 Hz boom.
        low = synth_tone(rate, 0.4, 82.4, amp=0.2)
        boom = synth_tone(rate, 0.4, 210.0, amp=0.2)
        # Apply raw biquad chain without RMS matching to check relative transfer ratio.
        chain = (
            ms.biquad_highpass(rate, 110.0, 0.70710678),
            ms.biquad_peaking(rate, 210.0, +4.5, 1.4),
            ms.biquad_peaking(rate, 900.0, -4.0, 1.2),
            ms.biquad_peaking(rate, 3800.0, +4.5, 1.5),
            ms.biquad_highshelf(rate, 6500.0, -5.0, 0.8),
        )
        low_y, boom_y = low, boom
        for coeffs in chain:
            low_y = ms.apply_biquad(low_y, coeffs)
            boom_y = ms.apply_biquad(boom_y, coeffs)
        ratio_db = 20.0 * math.log10(ms.signal_rms(boom_y) / ms.signal_rms(low_y))
        self.assertGreater(ratio_db, 5.0)

        # 3. Ambient noise hits target 22 dB SNR within +/- 0.25 dB.
        tone = synth_tone(rate, 0.5, 330.0, amp=0.1)
        noisy = ms.apply_ambient_noise(tone, rate, snr_db=22.0, rng=random.Random(7))
        residual = [y - x for x, y in zip(tone, noisy)]
        snr = 20.0 * math.log10(ms.signal_rms(tone) / ms.signal_rms(residual))
        self.assertAlmostEqual(snr, 22.0, delta=0.25)

        # 4. Quiet gain attenuates by ~12 dB.
        quiet = ms.apply_quiet_gain(tone, rate, gain_db=-12.0, preamp_floor_dbfs=-66.0, rng=random.Random(7))
        drop_db = 20.0 * math.log10(ms.signal_rms(quiet) / ms.signal_rms(tone))
        self.assertAlmostEqual(drop_db, -12.0, delta=0.3)

    def test_suite_generation_and_end_to_end_scoring(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "mic-dev"
            out1 = root / "stress-1"
            out2 = root / "stress-2"
            manifest = write_test_suite(src)
            original_bytes = manifest.read_bytes()

            # Refuses writing on top of source.
            with self.assertRaises(ValueError):
                ms.generate_stress_suites(src, src, ("room-reverb",), seed=42)

            paths1 = ms.generate_stress_suites(src, out1, ("room-reverb", "ambient-noise"), seed=42)
            paths2 = ms.generate_stress_suites(src, out2, ("room-reverb", "ambient-noise"), seed=42)

            # Source suite is completely untouched.
            self.assertEqual(manifest.read_bytes(), original_bytes)

            # Bit-identical reproducible outputs across runs.
            for scenario in ("room-reverb", "ambient-noise"):
                cases1, info1 = bench.load_suite(paths1[scenario])
                cases2, info2 = bench.load_suite(paths2[scenario])
                self.assertEqual(info1["fingerprint"], info2["fingerprint"])
                self.assertEqual(len(cases1), 1)
                self.assertEqual(cases1[0].notes, cases2[0].notes)
                with wave.open(str(cases1[0].audio), "rb") as w:
                    self.assertEqual(w.getnchannels(), 1)
                    self.assertEqual(w.getframerate(), 44100)

            # Fake CLI test double to verify end-to-end comparison & diagnostics.
            fake_cli = root / "fake_cli.py"
            fake_cli.write_text(
                "import json, sys\n"
                "inp = sys.argv[sys.argv.index('--input') + 1]\n"
                "notes = [\n"
                "  {'onsetSec': 0.105, 'offsetSec': 0.34, 'pitchHz': 82.40689, 'stringNumber': 6, 'fret': 0, 'confidence': 0.92},\n"
                "  {'onsetSec': 0.455, 'offsetSec': 0.69, 'pitchHz': 329.62756, 'stringNumber': 1, 'fret': 0, 'confidence': 0.90},\n"
                "]\n"
                "if 'ambient-noise' in inp:\n"
                "  notes.append({'onsetSec': 0.110, 'offsetSec': 0.20, 'pitchHz': 164.81378, 'stringNumber': 4, 'fret': 2, 'confidence': 0.60})\n"
                "print(json.dumps({'provider': 'onnx-cpu', 'rejectedCandidates': 0, 'notes': notes}))\n",
                encoding="utf-8",
            )
            fake_model = root / "dummy.onnx"
            fake_model.write_bytes(b"onnx")

            rc = ms.main([
                "--source", str(src),
                "--out", str(root / "run"),
                "--cli", str(fake_cli),
                "--model", str(fake_model),
                "--seed", "42",
                "--scenarios", "room-reverb", "ambient-noise",
            ])
            self.assertEqual(rc, 0)
            summary = json.loads((root / "run" / "summary.json").read_text(encoding="utf-8"))
            self.assertEqual(summary["format"], ms.STRESS_REPORT_FORMAT)
            self.assertEqual(summary["clean"]["aggregate"]["pitchF1"], 1.0)
            noise_scen = summary["scenarios"]["ambient-noise"]
            self.assertEqual(noise_scen["aggregate"]["extraNotes"], 1)
            self.assertEqual(noise_scen["diagnostics"]["fpTaxonomy"]["harmonicOrOctave"], 1)
            self.assertAlmostEqual(noise_scen["diagnostics"]["timingMs"]["meanSignedMs"], 5.0, places=2)


if __name__ == "__main__":
    unittest.main()
