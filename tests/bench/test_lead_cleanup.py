"""Lead-line regression checks with known pitches and overlapping accompaniment."""
# SPDX-License-Identifier: Apache-2.0
import array
import json
import math
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import unittest
import wave

cli = Path(sys.argv.pop(1)).resolve() if __name__ == "__main__" else None
rate = 48000


def tone(hz, duration, levels=(1., .5, .3)):
    count = round(duration * rate)
    samples, phase = [], 0.
    for i in range(count):
        phase += math.tau * (hz(i / count) if callable(hz) else hz) / rate
        samples.append(sum(level * math.sin(h * phase) for h, level in enumerate(levels, 1)))
    return samples


def mix(*tracks):
    return [sum(row) for row in zip(*tracks, strict=True)]


@unittest.skipIf(cli is None, "Pass the CLI path to test_lead_cleanup.py")
class LeadCleanup(unittest.TestCase):
    def transcribe(self, samples):
        pcm = array.array("h", (round(x * 4800) for x in samples))
        if sys.byteorder != "little":
            pcm.byteswap()
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "mix.wav"
            with wave.open(str(path), "wb") as out:
                out.setparams((1, 2, rate, 0, "NONE", ""))
                out.writeframes(pcm.tobytes())
            data = subprocess.check_output([cli, "transcribe", "--part", "lead", "--input", path],
                                           timeout=30)
        return json.loads(data)["notes"]

    def pitches(self, samples):
        return [round(n["pitchHz"]) for n in self.transcribe(samples)]

    def test_backing_keeps_ringing_under_returning_lead(self):
        lead = tone(880, .25) + [0.] * 9600 + tone(698, .24)
        backing = mix(tone(220, .69, (.58,)), tone(164.81, .69, (.47,)), tone(277, .69, (.34,)))
        notes = self.transcribe(mix(lead, backing))
        self.assertEqual([round(n["pitchHz"]) for n in notes], [880, 698])
        self.assertGreater(notes[1]["onsetSec"] - notes[0]["offsetSec"], .14)

    def test_deliberate_register_jump_survives(self):
        lead = tone(880, .25) + tone(220, .2) + tone(698, .24)
        self.assertEqual(self.pitches(lead), [880, 220, 698])

    def test_octave_confusion_and_true_lower_register(self):
        def phrase(amp):
            # A5 plus its third harmonic, with competing A4 underneath.
            return tone(783.99, .24) + tone(440, .2, (amp, 1, 0, 0, 0, .25)) + tone(698.46, .22)
        self.assertEqual(self.pitches(phrase(.4)), [784, 880, 698])
        self.assertEqual(self.pitches(phrase(.9)), [784, 440, 698])

    def test_slide_versus_a_short_picked_note(self):
        def glide(t):
            progress = max(0., min(1., (t * .66 - .28) / .1))
            return 208 * 2 ** (-4 * progress / 12)
        self.assertEqual(self.pitches(tone(glide, .66, (1, .26, .1))), [208, 165])
        played = tone(208, .25) + tone(185, .06) + tone(165, .26)
        self.assertEqual(self.pitches(played), [208, 185, 165])

    def test_interference_versus_a_real_repick(self):
        def phrase(repick):
            def string(duration):
                return tone(587.33, duration, (1, .12, .09))
            lead = string(.23) + [0.] * 1440 + string(.27) if repick else string(.53)
            rng = random.Random(9)
            level = 2 if repick else 4.5
            interference = [level * rng.uniform(-1, 1) if .235 < i / rate < .26 else 0
                            for i in range(len(lead))]
            return mix(lead, tone(587.33 * .63, .53, (.55,)), interference)
        self.assertEqual(self.pitches(phrase(False)), [587])
        self.assertEqual(self.pitches(phrase(True)), [587, 587])


if __name__ == "__main__":
    unittest.main()
