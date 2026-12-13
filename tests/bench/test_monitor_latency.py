#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Unit tests for tests/bench/monitor_latency.py using local generated fixtures."""

from __future__ import annotations

import io
import json
import math
import random
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from tempfile import TemporaryDirectory

import monitor_latency as ml


def delay_signal(samples: list[float], delay_samples: float, gain: float = 1.0) -> list[float]:
    n, out = len(samples), [0.0] * len(samples)
    for i in range(n):
        src = i - delay_samples
        if 0.0 <= src < n - 1:
            i0 = int(src)
            out[i] = gain * (samples[i0] * (1.0 - (src - i0)) + samples[i0 + 1] * (src - i0))
    return out


class MonitorLatencyTests(unittest.TestCase):
    def test_probe_safety_and_delay_tiers_including_64ms_baseline(self):
        with self.assertRaises(ml.InvalidInput):
            ml.generate_probe_train(peak_dbfs=-3.0)
        rate = 48000
        ref, starts = ml.generate_probe_train(rate=rate, probes=6, interval_ms=250.0, peak_dbfs=-24.0)
        self.assertEqual(len(starts), 6)
        self.assertAlmostEqual(20.0 * math.log10(max(abs(s) for s in ref)), -24.0, delta=0.2)

        for delay_ms, p25, p50 in (
            (1.85, True, True),
            (3.60, False, True),
            (7.40, False, False),
            (64.0, False, False),
        ):
            with self.subTest(delay_ms=delay_ms):
                rep = ml.measure_arrays(
                    rate, ref, delay_signal(ref, delay_ms * rate / 1000.0, 0.8), expected_probes=6
                )
                self.assertTrue(rep["acceptance"]["reliable"])
                self.assertEqual(
                    (rep["acceptance"]["pass2_5ms"], rep["acceptance"]["pass5_0ms"]), (p25, p50)
                )
                self.assertAlmostEqual(rep["summary"]["medianMs"], delay_ms, delta=0.04)
                self.assertAlmostEqual(rep["summary"]["p95Ms"], delay_ms, delta=0.04)

    def test_rejects_duplicated_l_eq_r_including_generated_probe(self):
        rate = 48000
        ref, _ = ml.generate_probe_train(rate=rate, probes=5, interval_ms=250.0, peak_dbfs=-24.0)
        for ret in (list(ref), [0.5 * v for v in ref], [-0.8 * v for v in ref]):
            rep = ml.measure_arrays(rate, ref, ret, expected_probes=5)
            self.assertTrue(rep["summary"]["duplicatedChannels"])
            self.assertFalse(rep["acceptance"]["reliable"])
            self.assertFalse(rep["acceptance"]["pass2_5ms"])
            self.assertFalse(rep["acceptance"]["pass5_0ms"])

        with TemporaryDirectory() as tmp:
            probe = Path(tmp) / "probe.wav"
            with redirect_stdout(io.StringIO()):
                self.assertEqual(ml.main(["generate", "--out", str(probe), "--probes", "5"]), 0)
                rc = ml.main(["measure", str(probe), "--expected-probes", "5"])
            self.assertEqual(rc, 1)

    def test_inverted_and_noisy_delayed_return(self):
        rate = 48000
        ref, _ = ml.generate_probe_train(rate=rate, probes=6, interval_ms=250.0, peak_dbfs=-24.0)
        rng = random.Random(20261213)
        clean = delay_signal(ref, 2.15 * rate / 1000.0, gain=-0.6)
        noisy = [s + 0.02 + rng.gauss(0.0, 0.012) for s in clean]
        rep = ml.measure_arrays(rate, ref, noisy, expected_probes=6)
        self.assertTrue(rep["acceptance"]["reliable"] and rep["acceptance"]["pass2_5ms"])
        self.assertEqual(rep["summary"]["polarity"], "inverted")
        self.assertAlmostEqual(rep["summary"]["medianMs"], 2.15, delta=0.08)

    def test_poor_correlation_missing_probes_and_dropouts_block_pass(self):
        rate = 48000
        ref, starts = ml.generate_probe_train(rate=rate, probes=6, interval_ms=250.0, peak_dbfs=-24.0)
        delay_n, burst_n, rng = round(2.0 * rate / 1000.0), round(0.006 * rate), random.Random(7)

        rep_noise = ml.measure_arrays(rate, ref, [rng.gauss(0.0, 0.05) for _ in ref], expected_probes=6)
        self.assertFalse(rep_noise["acceptance"]["reliable"] or rep_noise["acceptance"]["pass5_0ms"])
        self.assertEqual(rep_noise["counts"]["poorCorrelation"], 6)

        ret_miss = delay_signal(ref, delay_n)
        ret_miss[starts[2] : starts[2] + delay_n + burst_n + 100] = [0.0] * (delay_n + burst_n + 100)
        rep_miss = ml.measure_arrays(rate, ref, ret_miss, expected_probes=6)
        self.assertFalse(rep_miss["acceptance"]["reliable"] or rep_miss["acceptance"]["pass5_0ms"])
        self.assertEqual(rep_miss["counts"]["missingReturn"], 1)

        ret_drop = delay_signal(ref, delay_n)
        d0, dlen = starts[3] + delay_n + int(0.002 * rate), int(0.002 * rate)
        ret_drop[d0 : d0 + dlen] = [0.0] * dlen
        rep_drop = ml.measure_arrays(rate, ref, ret_drop, expected_probes=6)
        self.assertFalse(rep_drop["acceptance"]["reliable"])
        self.assertEqual(rep_drop["counts"]["dropout"], 1)

        ref_gap = list(ref)
        ref_gap[starts[3] : starts[3] + burst_n] = [0.0] * burst_n
        rep_gap = ml.measure_arrays(rate, ref_gap, delay_signal(ref_gap, delay_n))
        self.assertFalse(rep_gap["acceptance"]["reliable"] or rep_gap["acceptance"]["pass2_5ms"])
        self.assertEqual(rep_gap["counts"]["missingProbes"], 1)

    def test_p95_gates_acceptance_and_swapped_channels_fail(self):
        rate = 48000
        burst = ml.generate_probe_burst(rate=rate, probe_ms=6.0, peak_dbfs=-24.0)
        delays_ms = [2.0, 2.0, 2.1, 2.1, 2.1, 2.1, 2.2, 2.2, 2.2, 3.4]
        step, lead = int(0.20 * rate), int(0.10 * rate)
        ref, ret = (
            [0.0] * (lead + len(delays_ms) * step + lead),
            [0.0] * (lead + len(delays_ms) * step + lead),
        )
        for i, d_ms in enumerate(delays_ms):
            s, d_n = lead + i * step, round(d_ms * rate / 1000.0)
            ref[s : s + len(burst)] = burst
            ret[s + d_n : s + d_n + len(burst)] = burst

        rep = ml.measure_arrays(rate, ref, ret, expected_probes=10)
        self.assertTrue(rep["acceptance"]["reliable"] and rep["acceptance"]["pass5_0ms"])
        self.assertFalse(rep["acceptance"]["pass2_5ms"])
        self.assertLessEqual(rep["summary"]["medianMs"], 2.5)
        self.assertGreater(rep["summary"]["p95Ms"], 2.5)
        swapped = ml.measure_arrays(rate, ret, ref, expected_probes=10)
        self.assertFalse(swapped["acceptance"]["reliable"])
        self.assertEqual(swapped["counts"]["negativeDelay"], 10)

    def test_pcm_16_24_wav_cli_and_validation(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            probe, cap, out_json, mono = (
                root / "probe24.wav",
                root / "cap16.wav",
                root / "report.json",
                root / "mono.wav",
            )
            with redirect_stdout(io.StringIO()):
                self.assertEqual(
                    ml.main(["generate", "--out", str(probe), "--probes", "5", "--bit-depth", "24"]), 0
                )
            rate, left, _right, meta = ml.read_stereo_pcm_wav(probe)
            self.assertEqual(meta["bitDepth"], 24)
            ml.write_pcm_wav(cap, rate, [delay_signal(left, 3.2 * rate / 1000.0), left], bit_depth=16)
            with redirect_stdout(io.StringIO()):
                self.assertEqual(
                    ml.main(
                        [
                            "measure",
                            str(cap),
                            "--ref-channel",
                            "right",
                            "--expected-probes",
                            "5",
                            "--json-out",
                            str(out_json),
                        ]
                    ),
                    0,
                )
                self.assertEqual(
                    ml.main(
                        [
                            "measure",
                            str(cap),
                            "--ref-channel",
                            "right",
                            "--expected-probes",
                            "5",
                            "--accept-ms",
                            "2.5",
                        ]
                    ),
                    1,
                )
            data = json.loads(out_json.read_text(encoding="utf-8"))
            self.assertTrue(data["acceptance"]["pass5_0ms"] and not data["acceptance"]["pass2_5ms"])
            self.assertAlmostEqual(data["summary"]["medianMs"], 3.2, delta=0.04)
            ml.write_pcm_wav(mono, rate, [left], bit_depth=16)
            with redirect_stderr(io.StringIO()):
                self.assertEqual(ml.main(["measure", str(mono)]), 2)


if __name__ == "__main__":
    unittest.main()
