"""Black-box checks for WAV decoding, timing and error handling."""
# SPDX-License-Identifier: Apache-2.0

import array
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import wave

cli = Path(sys.argv.pop(1)).resolve() if __name__ == "__main__" else None
models = None
if cli and sys.argv[1:2] == ["--models"]:
    models = Path(sys.argv[2])
    del sys.argv[1:3]


def pluck(path, rate, channels=1, pitch=82.40689):
    pcm = array.array("h", [0]) * (rate // 5)
    for i in range(rate * 3 // 5):
        t = i / rate
        phase = math.tau * pitch * t
        value = sum(math.sin(h * phase) / h for h in range(1, 7))
        pcm.append(round(11000 * value * math.exp(-2 * t)))
    if sys.byteorder != "little":
        pcm.byteswap()
    with wave.open(str(path), "wb") as out:
        out.setparams((channels, 2, rate, 0, "NONE", ""))
        out.writeframes(pcm.tobytes())


@unittest.skipIf(cli is None, "Run via CTest or pass the CLI path to test_cli.py")
class CliTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.wav = Path(folder.name) / "Guitare électrique.wav"

    def transcribe(self, *args, success=True):
        proc = subprocess.run([cli, "transcribe", "--input", self.wav, *args],
                              capture_output=True, timeout=30)
        if success:
            self.assertEqual(proc.returncode, 0, proc.stderr)
            return json.loads(proc.stdout)
        self.assertNotEqual(proc.returncode, 0)
        self.assertEqual(proc.stdout, b"")
        self.assertTrue(proc.stderr.strip())

    def test_help_and_invalid_auxiliary_inputs(self):
        info = subprocess.run([cli, "--help"], capture_output=True, timeout=10, check=True)
        self.assertIn(b"--fret-hints", info.stdout)
        self.assertIn(b"--isolate", info.stdout)
        with wave.open(str(self.wav), "wb") as out:
            out.setparams((1, 2, 48000, 0, "NONE", ""))
            out.writeframes(bytes(96000))
        self.transcribe("--profile", self.wav.with_suffix(".missing"), success=False)
        hints = self.wav.with_suffix(".json")
        with hints.open("wb") as dest:
            dest.truncate(8 * 1024 * 1024 + 1)
        self.transcribe("--fret-hints", hints, success=False)

    def test_stereo_isolation_silence_and_bad_model(self):
        with wave.open(str(self.wav), "wb") as out:
            out.setparams((2, 2, 48000, 0, "NONE", ""))
            out.writeframes(bytes(192000))
        self.transcribe("--isolate", self.wav.with_suffix(".missing"), success=False)
        isolation = Path(__file__).resolve().parents[2] / "models" / "guitar.onnx"
        if models and isolation.is_file():
            self.assertEqual(self.transcribe("--isolate", isolation)["notes"], [])

    def test_lead_mode_uses_one_detector(self):
        pluck(self.wav, 48000, pitch=329.62756)
        result = self.transcribe("--part", "lead")
        self.assertEqual(result["provider"], "lead")
        self.assertEqual(len(result["notes"]), 1)
        self.assertAlmostEqual(result["notes"][0]["pitchHz"], 329.63, delta=0.1)
        for args in [("--part", "lead", "--model", "poly.onnx"),
                     ("--part", "lead", "--string", "2"), ("--part", "unknown"),
                     ("--isolate", "missing.onnx")]:
            self.transcribe(*args, success=False)

    def test_lead_hand_region_bridges_short_occlusions_only(self):
        pluck(self.wav, 48000, pitch=329.628)
        path = self.wav.with_suffix(".hints.json")
        baseline = self.transcribe("--part", "lead")["notes"]
        self.assertEqual([n["fret"] for n in baseline], [0])

        def at(t, fret, confidence=0.9):
            return {"timeSec": t, "contacts": [
                {"finger": 1, "fret": fret, "confidence": confidence, "stringNumber": 0}]}

        def guided(*frames):
            path.write_text(json.dumps(frames), encoding="utf-8")
            return self.transcribe("--part", "lead", "--fret-hints", path)["notes"]

        left, right = at(0.03, 5), at(0.39, 5.5)
        notes = guided(right, left)
        self.assertEqual([(n["stringNumber"], n["fret"]) for n in notes], [(2, 5)])
        for key in ("pitchHz", "onsetSec", "offsetSec"):
            self.assertEqual(notes[0][key], baseline[0][key])
        for frames in [(left,), (right,), (left, at(0.39, 10)), (left, at(0.39, 5, 0.4)),
                       (left, at(0.52, 5)), (left, {"timeSec": 0.39, "fret": 5, "confidence": 1})]:
            with self.subTest(frames=frames):
                self.assertEqual(guided(*frames), baseline)
        self.assertEqual(self.transcribe("--fret-hints", path), self.transcribe())

    def test_sustained_lead_requires_a_stable_landing_and_respects_review(self):
        pluck(self.wav, 48000, pitch=329.628)
        path = self.wav.with_suffix(".hints.json")

        def at(t, fret, string=0):
            return {"timeSec": t, "contacts": [
                {"finger": 1, "fret": fret, "confidence": 0.95, "stringNumber": string}]}

        def frets(*frames):
            path.write_text(json.dumps(frames), encoding="utf-8")
            notes = self.transcribe("--part", "lead", "--fret-hints", path)["notes"]
            return [n["fret"] for n in notes]

        attack, first, last = at(0.18, 9), at(0.30, 5), at(0.37, 5)
        self.assertEqual(frets(attack, first, last), [5])
        self.assertEqual(frets(attack, first), [9])
        self.assertEqual(frets(attack, first, first), [9])
        self.assertEqual(frets(attack, first, at(0.37, 2)), [9])
        self.assertEqual(frets(at(0.18, 9, 3), first, last), [9])

    def test_visible_chord_needs_audio_and_only_the_held_stop_lights(self):
        pluck(self.wav, 48000, pitch=391.9954)
        path = self.wav.with_suffix(".hints.json")
        frames = []
        for i in range(12):
            # Index and middle are already down. The little finger
            # crosses the sounding fret at the attack and then leaves.
            contacts = [{"finger": finger, "fret": fret, "confidence": 0.78,
                         "stringNumber": string, "stringConfidence": 0.45}
                        for finger, fret, string in [(1, 1, 2), (2, 2, 3), (3, 3, 1),
                                                     (4, 3 if i == 3 else 5, 1)]]
            frames.append({"timeSec": i / 15, "confidence": 0.95, "contacts": contacts})
        path.write_text(json.dumps(frames), encoding="utf-8")
        args = ("--part", "lead", "--fret-hints", path)
        notes = self.transcribe(*args)["notes"]
        self.assertEqual([(n["stringNumber"], n["fret"], n.get("finger")) for n in notes], [(1, 3, 3)])
        with wave.open(str(self.wav), "wb") as out:
            out.setparams((1, 2, 48000, 0, "NONE", ""))
            out.writeframes(bytes(96000))
        self.assertEqual(self.transcribe(*args)["notes"], [])

    def test_lead_wide_vibrato_and_semitone_trill(self):
        for trill in (False, True):
            rate = 48000
            samples = array.array("h")
            phase = 0.0
            for i in range(rate):
                t = i / rate
                cycle = 0.5 - 0.5 * math.cos(math.tau * 5 * t)
                semitones = round(cycle) if trill else cycle
                phase += math.tau * 329.62756 * 2 ** (semitones / 12) / rate
                samples.append(round(12000 * math.sin(phase) + 5000 * math.sin(2 * phase)))
            if sys.byteorder != "little":
                samples.byteswap()
            with wave.open(str(self.wav), "wb") as f:
                f.setparams((1, 2, rate, 0, "NONE", ""))
                f.writeframes(samples)
            notes = self.transcribe("--part", "lead")["notes"]
            if trill:
                self.assertGreaterEqual(len(notes), 8)
            else:
                self.assertEqual(len(notes), 1)

    def test_lead_ignores_silence_and_separates_repeated_plucks(self):
        pluck(self.wav, 48000, pitch=220)
        with wave.open(str(self.wav)) as f:
            params, samples = f.getparams(), f.readframes(f.getnframes())
        with wave.open(str(self.wav), "wb") as f:
            f.setparams(params)
            f.writeframes(samples + samples)
        notes = self.transcribe("--part", "lead")["notes"]
        self.assertEqual(len(notes), 2)
        for note, t in zip(notes, (0.2, 1.0)):
            self.assertAlmostEqual(note["pitchHz"], 220, delta=0.1)
            self.assertAlmostEqual(note["onsetSec"], t, delta=0.04)
        with wave.open(str(self.wav), "wb") as f:
            f.setparams(params)
            f.writeframes(bytes(len(samples)))
        self.assertEqual(self.transcribe("--part", "lead")["notes"], [])

    def test_resampling_preserves_pitch_and_onset(self):
        for rate in (44100, 48000, 96000, 192000):
            with self.subTest(rate=rate):
                pluck(self.wav, rate)
                take = self.transcribe("--preset", "e-standard")
                self.assertEqual(take["provider"], "dsp")
                self.assertEqual(take["rejectedCandidates"], 0)
                self.assertEqual(len(take["notes"]), 1, take)
                note = take["notes"][0]
                self.assertAlmostEqual(note["onsetSec"], 0.2, delta=0.05)
                self.assertAlmostEqual(note["pitchHz"], 82.40689, delta=2)
                self.assertEqual((note["stringNumber"], note["fret"]), (6, 0))
                self.assertGreater(note["confidence"], 0)
                self.assertLessEqual(note["confidence"], 1)
                self.assertEqual(note["alternatives"], [])

    def test_four_repeated_low_e_attacks_survive_resampling_and_fingering(self):
        # Start each attack before the preceding decay has reached silence.
        for rate, interval in ((44100, 0.125), (48000, 0.18), (96000, 0.25)):
            with self.subTest(rate=rate, interval=interval):
                pcm = array.array("h", [0]) * (rate // 5)
                block = round(rate * interval)
                for i in range(4 * block):
                    t = (i % block) / rate
                    signal = sum(math.sin(math.tau * 82.40689 * k * t) * math.exp(-(5 + k * 1.7) * t) / k
                                 for k in range(1, 11))
                    pcm.append(round(9500 * signal * min(1, t / 0.001)))
                pcm.extend(array.array("h", [0]) * (rate // 5))
                if sys.byteorder != "little":
                    pcm.byteswap()
                with wave.open(str(self.wav), "wb") as out:
                    out.setparams((1, 2, rate, 0, "NONE", ""))
                    out.writeframes(pcm.tobytes())
                notes = self.transcribe()["notes"]
                self.assertEqual(len(notes), 4)
                self.assertEqual(len(self.transcribe("--string", "6")["notes"]), 4)
                for i, note in enumerate(notes):
                    self.assertEqual((note["stringNumber"], note["fret"]), (6, 0))
                    self.assertAlmostEqual(note["onsetSec"], 0.2 + interval * i, delta=0.05)

    def test_repeated_and_sustained_upper_string_over_alternating_bass(self):
        # Only the bass is new on beats two and four. The upper string
        # either repeats at its original level or rings uninterrupted.
        rate = 48000

        def stroke(hz, amplitude, frames):
            for i in range(frames):
                t = i / rate
                value = sum(math.sin(math.tau * hz * k * t) *
                            math.exp(-(4 + 1.5 * k) * t) / k for k in range(1, 11))
                yield amplitude * min(1, t / 0.001) * value

        def check(bass, upper, interval, repeat):
            frames = round(rate * interval)
            high = list(stroke(upper, 0.14, frames)) * 4 if repeat else list(stroke(upper, 0.14, 4 * frames))
            low = ([0.0] * frames + list(stroke(bass, 0.20, frames))) * 2
            pcm = array.array("h", [0]) * round(0.15 * rate)
            pcm.extend(round(32767 * (h + b)) for h, b in zip(high, low))
            pcm.extend(array.array("h", [0]) * (rate // 5))
            if sys.byteorder != "little":
                pcm.byteswap()
            with wave.open(str(self.wav), "wb") as out:
                out.setparams((1, 2, rate, 0, "NONE", ""))
                out.writeframes(pcm.tobytes())
            notes = self.transcribe()["notes"]
            self.assertEqual(len(notes), 6 if repeat else 3)
            for hz, beats in ((upper, range(4) if repeat else (0,)), (bass, (1, 3))):
                hits = [n for n in notes if abs(n["pitchHz"] - hz) < 4]
                self.assertEqual(len(hits), len(beats))
                for note, beat in zip(hits, beats):
                    self.assertAlmostEqual(note["onsetSec"], 0.15 + interval * beat, delta=0.03)

        for bass, upper in ((147, 247), (196, 330)):
            for interval in (0.120, 0.160):
                with self.subTest(upper=upper, interval=interval):
                    check(bass, upper, interval, True)
                    check(bass, upper, interval, False)
        # A bass partial coincides with the upper string. When the bass
        # stops, the returning upper pitch must not trigger a new note.
        check(110, 330, 0.120, True)
        check(110, 330, 0.120, False)
        check(147, 294, 0.120, False)

    def test_two_g_string_attacks_with_ringing_body_modes(self):
        # Controlled reproduction of a microphone take. G#4 can be played
        # at several positions. Give string 3 distinct measured stiffness.
        rate = 48000
        profile = self.wav.with_suffix(".choralim-profile.json")
        strings = [{"string_index": i, "midi_note": midi, "f0_hz": 440 * 2 ** ((midi - 69) / 12),
                    "fletcher_B0": b, "calibrated": True}
                   for i, (midi, b) in enumerate(zip((64, 59, 55, 50, 45, 40),
                                                     (3e-5, 4e-5, 1.2e-4, 4.5e-5, 5e-5, 6e-5)), 1)]
        profile.write_text(json.dumps({"instrument": {"string_count": 6}, "strings": strings}),
                           encoding="utf-8")
        pitch = strings[2]["f0_hz"] * 2 ** (13 / 12)
        stiffness = strings[2]["fletcher_B0"] * 2 ** (13 / 6)
        pcm = array.array("h", [0]) * (rate * 2)
        for i in range(round(rate * 0.65)):
            t = i / rate
            # Short, drifting low-frequency peaks without a harmonic series.
            body = (math.exp(-9 * t) * math.sin(math.tau * (103 + 38 * t) * t)
                    + 0.76 * math.exp(-12 * t) * math.sin(math.tau * (199 - 56 * t) * t))
            tone = sum(math.sin(math.tau * pitch * n * math.sqrt(1 + stiffness * n * n) * t)
                       * math.exp(-(3 + n * 0.8) * t) / n for n in range(1, 9))
            for start in (rate // 5, rate):
                pcm[start + i] = round(6200 * (tone + 0.5 * body) * min(1, t / 0.002))
        if sys.byteorder != "little":
            pcm.byteswap()
        with wave.open(str(self.wav), "wb") as out:
            out.setparams((1, 2, rate, 0, "NONE", ""))
            out.writeframes(pcm.tobytes())
        # Exercise the same take through DSP and the model shipped in the studio.
        # A correct note count alone can hide a missed strike plus a phantom chord.
        routes = {"dsp": ()}
        if models is not None:
            routes["standard"] = ("--model", Path(__file__).resolve().parents[2] / "models" / "standard.onnx")
        for route, options in routes.items():
            for calibrated in (False, True):
                with self.subTest(route=route, calibrated=calibrated):
                    tuning = ("--profile", profile) if calibrated else ()
                    take = self.transcribe(*options, *tuning)
                    if options:
                        self.assertIn(take["provider"], ("CPUExecutionProvider", "DmlExecutionProvider",
                                                         "CoreMLExecutionProvider"))
                    notes = take["notes"]
                    self.assertEqual(len(notes), 2, take)
                    for onset, note in zip((0.2, 1.0), notes):
                        self.assertAlmostEqual(note["onsetSec"], onset, delta=0.05)
                        self.assertAlmostEqual(note["pitchHz"], pitch, delta=2)
                        if calibrated:
                            self.assertEqual((note["stringNumber"], note["fret"]), (3, 13))
        for string, fret in ((3, 13), (2, 9), (1, 4)):
            line = self.transcribe("--string", str(string))["notes"]
            self.assertEqual([(n["stringNumber"], n["fret"]) for n in line], [(string, fret)] * 2)
            self.assertTrue(all(not n["alternatives"] for n in line))
        self.assertEqual(self.transcribe("--string", "6")["notes"], [])
        for invalid in ("0", "1.5", "-2", "7", "3g"):
            self.transcribe("--string", invalid, success=False)

    def test_synthetic_suite_through_evaluator(self):
        bench = Path(__file__).parent
        suite = self.wav.parent / "suite"
        subprocess.run([sys.executable, "-B", bench / "generate_smoke.py", "--out", suite],
                       check=True, timeout=30)
        subprocess.run([sys.executable, "-B", bench / "eval_golden_wav.py",
                        "--cli", cli, "--suite", suite], check=True, timeout=60)

    def test_bright_24_bit_plucks_do_not_create_extra_notes(self):
        rate = 96000
        for pitch, stiffness in ((61.735, 0.00012), (110, 0.00009), (329.628, 0.00004)):
            with self.subTest(pitch=pitch):
                pcm = bytearray(3 * (rate // 5))
                partials = [(math.tau * pitch * n * math.sqrt(1 + stiffness * n * n),
                             math.sin(0.14 * math.pi * n) / n) for n in range(1, 13)]
                for i in range(rate):
                    t = i / rate
                    level = (1 - math.exp(-1300 * t)) * math.exp(-1.8 * t)
                    value = sum(gain * math.sin(w * t) for w, gain in partials)
                    pcm.extend(round(3100000 * level * value).to_bytes(3, "little", signed=True))
                with wave.open(str(self.wav), "wb") as out:
                    out.setparams((1, 3, rate, 0, "NONE", ""))
                    out.writeframes(pcm)
                take = self.transcribe("--preset", "b-standard-7")
                self.assertEqual(len(take["notes"]), 1, take)
                self.assertAlmostEqual(take["notes"][0]["pitchHz"], pitch, delta=2)

    def test_saved_profile_controls_fret_selection(self):
        pluck(self.wav, 48000)
        profile = self.wav.with_suffix(".choralim-profile.json")
        strings = [
            {"string_index": s, "midi_note": midi, "f0_hz": 440 * 2 ** ((midi - 69) / 12)}
            for s, midi in enumerate([64, 59, 55, 50, 45, 38], 1)
        ]
        profile.write_text(json.dumps({"instrument": {"string_count": 6}, "strings": strings}),
                           encoding="utf-8")
        take = self.transcribe("--profile", profile)
        self.assertEqual(len(take["notes"]), 1, take)
        note = take["notes"][0]
        self.assertEqual((note["stringNumber"], note["fret"]), (6, 2))

    def test_fret_hints_bias_ambiguous_pitch_and_respect_single_string(self):
        pluck(self.wav, 48000, pitch=329.628)
        path = self.wav.with_suffix(".hints.json")
        baseline = self.transcribe()
        self.assertEqual(len(baseline["notes"]), 1)
        note = baseline["notes"][0]
        self.assertEqual((note["stringNumber"], note["fret"]), (1, 0))
        path.write_text("[]", encoding="utf-8")
        self.assertEqual(self.transcribe("--fret-hints", path), baseline)
        # An unrelated, later sample must not pull the attack away from fret 9.
        hints = [{"timeSec": 0.7, "fret": 5, "confidence": 1},
                 {"timeSec": 0.2, "fret": 9.25, "confidence": 0.98}]
        path.write_text(json.dumps(hints), encoding="utf-8")
        guided = self.transcribe("--fret-hints", path)["notes"]
        self.assertEqual([(n["stringNumber"], n["fret"]) for n in guided], [(3, 9)])
        self.assertEqual(guided[0]["pitchHz"], note["pitchHz"])
        self.assertEqual(guided[0]["onsetSec"], note["onsetSec"])
        self.assertEqual(self.transcribe("--fret-hints", path, "--string", "2"),
                         self.transcribe("--string", "2"))

    def test_finger_contacts_guide_fingering_independently_of_frame_centre(self):
        pluck(self.wav, 48000, pitch=329.628)
        path = self.wav.with_suffix(".hints.json")
        little = {"finger": 4, "fret": 9.1, "confidence": 1, "stringNumber": 3.1}
        index = {"finger": 1, "fret": 5, "confidence": 0.12, "stringNumber": 0}
        frames = [{"timeSec": 0.22, "contacts": [little, index]},
                  {"timeSec": 0.18, "contacts": [index, little], "fret": 5, "confidence": 1}]

        def guided():
            path.write_text(json.dumps(frames), encoding="utf-8")
            return self.transcribe("--fret-hints", path)["notes"]

        notes = guided()
        self.assertEqual([(n["stringNumber"], n["fret"]) for n in notes], [(3, 9)])
        self.assertEqual(self.transcribe("--fret-hints", path, "--string", "2"),
                         self.transcribe("--string", "2"))
        little["stringConfidence"] = 1
        self.assertEqual(guided(), notes)
        little["stringConfidence"] = 0
        fret_only = guided()
        self.assertLess(fret_only[0]["confidence"], notes[0]["confidence"])
        del little["stringConfidence"]
        little["stringNumber"] = 0
        self.assertEqual(guided(), fret_only)
        for frame in frames:
            frame["confidence"] = 0
        self.assertEqual(guided(), self.transcribe()["notes"])

    def test_invalid_finger_contacts_fail_without_predictions(self):
        pluck(self.wav, 48000)
        path = self.wav.with_suffix(".hints.json")
        contact = {"finger": 1, "fret": 9, "confidence": 1, "stringNumber": 3}
        frame = {"timeSec": 0.2, "contacts": [contact]}
        invalid = [dict(frame, contacts=value) for value in
                   (None, [], {}, [None], [dict(contact, confidence=0), contact], [contact] * 5)]
        invalid.extend([dict(frame, timeSec=-1), dict(frame, fret=None), dict(frame, confidence=True),
                        dict(frame, fret=9, confidence=1, contacts=[]), dict(frame, typo=1)])
        for key in contact:
            invalid.append(dict(frame, contacts=[{k: v for k, v in contact.items() if k != key}]))
        for key, values in (("finger", [0, 1.5, 5, True]), ("fret", [0, 0.5, 24.1, "9"]),
                            ("confidence", [-0.1, 1.1, False]), ("stringNumber", [-1, 0.5, 7.1, "3"]),
                            ("stringConfidence", [-0.1, 1.1, None]), ("typo", [1])):
            for value in values:
                invalid.append(dict(frame, contacts=[dict(contact, **{key: value})]))
        invalid.append(dict(frame, contacts=[dict(contact, stringNumber=0, stringConfidence=1)]))
        for bad in invalid:
            with self.subTest(frame=bad):
                path.write_text(json.dumps([frame, bad]), encoding="utf-8")
                self.transcribe("--fret-hints", path, success=False)

    def test_hand_annotation_frame_limit(self):
        pluck(self.wav, 48000)
        path = self.wav.with_suffix(".hints.json")
        contacts = [{"finger": i, "fret": fret, "confidence": 0, "stringNumber": 7}
                    for i, fret in enumerate((1, 2, 3, 24), 1)]
        frame = {"timeSec": 0, "contacts": contacts}
        for count in (9000, 9001):
            with self.subTest(count=count):
                path.write_text(json.dumps([frame] * count), encoding="utf-8")
                self.transcribe("--fret-hints", path, success=count == 9000)

    def test_invalid_fret_hints_fail_without_predictions(self):
        pluck(self.wav, 48000)
        path = self.wav.with_suffix(".hints.json")
        self.transcribe("--fret-hints", path, success=False)
        hint = {"timeSec": 0.2, "fret": 3, "confidence": 1}
        for data in (hint, [None], [{}], [hint, {"fret": 0}], [dict(hint, timeSec=-1)],
                     [dict(hint, fret=25)], [dict(hint, fret="3")], [dict(hint, confidence=True)],
                     [dict(hint, confidence=1.1)]):
            with self.subTest(data=data):
                path.write_text(json.dumps(data), encoding="utf-8")
                self.transcribe("--fret-hints", path, success=False)
        path.write_text("[{", encoding="utf-8")
        self.transcribe("--fret-hints", path, success=False)
        path.write_text("[]", encoding="utf-8")
        self.transcribe("--fret-hints", path, "--fret-hints", path, success=False)

    @unittest.skipUnless(models, "ONNX Runtime disabled")
    def test_model_contract_through_cli(self):
        # Contract graphs map a marker in VQT bin zero to E4. This tests
        # tensor layout and the resulting JSON independently of learned weights.
        marker = array.array("h", (round(29000 * math.sin(math.tau * 41.20344 * i / 48000))
                                   for i in range(28800)))
        if sys.byteorder != "little":
            marker.byteswap()
        with wave.open(str(self.wav), "wb") as out:
            out.setparams((1, 2, 48000, 0, "NONE", ""))
            out.writeframes(bytes(19200) + marker.tobytes() + bytes(19200))
        for graph in ("static.onnx", "dynamic.onnx"):
            take = self.transcribe("--model", models / graph)
            self.assertIn(take["provider"], ("CPUExecutionProvider", "DmlExecutionProvider",
                                             "CoreMLExecutionProvider"))
            self.assertEqual(len(take["notes"]), 1, take)
            note = take["notes"][0]
            self.assertEqual((note["stringNumber"], note["fret"]), (1, 0))
            self.assertAlmostEqual(note["onsetSec"], 0.2, delta=0.05)
            self.assertAlmostEqual(note["offsetSec"], 0.8, delta=0.05)
        for graph in ("invalid-layout.onnx", "invalid-length.onnx"):
            self.assertTrue((models / graph).is_file())
            self.transcribe("--model", models / graph, success=False)

    def test_truncated_recordings_fail_instead_of_turning_into_silence(self):
        for rate in (48000, 96000):
            with self.subTest(rate=rate):
                pluck(self.wav, rate)
                original = self.wav.read_bytes()
                self.wav.write_bytes(original[:-200])
                self.transcribe(success=False)
                # The outer header can be intact while the data size is wrong.
                self.wav.write_bytes(original[:40] + struct.pack("<I", len(original)) + original[44:])
                self.transcribe(success=False)

    def test_rf64_data_length_and_odd_sized_metadata(self):
        pluck(self.wav, 48000)
        original = self.wav.read_bytes()
        body = b"JUNK" + struct.pack("<I", 1) + bytes(2) + original[12:40] + bytes([255]) * 4 + original[44:]
        sizes = struct.pack("<IQQQI", 28, 40 + len(body), len(original) - 44, (len(original) - 44) // 2, 0)
        rf64 = b"RF64" + bytes([255]) * 4 + b"WAVEds64" + sizes + body
        self.wav.write_bytes(rf64)
        self.assertEqual(len(self.transcribe()["notes"]), 1)
        self.wav.write_bytes(rf64[:-4])
        self.transcribe(success=False)

    def test_invalid_requests_do_not_produce_predictions(self):
        self.transcribe(success=False)
        self.wav.write_bytes(b"invalid")
        self.transcribe(success=False)
        pluck(self.wav, 48000, channels=2)
        self.transcribe(success=False)
        pluck(self.wav, 48000)
        for args in (("--preset", "unknown"), ("--profile", self.wav),
                     ("--model", self.wav.with_suffix(".onnx")),
                     ("--preset", "e-standard", "--profile", self.wav),
                     ("--input", self.wav), ("--preset",)):
            with self.subTest(args=args):
                self.transcribe(*args, success=False)


if __name__ == "__main__":
    unittest.main()
