#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests for the offline benchmark evaluator and fixture generator."""

from itertools import product
import json
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
import wave
import zipfile

import eval_golden_wav as bench
from generate_smoke import generate
from import_guitarset import PIECES, prepare, read_notes


class GuitarSetTests(unittest.TestCase):
    def test_microphone_import_uses_matched_performances_and_distinct_audio(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            takes = [f"{piece}_{part}" for piece in PIECES["development"] for part in ("solo", "comp")]
            jams = {"file_metadata": {"duration": 0.5}, "annotations": [
                {"namespace": "note_midi", "annotation_metadata": {"data_source": i},
                 "data": [{"time": 0.1, "duration": 0.2, "value": 40}] if i == 0 else []}
                for i in range(6)]}
            with zipfile.ZipFile(root / "annotation.zip", "w") as archive:
                for take in takes:
                    archive.writestr(take + ".jams", json.dumps(jams))
            for filename, suffix, level in (("audio_mono-mic.zip", "mic", 30),
                                             ("audio_mono-pickup_mix.zip", "mix", 60)):
                wav = root / "sample.wav"
                with wave.open(str(wav), "wb") as out:
                    out.setparams((1, 2, 48000, 0, "NONE", ""))
                    out.writeframes(struct.pack("<hh", level, -level) * 12000)
                with zipfile.ZipFile(root / filename, "w") as archive:
                    for take in takes:
                        archive.write(wav, f"{take}_{suffix}.wav")
            prepare(root, root / "pickup", "development")
            prepare(root, root / "mic", "development", "mic")
            def cases(name):
                return json.loads((root / name / "suite.json").read_text(encoding="utf-8"))["cases"]
            for pickup, mic in zip(cases("pickup"), cases("mic"), strict=True):
                self.assertEqual(pickup["id"], mic["id"])
                self.assertEqual(pickup["notes"], mic["notes"])
                self.assertNotEqual(pickup["audioSha256"], mic["audioSha256"])
                self.assertTrue(mic["audio"].endswith("_mic.wav"))

    def test_distinct_pieces_and_low_to_high_pickup_order(self):
        self.assertTrue(set(PIECES["development"]).isdisjoint(PIECES["holdout"]))
        annotations = [{"namespace": "note_midi", "annotation_metadata": {"data_source": str(i)},
                        "data": []} for i in reversed(range(6))]
        annotations[0]["data"].append({"time": 0.1, "duration": 0.9 + 1e-6, "value": 64.1})
        annotations[5]["data"].append({"time": 0.0, "duration": 0.3, "value": 42.0})
        jams = {"annotations": annotations}
        low, high = read_notes(jams, 1.0)
        self.assertEqual((low["stringNumber"], low["fret"]), (6, 2))
        self.assertEqual((high["stringNumber"], high["fret"]), (1, 0))
        self.assertAlmostEqual(high["pitchHz"], bench.midi_to_hz(64.1))
        self.assertEqual(high["offsetSec"], 1.0)
        with self.assertRaises(ValueError):
            read_notes(jams, 0.95)
        annotations.pop()
        with self.assertRaises(ValueError):
            read_notes(jams, 1.0)


def note(onset=0.2, midi=40, string=6, fret=0):
    return {"onsetSec": onset, "offsetSec": onset + 0.07,
            "pitchHz": bench.midi_to_hz(midi), "stringNumber": string, "fret": fret}


def event(onset, hz=82.40689, position=(6, 0)):
    return bench.Note(onset, onset + 0.1, hz, position)


class MatchingTests(unittest.TestCase):
    def test_release_uses_the_matched_pitch_pair_and_counts_missing_notes(self):
        def held(t, duration, pos=(3, 2)):
            return bench.Note(t, t + duration, 220, pos)
        refs = [held(0, 1), held(2, 0.1), held(3, 0.5), held(4, 1), held(6, 1)]
        estimates = [held(0, 0.25), held(2, 0.15), held(3, 0.601),
                     held(4, 1.2, (4, 7))]
        counts = bench.evaluate_case(refs, estimates)
        result = counts.report()
        self.assertEqual(result["earlyReleases"], 1)
        self.assertEqual(result["lateReleases"], 1)
        self.assertEqual(result["releaseMatches"], 2)
        self.assertEqual(result["releaseAccuracy"], 0.5)
        self.assertAlmostEqual(result["exactNoteF1"], 6 / 9)
        self.assertAlmostEqual(result["exactNoteWithReleaseF1"], 2 / 9)
        missing = bench.evaluate_case([held(0, 1)], [])
        self.assertIsNone(missing.report()["releaseAccuracy"])
        counts.add(missing)
        self.assertAlmostEqual(counts.report()["exactNoteWithReleaseF1"], 2 / 10)

    def test_four_positions_per_attack_are_three_extra_notes_each(self):
        refs = [event(t, 415.305, (3, 13)) for t in (0.2, 1.0)]
        estimates = [event(ref.onset, ref.pitch_hz, position) for ref in refs
                     for position in ((1, 4), (2, 9), (3, 13), (4, 18))]
        scores = bench.evaluate_case(refs, estimates).report()
        self.assertEqual(scores["extraNotes"], 6)
        self.assertEqual(scores["missedNotes"], 0)
        self.assertEqual(scores["exactNoteRecall"], 1)
        self.assertEqual(scores["exactNotePrecision"], 0.25)
        self.assertEqual(scores["exactNoteF1"], 0.4)

    def test_confidence_does_not_change_matching_or_credit(self):
        raw = [dict(note(0.1), confidence=0.85),
               dict(note(0.3), confidence=0.99, stringNumber=5, fret=2),
               dict(note(0.5), confidence=0.849), note(0.7),
               dict(note(0.9, midi=62), confidence=1)]
        refs = [event(t) for t in (0.1, 0.3, 0.5, 0.7, 0.9)]
        estimates = bench.parse_notes(raw, 6, 1.0)
        scores = bench.evaluate_case(refs, estimates).report()
        self.assertEqual(scores["pitchMatches"], 4)
        self.assertEqual(scores["positionAccuracy"], 0.75)
        self.assertEqual(scores["highConfidencePitchMatches"], 2)
        self.assertEqual(scores["highConfidencePositionAccuracy"], 0.5)
        self.assertAlmostEqual(scores["positionBrierScore"], (0.15**2 + 0.99**2 + 0.151**2) / 3)
        self.assertIsNone(bench.evaluate_case(refs, refs).report()["positionBrierScore"])
        self.assertIsNone(bench.evaluate_case(refs, refs).report()["highConfidencePositionAccuracy"])
        for invalid in (None, True, -0.01, 1.1, "0.9"):
            with self.assertRaises(bench.InvalidInput):
                bench.parse_notes([dict(note(), confidence=invalid)], 6, 1.0)

    def test_alternative_is_reported_separately_from_primary_accuracy(self):
        raw = dict(note(midi=45), alternatives=[{"stringNumber": 5, "fret": 0}], fret=5)
        estimates = bench.parse_notes([raw], 6, 1.0)
        report = bench.evaluate_case([event(0.2, 110, (5, 0))], estimates).report()
        self.assertEqual(report["alternateMatches"], 1)
        self.assertEqual(report["positionAccuracy"], 0)
        self.assertEqual(report["exactNoteRecall"], 0)
        raw["alternatives"].append({"stringNumber": 6, "fret": 5})
        with self.assertRaises(bench.InvalidInput):
            bench.parse_notes([raw], 6, 1.0)

    def test_assignment_matches_exhaustive_optimum(self):
        options = [(-1, 0, 1, 2)] * 2
        for weights in product(range(3), repeat=6):
            matrix = [weights[:3], weights[3:]]
            adjacency = [[(col, weight) for col, weight in enumerate(row) if weight]
                         for row in matrix]
            optimum = max(sum(matrix[row][col] for row, col in enumerate(choice) if col >= 0)
                          for choice in product(*options)
                          if len(set(col for col in choice if col >= 0)) == sum(c >= 0 for c in choice))
            pairs = bench.max_weight_matching(adjacency, 3)
            self.assertEqual(len({col for _, col in pairs}), len(pairs))
            self.assertEqual(sum(matrix[row][col] for row, col in pairs), optimum, weights)

    def test_cardinality_takes_priority_over_fingering(self):
        refs = [event(0.25, position=(5, 0)), event(0.30)]
        estimates = [event(0.21), event(0.27, position=(5, 0))]
        counts = bench.evaluate_case(refs, estimates)
        self.assertEqual((counts.onset, counts.pitch, counts.position), (2, 2, 0))

    def test_chord_and_unison_positions_use_each_estimate_once(self):
        refs = [event(0.2, 110, (6, 5)), event(0.2, 110, (5, 0)),
                event(0.2, 146.83, (4, 0))]
        estimates = [refs[1], refs[2], refs[2]]
        counts = bench.evaluate_case(refs, estimates)
        self.assertEqual((counts.onset, counts.pitch, counts.position), (3, 2, 2))
        self.assertAlmostEqual(counts.report()["pitchF1"], 2 / 3)

    def test_timing_pitch_and_position_are_independent(self):
        ref = event(0.2)
        boundary = event(0.25, ref.pitch_hz * 2 ** (50 / 1200), (6, 1))
        inside = bench.evaluate_case([ref], [boundary])
        self.assertEqual((inside.onset, inside.onset_25ms, inside.pitch, inside.position),
                         (1, 0, 1, 0))
        wrong_pitch = bench.evaluate_case([ref], [event(0.2, ref.pitch_hz * 2 ** (50.01 / 1200))])
        late = bench.evaluate_case([ref], [event(0.25001, ref.pitch_hz)])
        self.assertEqual((wrong_pitch.onset, wrong_pitch.pitch), (1, 0))
        self.assertEqual((late.onset, late.pitch), (0, 0))
        self.assertIsNone(late.report()["positionAccuracy"])

    def test_exact_note_recall_includes_misses_and_wrong_fingerings(self):
        notes = [event(0.2), event(0.5), event(0.8)]
        estimates = [notes[0], event(0.5, position=(6, 5))]
        report = bench.evaluate_case(notes, estimates).report()
        self.assertEqual(report["pitchPrecision"], 1.0)
        self.assertAlmostEqual(report["pitchRecall"], 2 / 3)
        self.assertEqual(report["positionAccuracy"], 0.5)
        self.assertAlmostEqual(report["exactNoteRecall"], 1 / 3)


class EvaluatorTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(prefix="choralim bench ")
        self.addCleanup(temp.cleanup)
        # Match the evaluator's absolute paths, including macOS /var aliases
        # and Windows runners that use short names in TEMP.
        self.root = Path(temp.name).resolve()
        self.audio = self.root / "take.wav"
        self.manifest = self.root / "suite.json"
        self.cli = self.root / "fixture cli.py"
        self.report = self.root / "report.json"
        self.case = {"id": "take", "audio": self.audio.name, "preset": "e-standard",
                     "notes": [note()]}
        self.suite = {"format": bench.SUITE_FORMAT, "version": bench.VERSION,
                      "kind": "regression", "name": "Test suite", "cases": [self.case]}
        self.wav()
        self.output(self.case["notes"])

    @staticmethod
    def write(path, doc):
        path.write_text(json.dumps(doc), encoding="utf-8")

    def wav(self, seconds=1, value=123):
        with wave.open(str(self.audio), "wb") as stream:
            stream.setparams((1, 2, 48000, 0, "NONE", ""))
            stream.writeframes(struct.pack("<h", value) * round(48000 * seconds))

    def output(self, notes, provider="dsp", expected_flags=()):
        doc = json.dumps({"provider": provider, "notes": notes})
        self.cli.write_text(
            "import sys\n"
            "assert sys.argv[1:3] == ['transcribe', '--input']\n"
            f"assert all(flag in sys.argv for flag in {expected_flags!r}), sys.argv\n"
            f"print({doc!r})\n",
            encoding="utf-8",
        )

    def run_bench(self, expected, *args):
        self.write(self.manifest, self.suite)
        result = subprocess.run(
            [sys.executable, "-B", str(Path(bench.__file__).resolve()), "--cli", str(self.cli),
             "--suite", str(self.root), "--json-out", str(self.report), *map(str, args)],
            capture_output=True, text=True, timeout=10,
        )
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return json.loads(self.report.read_text(encoding="utf-8"))

    def test_external_reference_and_pitch_conversion(self):
        reference = self.root / "take.json"
        ref = dict(self.case.pop("notes")[0])
        ref.pop("pitchHz")
        self.write(reference, {"format": bench.REFERENCE_FORMAT, "version": bench.VERSION,
                               "notes": [dict(ref, midiPitch=40, centsDeviation=15)]})
        self.case["reference"] = reference.name
        self.case["audioSha256"] = bench.sha256_file(self.audio)
        self.case["partition"] = "test-partition"
        self.output([note()], expected_flags=("--preset", "e-standard"))
        report = self.run_bench(0)
        self.assertEqual(report["aggregate"]["pitchF1"], 1)
        self.assertEqual(report["aggregate"]["positionAccuracy"], 1)
        self.assertEqual(report["partitions"]["test-partition"], report["aggregate"])
        self.assertFalse(report["suite"]["benchmarkClaim"])

    def test_benchmark_requires_calibration_for_every_case_and_string(self):
        del self.suite["kind"]  # Default mode is a calibrated benchmark.
        self.assertIn("fully calibrated", self.run_bench(2)["error"])
        profile = self.root / "calibrated.choralim-profile.json"
        del self.case["preset"]
        self.case["profile"] = profile.name
        strings = [{"string_index": s, "midi_note": midi, "f0_hz": bench.midi_to_hz(midi),
                    "calibrated": s != 6}
                   for s, midi in enumerate((64, 59, 55, 50, 45, 40), 1)]
        doc = {"instrument": {"string_count": 6}, "strings": strings}
        self.write(profile, doc)
        self.assertIn("fully calibrated", self.run_bench(2)["error"])
        self.suite["kind"] = "regression"
        self.output([note()], expected_flags=("--profile", str(profile)))
        self.assertFalse(self.run_bench(0)["suite"]["fullyCalibrated"])

        self.suite["kind"] = "benchmark"
        strings[-1]["calibrated"] = True
        self.write(profile, doc)
        self.assertTrue(self.run_bench(0)["suite"]["benchmarkClaim"])
        self.suite["cases"].append({"id": "preset-take", "audio": self.audio.name,
                                    "preset": "e-standard", "notes": [note()]})
        self.assertIn("preset-take", self.run_bench(2)["error"])

    def test_baseline_detects_regression_above_absolute_gate(self):
        self.wav(6)
        self.case["notes"] = [note(onset=0.1 * (i + 1)) for i in range(50)]
        self.output(self.case["notes"])
        baseline = self.root / "baseline.json"
        self.write(baseline, self.run_bench(0))
        worse = [dict(self.case["notes"][0], fret=1), *self.case["notes"][1:]]
        self.output(worse)
        report = self.run_bench(1, "--baseline", baseline)
        self.assertTrue(report["gates"]["positionAccuracy"]["passed"])
        self.assertFalse(report["regression"]["positionAccuracy"]["passed"])
        self.assertAlmostEqual(report["regression"]["positionAccuracy"]["deltaPp"], -2)
        self.run_bench(0, "--baseline", baseline, "--max-position-drop", "2")
        self.case["notes"][0]["offsetSec"] += 0.001
        self.assertIn("fingerprint", self.run_bench(2, "--baseline", baseline)["error"])

    def test_empty_estimates_and_wrong_fret_fail_the_gates(self):
        self.output([])
        report = self.run_bench(1)
        self.assertEqual(report["aggregate"]["pitchF1"], 0)
        self.assertIsNone(report["aggregate"]["positionAccuracy"])
        self.output([note(fret=1)])
        report = self.run_bench(1)
        self.assertEqual(report["aggregate"]["pitchF1"], 1)
        self.assertEqual(report["aggregate"]["positionAccuracy"], 0)

    def test_invalid_wavs_and_references(self):
        original = self.audio.read_bytes()
        for variant in (None, b"", original[:-2],
                        original[:40] + struct.pack("<I", 0) + original[44:]):
            with self.subTest(variant=variant[:12] if variant else variant):
                if variant is None:
                    self.audio.unlink()
                else:
                    self.audio.write_bytes(variant)
                self.assertIsNone(self.run_bench(2)["aggregate"])
        self.wav(value=0)
        self.assertIn("digital silence", self.run_bench(2)["error"])
        self.wav()
        self.case["notes"][0]["offsetSec"] = 1.01
        self.assertIn("invalid onset or offset", self.run_bench(2)["error"])
        self.case["notes"] = []
        self.case["allowEmptyReference"] = True
        self.assertIn("no reference notes", self.run_bench(2)["error"])
        self.suite["cases"] = []
        self.assertIn("at least one case", self.run_bench(2)["error"])

    def test_cli_errors_never_gate_partial_run(self):
        other = self.root / "other take.wav"
        other.write_bytes(self.audio.read_bytes())
        self.suite["cases"].append(dict(self.case, id="broken", audio=other.name))
        success = json.dumps({"provider": "dsp", "notes": [note()]})
        self.cli.write_text(
            "import sys\nfrom pathlib import Path\n"
            f"print({success!r} if Path(sys.argv[3]).name == 'take.wav' else '{{')\n",
            encoding="utf-8",
        )
        report = self.run_bench(3)
        self.assertEqual(len(report["cases"]), 1)
        self.assertIsNone(report["aggregate"])
        self.assertEqual(report["gates"], {})
        self.assertIn("broken", report["error"])

    def test_requested_model_is_forwarded_and_dsp_fallback_fails(self):
        model = self.root / "model.onnx"
        self.run_bench(2, "--model", model)
        model.write_bytes(b"test double")
        self.output([note()], expected_flags=("--model", str(model)))
        self.assertIn("fell back to DSP", self.run_bench(3, "--model", model)["error"])
        self.output([note()], provider="onnx-cpu", expected_flags=("--model", str(model)))
        report = self.run_bench(0, "--model", model)
        self.assertEqual(report["cases"][0]["provider"], "onnx-cpu")

    def test_smoke_generator_is_repeatable_and_separate(self):
        first, second = self.root / "smoke-1", self.root / "smoke-2"
        generate(first)
        generate(second)
        cases, suite = bench.load_suite(first)
        self.assertEqual(suite["kind"], "smoke")
        self.assertFalse(suite["benchmarkClaim"])
        self.assertGreaterEqual(len(cases), 3)
        for path in first.iterdir():
            self.assertEqual(path.read_bytes(), (second / path.name).read_bytes())
        with wave.open(str(cases[0].audio), "rb") as stream:
            self.assertEqual((stream.getframerate(), stream.getnchannels()), (48000, 1))
        with self.assertRaisesRegex(ValueError, "empty output directory"):
            generate(first)


if __name__ == "__main__":
    unittest.main()
