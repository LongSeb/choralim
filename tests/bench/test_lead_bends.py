"""Black-box checks for pitch movement in lead mode."""
# SPDX-License-Identifier: Apache-2.0

import array
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import wave

cli = Path(sys.argv.pop(1)).resolve() if __name__ == "__main__" else None


@unittest.skipIf(cli is None, "Run via CTest or pass the CLI path to test_lead_bends.py")
class LeadBends(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.wav = Path(folder.name) / "test.wav"

    def play(self, curve, contacts=None, pick=None, mask=0., frequency=391.9954):
        # One test oscillator with six harmonics. Modulate frequency continuously
        # to model tension changes without resetting the phase at each step.
        rate = 48000
        pcm = array.array("h")
        phase = 0.0
        for i in range(rate):
            t = i / rate
            phase += math.tau * frequency * 2 ** (curve(t) / 12) / rate
            age = t - pick if pick and t >= pick else t
            if pick and i == round(rate * pick):
                phase = 2.5
            signal = sum(math.sin(h * phase) / h for h in range(1, 7))
            if mask:
                # A stationary harmonic series at the destination frequency.
                target = .7 + math.tau * frequency * 2 ** (2 / 12) * t
                signal += mask * sum(math.sin(h * target) / h for h in range(1, 7))
            pcm.append(round(11000 / (1 + mask) * signal * math.exp(-1.5 * age)))
        if sys.byteorder != "little":
            pcm.byteswap()
        with wave.open(str(self.wav), "wb") as f:
            f.setparams((1, 2, rate, 0, "NONE", ""))
            f.writeframes(pcm.tobytes())
        args = [cli, "transcribe", "--part", "lead", "--input", self.wav]
        if contacts:
            hints = self.wav.with_suffix(".json")
            hints.write_text(json.dumps(contacts), encoding="utf-8")
            args.extend(["--fret-hints", hints])
        return json.loads(subprocess.check_output(args, timeout=30))["notes"]

    @staticmethod
    def contacts(slide=False):
        # A nearby resting index stays put even during the slide.
        return [{"timeSec": i / 15, "contacts": [
            {"finger": 1, "fret": 1, "stringNumber": 1, "confidence": 0.9},
            {"finger": 3, "fret": 3 + (2 if slide and i >= 5 else 0),
             "stringNumber": 1, "confidence": 0.9}]}
            for i in range(15)]

    def test_bend_and_release_hold_the_original_fret(self):
        for steps in (1, 2, 3):
            with self.subTest(steps=steps):
                notes = self.play(lambda t: steps * min(1, max(0, (t - .2) / .16), max(0, (.8 - t) / .16)),
                                  self.contacts())
                self.assertEqual([(n["stringNumber"], n["fret"]) for n in notes], [(1, 3)])
                self.assertAlmostEqual(notes[0]["pitchHz"], 391.995, delta=.1)
                self.assertEqual(notes[0].get("bendSemitones"), steps)
                self.assertEqual(notes[0].get("finger"), 3)
                self.assertGreater(notes[0]["offsetSec"], .94)
                curve = notes[0]["bendCents"]
                step = notes[0]["bendStepSec"]
                for time, target in [(.1, 0), (.5, steps * 100), (.9, 0)]:
                    self.assertAlmostEqual(curve[round(time / step)], target, delta=10)

    def test_continuous_rise_without_video(self):
        notes = self.play(lambda t: 2 * min(1, max(0, (t - .2) / .16)))
        self.assertEqual([n.get("bendSemitones") for n in notes], [2])

    def test_quick_rise_into_stationary_target(self):
        # The target can win outright or take over partway through the rise.
        for frequency, duration, mask in ((391.9954, .07, 1.6), (440., .045, 1.6),
                                          (440., .055, 1.6), (440., .055, .65)):
            with self.subTest(frequency=frequency, duration=duration, mask=mask):
                notes = self.play(lambda t: 2 * min(1, max(0, (t - .12) / duration)),
                                  mask=mask, frequency=frequency)
                self.assertEqual([n.get("bendSemitones") for n in notes], [2])
                note = notes[0]
                self.assertAlmostEqual(note["pitchHz"], frequency, delta=.1)
                self.assertLess(note["onsetSec"], .01)
                self.assertGreater(note["offsetSec"], .9)
                trace = note["bendCents"]
                self.assertAlmostEqual(trace[3], 0, delta=15)
                self.assertTrue(any(c is not None and 40 < c < 160 for c in trace))
                self.assertAlmostEqual(trace[15], 200, delta=10)

    def test_stationary_target_does_not_turn_a_second_tone_or_jump_into_a_bend(self):
        for pick in (None, .12):
            with self.subTest(pick=pick):
                notes = self.play(lambda t: 2 if pick and t >= pick else 0,
                                  self.contacts(), pick=pick, mask=1.6)
                self.assertTrue(notes)
                self.assertFalse(any(n.get("bendSemitones") for n in notes))

    def test_masked_oscillation_and_incomplete_rise_are_not_unisons(self):
        for curve in (lambda t: 1 - math.cos(math.tau * 5 * t),
                      lambda t: 1.5 * min(1, max(0, (t - .12) / .07))):
            notes = self.play(curve, mask=1.6)
            self.assertTrue(notes)
            self.assertFalse(any(n.get("bendSemitones") for n in notes))

    def test_visible_slide_vetoes_masked_rise(self):
        tips = self.contacts()
        for frame in tips:
            if frame["timeSec"] >= .14:
                frame["contacts"][1]["fret"] += 2
        notes = self.play(lambda t: 2 * min(1, max(0, (t - .12) / .07)), tips, mask=1.6)
        self.assertTrue(notes)
        self.assertFalse(any(n.get("bendSemitones") for n in notes))

    def test_quick_half_step_returns_to_same_fret(self):
        notes = self.play(lambda t: min(1, max(0, (t - .25) / .06), max(0, (.44 - t) / .06)),
                          self.contacts())
        self.assertEqual([n.get("bendSemitones") for n in notes], [1])
        self.assertEqual(notes[0]["fret"], 3)

    def test_quarter_tone_on_either_side_of_quantization_boundary(self):
        for rise in (.50, .60):
            with self.subTest(rise=rise):
                notes = self.play(lambda t: rise * min(1, max(0, (t - .2) / .1), max(0, (.8 - t) / .1)),
                                  self.contacts())
                self.assertEqual([n.get("bendSemitones") for n in notes], [.5])
                self.assertAlmostEqual(notes[0]["bendCents"][20], 100 * rise, delta=5)

    def test_bend_release_and_rebend_stays_one_note(self):
        def playing(t):
            first = min(1, max(0, (t - .15) / .08), max(0, (.50 - t) / .08))
            second = min(1, max(0, (t - .60) / .08))
            return 2 * max(first, second)
        notes = self.play(playing, self.contacts())
        self.assertEqual([n.get("bendSemitones") for n in notes], [2])
        curve = notes[0]["bendCents"]
        for time, target in [(.3, 200), (.55, 0), (.8, 200)]:
            self.assertAlmostEqual(curve[round(time / notes[0]["bendStepSec"])], target, delta=8)

    def test_prebend_needs_a_visible_release_and_continuous_pitch(self):
        def release(t):
            return 2 * min(1, max(0, (.53 - t) / .09))
        tips = self.contacts()
        ordinary = self.play(release, tips)
        self.assertTrue(all(not n.get("bendSemitones") for n in ordinary))
        for frame in tips:
            if frame["timeSec"] < .45:
                frame["contacts"][1]["stringNumber"] = 3
        notes = self.play(release, tips)
        self.assertEqual([n.get("bendSemitones") for n in notes], [2])
        self.assertEqual(notes[0]["fret"], 3)
        self.assertAlmostEqual(notes[0]["bendCents"][8], 200, delta=8)
        self.assertAlmostEqual(notes[0]["bendCents"][-5], 0, delta=8)
        picked = self.play(lambda t: 2 if t < .53 else 0, tips, pick=.53)
        self.assertEqual([n.get("bendSemitones") for n in picked], [None, None])

    def test_motion_along_neck_preserves_slid_pitch(self):
        notes = self.play(lambda t: 2 * min(1, max(0, (t - .2) / .16)), self.contacts(slide=True))
        self.assertTrue(all(not n.get("bendSemitones") for n in notes))
        self.assertAlmostEqual(notes[-1]["pitchHz"], 440, delta=.1)

    def test_distinct_repick_with_visible_resting_fingers(self):
        notes = self.play(lambda t: 2 if t >= .4 else 0, self.contacts(), pick=.4)
        self.assertEqual(len(notes), 2)
        self.assertTrue(all(not n.get("bendSemitones") for n in notes))

    def test_new_pick_on_original_fret_is_not_a_release(self):
        notes = self.play(lambda t: 2 * min(1, max(0, (t - .2) / .16)) if t < .7 else 0,
                          self.contacts(), pick=.7)
        self.assertEqual([n.get("bendSemitones") for n in notes], [2, None])
        self.assertEqual([n["fret"] for n in notes], [3, 3])
        self.assertAlmostEqual(notes[1]["onsetSec"], .7, delta=.03)

    def test_vibrato_and_trill_are_not_bends(self):
        for trill in (False, True):
            with self.subTest(trill=trill):
                def curve(t):
                    amount = .5 - .5 * math.cos(math.tau * 5 * t)
                    return round(amount) if trill else amount
                notes = self.play(curve, self.contacts())
                self.assertTrue(all(not n.get("bendSemitones") for n in notes))
                if trill:
                    self.assertGreaterEqual(len(notes), 8)
                else:
                    self.assertEqual(len(notes), 1)


if __name__ == "__main__":
    unittest.main()
